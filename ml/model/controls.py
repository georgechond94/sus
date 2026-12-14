"""User controls -> generation -> reranking (docs/DESIGN.md "Sampling, controls and reranking").

`Composer.compose` turns a request (length, style, complexity, mode, loop, surprise, style
strength, locks, seed) into the best progression plus three alternatives:

1. Control tokens: the complexity slider picks the nearest CPLX bucket; "auto" controls are
   *_any; locked chords use the infilling format.
2. Surprise: the slider sets a twist budget (0, 1, 1-2, 2, 3 at 0/25/50/75/100%, scaled for
   progressions longer than 8). Twist positions avoid the first chord and locked chords and
   prefer offbeat positions and the chord before the loop point. Those positions are sampled
   hotter; a candidate keeps a twist only when the whole chord's surprisal lands in the target
   band and the chord after it resolves (surprisal below the median). Up to 3 extra rounds are
   sampled to find enough such candidates.
3. Hard filters, then the reranker (weights in config/rerank.json), best first.
4. Harmonic rhythm (ADR 0010): with `timing`, the model also chooses each chord's length.
   The HRHY control is set from the average chord length (the training labels' thresholds),
   and the lengths are constrained to fill a whole number of 4/4 bars: `bars`, or, on auto,
   a phrase-friendly bar count that matches the requested pace.
"""

from __future__ import annotations

import itertools
import json
import math
from collections.abc import Callable, Sequence
from dataclasses import dataclass, field
from pathlib import Path

import numpy as np
import torch

from ml.core.chord import Chord
from ml.core.controls import Controls, HarmonicRhythm, Style
from ml.core.key import MODE_SCALES, Mode
from ml.data.labels import cycle_period, loops, window_complexity
from ml.model.index import CorpusIndex
from ml.model.sample import Candidate, Generator, SampleParams
from ml.model.tokenizer import DURATIONS

CONFIG = Path(__file__).resolve().parents[2] / "config" / "rerank.json"
FEATURES = (
    "loglik",
    "voice_leading",
    "tension_arc",
    "loop_closure",
    "complexity_match",
    "surprise_match",
    "variety",
    "cliche",
    "memorised",
    "session_history",
)

VoiceCost = Callable[[Sequence[Chord]], float]


@dataclass
class Request:
    length: int = 4
    style: Style | None = None
    complexity: float | None = None  # 1..5, continuous; None = auto
    mode: Mode = Mode.MAJOR
    loop: bool = False
    surprise: float = 0.0  # 0..1
    guidance: float = 1.0  # style strength, 1..3
    seed: int = 0
    chords: list[Chord] | None = None  # current progression (for re-roll with locks)
    locked: list[bool] | None = None
    timing: bool = True  # the model chooses chord lengths (harmonic rhythm)
    bars: int | None = None  # total length in 4/4 bars; None = chosen from `pace`
    pace: HarmonicRhythm | None = None  # slow / medium / fast; None = medium (bars on auto)


@dataclass
class Scored:
    candidate: Candidate
    score: float
    features: dict[str, float]
    twists: list[int]


@dataclass
class Result:
    best: Scored
    alternatives: list[Scored]
    twist_positions: list[int]
    considered: int
    request: Request = field(repr=False, default_factory=Request)


def twist_budget(surprise: float, n: int, rng: np.random.Generator) -> int:
    """0%: 0, 25%: 1, 50%: 1-2, 75%: 2, 100%: 3, interpolated; scaled when n > 8."""
    s = float(np.clip(surprise, 0.0, 1.0))
    points = [(0.0, 0.0), (0.25, 1.0), (0.5, 1.5), (0.75, 2.0), (1.0, 3.0)]
    for (x0, y0), (x1, y1) in itertools.pairwise(points):
        if s <= x1:
            k = y0 + (y1 - y0) * (s - x0) / (x1 - x0)
            break
    k *= max(1.0, n / 8.0)
    base = math.floor(k)
    return int(base + (1 if rng.random() < k - base else 0))


def twist_positions(
    n: int, k: int, locked: Sequence[bool] | None, loop: bool, rng: np.random.Generator
) -> list[int]:
    """Never the first chord or a locked one; prefer odd (second-half-of-bar) positions and the
    chord before the loop point."""
    allowed = [i for i in range(1, n) if not (locked and locked[i])]
    if not allowed or k <= 0:
        return []
    w = np.array([2.0 if i % 2 == 1 else 1.0 for i in allowed])
    if loop:
        w[allowed.index(n - 1)] *= 1.5 if (n - 1) in allowed else 1.0
    k = min(k, len(allowed))
    pick = rng.choice(len(allowed), size=k, replace=False, p=w / w.sum())
    return sorted(allowed[i] for i in pick)


def tension(c: Chord, mode: Mode) -> float:
    """Rough harmonic tension: function, colour, distance from the tonic."""
    t = {0: 0.0, 5: 1.0, 9: 0.8, 4: 0.9, 2: 1.2, 7: 2.0, 11: 2.2}.get(c.degree, 1.6)
    if c.degree not in MODE_SCALES[mode]:
        t += 1.0
    if c.quality.value in ("dom7", "dim7", "m7b5", "aug", "dim"):
        t += 0.8
    t += 0.3 * len(c.extensions)
    if c.bass is not None:
        t += 0.3
    return t


def tension_arc(chords: Sequence[Chord], mode: Mode) -> float:
    """1 when tension builds and then releases (peak around two thirds), 0 when inverted."""
    n = len(chords)
    if n < 3:
        return 0.5
    ts = np.array([tension(c, mode) for c in chords])
    x = np.linspace(0, 1, n)
    target = np.where(x <= 2 / 3, x / (2 / 3), (1 - x) / (1 / 3))
    if ts.std() < 1e-9:
        return 0.3
    r = float(np.corrcoef(ts, target)[0, 1])
    return (r + 1) / 2


def variety(chords: Sequence[Chord]) -> float:
    """Distinct chords / length, minus 0.5 for a repeated bigram and 0.3 per immediate repeat
    (training data collapses repeats, so back-to-back duplicates mostly waste a slot)."""
    keys = [(c.degree, c.quality, c.extensions, c.bass) for c in chords]
    distinct = len(set(keys)) / len(keys)
    bigrams = list(itertools.pairwise(keys))
    repeated = len(bigrams) != len(set(bigrams))
    immediate = sum(1 for a, b in bigrams if a == b)
    return max(0.0, distinct - (0.5 if repeated else 0.0) - 0.3 * immediate)


def bigram_set(chords: Sequence[Chord]) -> set[tuple[object, ...]]:
    keys = [(c.degree, c.quality, c.extensions, c.bass) for c in chords]
    return set(itertools.pairwise(keys))


BAR = 16  # sixteenths in a 4/4 bar
LOOP_BARS = (1, 2, 4, 8, 16)  # phrase lengths a loop may take when bars is on auto


def pace_of(n: int, sixteenths: int) -> HarmonicRhythm:
    """The HRHY label for n chords over `sixteenths` (same thresholds as the data labels:
    ml.data.labels.harmonic_rhythm)."""
    mean = sixteenths / max(n, 1)
    if mean < 8:
        return HarmonicRhythm.FAST
    if mean < 24:
        return HarmonicRhythm.MEDIUM
    return HarmonicRhythm.SLOW


def bar_choices(n: int, bars: int | None, pace: HarmonicRhythm | None, loop: bool) -> list[int]:
    """Bar counts a progression of n chords may fill: `bars` when set; otherwise the
    phrase-friendly counts (1, 2, 4, 8, 16 for loops; any 1..16 otherwise) whose average
    chord length matches `pace` (default medium)."""
    if bars:
        return [bars]
    pace = pace or HarmonicRhythm.MEDIUM
    # Never faster than a chord per beat, nor longer than the longest chord token allows.
    longest = max(DURATIONS)
    pool = [b for b in (LOOP_BARS if loop else range(1, 17)) if 4 * n <= b * BAR <= longest * n]
    pool = pool or [max(1, -(-n // 4))]
    choices = [b for b in pool if pace_of(n, b * BAR) == pace]
    if not choices:  # e.g. 16 chords "slow": the bar count nearest that pace
        mid = {HarmonicRhythm.FAST: 4, HarmonicRhythm.MEDIUM: 16, HarmonicRhythm.SLOW: 32}
        choices = [min(pool, key=lambda b: abs(b * BAR / n - mid.get(pace, 16)))]
    return choices


@dataclass(frozen=True, slots=True)
class TimingPlan:
    hrhy: HarmonicRhythm
    totals: frozenset[int]  # allowed sums of the generated chords' lengths (sixteenths)
    min_duration: int  # shortest generated chord (sixteenths)


def timing_plan(
    req: Request,
    reach_for: Callable[[int], Sequence[frozenset[int]]],
    generated: int,
    locked_sum: int,
) -> TimingPlan | None:
    """Bars, HRHY and the length floor for a request, or None when lengths cannot be
    generated (timing off, or no bar count can be filled). `reach_for(floor)[m]` = totals m
    durations of at least `floor` can add up to."""
    if not req.timing or generated < 1:
        return None
    n = req.length
    choices = bar_choices(n, req.bars, req.pace, req.loop)
    space = [b * BAR - locked_sum for b in choices]
    # A beat per chord when the bars allow it, else an 8th, else anything.
    for floor in (4, 2, 1):
        reach = reach_for(floor)[generated]
        totals = frozenset(t for t in space if t in reach)
        if totals:
            # The label follows the average length (all auto choices share it).
            return TimingPlan(pace_of(n, min(choices) * BAR), totals, floor)
    return None


def passes_hard_filters(c: Candidate, req: Request) -> bool:
    n = req.length
    chords = c.chords
    if len(chords) != n:
        return False
    for i in range(2, n):
        if chords[i].harmony_equals(chords[i - 1]) and chords[i - 1].harmony_equals(chords[i - 2]):
            return False  # more than 2 identical chords in a row
    keys = {(x.degree, x.quality, x.extensions, x.bass) for x in chords}
    if n >= 4 and len(keys) < min(3, n):
        return False
    if req.locked and req.chords:
        for i, lk in enumerate(req.locked):
            if lk and not chords[i].harmony_equals(req.chords[i]):
                return False
    return True


class Composer:
    def __init__(
        self,
        generator: Generator,
        index: CorpusIndex | None = None,
        voice_cost: VoiceCost | None = None,
        config: Path = CONFIG,
    ) -> None:
        self.gen = generator
        self.index = index
        self.voice_cost = voice_cost
        cfg = json.loads(config.read_text())
        self.weights: dict[str, float] = cfg["weights"]
        self.sampling: dict[str, float] = cfg["sampling"]
        self.band = (float(cfg["surprise"]["band_low"]), float(cfg["surprise"]["band_high"]))
        self.median = float(cfg["surprise"]["resolution_median"])
        self.cplx_targets: list[float] = cfg["complexity_targets"]
        self.repeat_rate: list[float] = cfg.get("repeat_rate", [])  # by length (calibrated)
        self.history: list[list[Chord]] = []

    # ----------------------------------------------------------------------------------

    def controls(
        self,
        req: Request,
        style_dropped: bool = False,
        hrhy: HarmonicRhythm = HarmonicRhythm.UNKNOWN,
    ) -> Controls:
        bucket = None if req.complexity is None else int(np.clip(round(req.complexity), 1, 5))
        return Controls(
            style=None if style_dropped else req.style,
            complexity=bucket,
            mode=req.mode,
            length=req.length,
            harmonic_rhythm=hrhy,
            loop=req.loop,
        )

    def plan(self, req: Request) -> TimingPlan | None:
        if req.chords and req.locked and any(req.locked):
            kept = [c for c, lk in zip(req.chords, req.locked, strict=True) if lk]
            if any(c.duration is None for c in kept):
                return None  # locked chords without lengths: keep the progression untimed
            return timing_plan(
                req, self.gen.reach_for, req.length - len(kept), sum(c.duration or 0 for c in kept)
            )
        return timing_plan(req, self.gen.reach_for, req.length, 0)

    def target_complexity(self, slider: float) -> float:
        """Measured-complexity target for a continuous slider value (interpolated)."""
        s = float(np.clip(slider, 1.0, 5.0)) - 1.0
        lo = math.floor(s)
        hi = min(lo + 1, 4)
        f = s - lo
        return self.cplx_targets[lo] * (1 - f) + self.cplx_targets[hi] * f

    def compose(self, req: Request) -> Result:
        rng = np.random.default_rng(req.seed)
        k = twist_budget(req.surprise, req.length, rng)
        twists = twist_positions(req.length, k, req.locked, req.loop, rng)
        # The sampler counts *generated* chords; with locks, map chord indices accordingly.
        if req.chords and req.locked and any(req.locked):
            generated = [i for i in range(req.length) if not req.locked[i]]
            sample_twists = frozenset(generated.index(i) for i in twists if i in generated)
        else:
            sample_twists = frozenset(twists)
        plan = self.plan(req)
        hrhy = plan.hrhy if plan else HarmonicRhythm.UNKNOWN
        params = SampleParams(
            num=int(self.sampling["candidates"]),
            temperature=float(self.sampling["temperature"]),
            top_p=float(self.sampling["top_p"]),
            guidance=req.guidance,
            with_durations=plan is not None,
            duration_totals=plan.totals if plan else None,
            min_duration=plan.min_duration if plan else 1,
            twist_positions=sample_twists,
            twist_temperature=float(self.sampling["twist_temperature"]),
        )
        controls = self.controls(req, hrhy=hrhy)
        uncond = (
            self.controls(req, style_dropped=True, hrhy=hrhy)
            if req.guidance != 1.0 and req.style
            else None
        )
        pool: list[Candidate] = []
        rounds = 1 + (int(self.sampling["extra_rounds"]) if twists else 0)
        for r in range(rounds):
            seed = int(req.seed) * 7919 + r
            if req.chords and req.locked and any(req.locked):
                cands = self.gen.infill(controls, req.chords, req.locked, seed, params, uncond)
            else:
                cands = self.gen.generate(controls, req.length, seed, params, uncond)
            pool += [c for c in cands if passes_hard_filters(c, req)]
            if not twists or sum(self._twists_ok(c, twists) for c in pool) >= 8:
                break
        if not pool:  # nothing survived the filters: relax to anything well-formed
            pool = self.gen.generate(controls, req.length, req.seed, params, uncond)
        if twists:
            good = [c for c in pool if self._twists_ok(c, twists)]
            if good:
                pool = good
        pool = self._match_repeats(pool, req, rng)
        scored = self.rerank(pool, req, twists)
        # Alternatives: the next best *distinct* progressions.
        unique: list[Scored] = []
        seen: set[tuple[object, ...]] = set()
        for s in scored:
            key = tuple((c.degree, c.quality, c.extensions, c.bass) for c in s.candidate.chords)
            if key not in seen:
                seen.add(key)
                unique.append(s)
        best = unique[0]
        self.history = ([*self.history, best.candidate.chords])[-20:]
        return Result(best, unique[1:4], twists, len(pool), req)

    def _match_repeats(
        self, pool: list[Candidate], req: Request, rng: np.random.Generator
    ) -> list[Candidate]:
        """Repeated cycles (C F G C F G) at the rate real progressions of this length have:
        one seeded draw decides whether this progression repeats, then the pool keeps only
        candidates that agree (all of it if none do). Re-rolls with locks are left alone."""
        if req.length >= len(self.repeat_rate) or (req.chords and req.locked and any(req.locked)):
            return pool
        want = bool(rng.random() < self.repeat_rate[req.length])
        match = [c for c in pool if (cycle_period(c.chords) < len(c.chords)) == want]
        return match or pool

    def _twists_ok(self, c: Candidate, twists: Sequence[int]) -> bool:
        lo, hi = self.band
        for i in twists:
            s = -c.chord_logprobs[i]
            if not lo <= s <= hi:
                return False
            if i + 1 < len(c.chords) and -c.chord_logprobs[i + 1] >= self.median:
                return False
        return True

    # ----------------------------------------------------------------------------------

    def features(self, c: Candidate, req: Request, twists: Sequence[int]) -> dict[str, float]:
        chords = c.chords
        n = len(chords)
        lps = [lp for i, lp in enumerate(c.chord_logprobs) if i not in twists and lp != 0.0]
        f: dict[str, float] = {}
        f["loglik"] = float(np.mean(lps)) if lps else 0.0  # min-max normalised in rerank()
        f["voice_leading"] = self.voice_cost(chords) / max(n - 1, 1) if self.voice_cost else 0.0
        f["tension_arc"] = tension_arc(chords, req.mode)
        f["loop_closure"] = (1.0 if loops(chords) else 0.0) if req.loop else 0.0
        if req.complexity is None:
            f["complexity_match"] = 0.5
        else:
            diff = abs(window_complexity(chords, req.mode) - self.target_complexity(req.complexity))
            f["complexity_match"] = max(0.0, 1.0 - diff / 1.0)
        k = len(twists)
        high = sum(1 for lp in c.chord_logprobs if -lp >= self.band[0])
        f["surprise_match"] = max(0.0, 1.0 - abs(high - k) / max(k, 1))
        f["variety"] = variety(chords)
        easy = req.complexity is not None and req.complexity < 1.5
        f["cliche"] = 0.0 if easy or self.index is None else float(self.index.cliche(chords))
        f["memorised"] = float(self.index.memorised(chords)) if self.index is not None else 0.0
        mine = bigram_set(chords)
        sims = [len(mine & bigram_set(h)) / max(len(mine | bigram_set(h)), 1) for h in self.history]
        f["session_history"] = max(sims) if sims else 0.0
        return f

    def rerank(
        self, pool: Sequence[Candidate], req: Request, twists: Sequence[int]
    ) -> list[Scored]:
        feats = [self.features(c, req, twists) for c in pool]
        # Batch-relative features (likelihood, voice-leading) are min-max scaled to 0..1.
        for name in ("loglik", "voice_leading"):
            vals = np.array([f[name] for f in feats])
            lo, hi = float(vals.min()), float(vals.max())
            for f in feats:
                f[name] = 0.5 if hi - lo < 1e-9 else (f[name] - lo) / (hi - lo)
        out = []
        for c, f in zip(pool, feats, strict=True):
            score = sum(self.weights[k] * f[k] for k in FEATURES)
            out.append(Scored(c, float(score), f, list(twists)))
        out.sort(key=lambda s: s.score, reverse=True)
        return out


def engine_voice_cost(tonic: int = 0) -> VoiceCost | None:
    """Total voice-leading movement from the C++ voicing engine, if it is built."""
    from ml.engine import ENGINE

    if ENGINE is None:
        return None
    engine = ENGINE

    def cost(chords: Sequence[Chord]) -> float:
        out = engine.voice([c.to_json() for c in chords], tonic, {"style": "auto"})
        total = 0.0
        for a, b in itertools.pairwise(out):
            na, nb = sorted(a["notes"]), sorted(b["notes"])
            if len(na) == len(nb):
                total += sum(abs(x - y) for x, y in zip(na, nb, strict=True))
            else:
                total += sum(min(abs(x - y) for y in nb) for x in na)
        return total

    return cost


def load_composer(checkpoint: Path, device: torch.device | None = None) -> Composer:
    dev = device or torch.device("mps" if torch.backends.mps.is_available() else "cpu")
    gen = Generator.load(checkpoint, dev)
    index_dir = Path("artifacts/index")
    index = CorpusIndex.load(index_dir) if (index_dir / "runs6.npy").exists() else None
    return Composer(gen, index, engine_voice_cost())
