"""Key annotations and key detection (spec step 3).

Detection scores all 24 major/minor keys with the spec's ingredients: duration-weighted
chord-tone mass relative to the candidate tonic (scale fit), tonic-triad evidence, first/last
chord bonuses, plus dominant (V) and subdominant (IV/iv) evidence. Instead of hand-set
bonuses, the weights are learned as a conditional softmax over the 24 keys from songs with
annotated keys (`fit_key_model`, run by `python -m ml.data.key_eval`), and the softmax
probability of the best key is the confidence. A refinement step labels dorian/mixolydian.
See docs/decisions/0005-data-pipeline.md.
"""

from __future__ import annotations

import itertools
import json
import re
from collections.abc import Sequence
from dataclasses import dataclass
from pathlib import Path

import numpy as np
import numpy.typing as npt

from ml.core.chord import Quality
from ml.core.key import Mode
from ml.data.parse_chord import NOTE_PC, ParsedChord

F = npt.NDArray[np.float64]

# Semitones of each quality's chord tones above the root.
QUALITY_TONES: dict[Quality, tuple[int, ...]] = {
    Quality.MAJ: (0, 4, 7), Quality.MIN: (0, 3, 7), Quality.DIM: (0, 3, 6),
    Quality.AUG: (0, 4, 8), Quality.SUS2: (0, 2, 7), Quality.SUS4: (0, 5, 7),
    Quality.DOM7: (0, 4, 7, 10), Quality.MAJ7: (0, 4, 7, 11), Quality.MIN7: (0, 3, 7, 10),
    Quality.M7B5: (0, 3, 6, 10), Quality.DIM7: (0, 3, 6, 9), Quality.MINMAJ7: (0, 3, 7, 11),
    Quality.MAJ6: (0, 4, 7, 9), Quality.MIN6: (0, 3, 7, 9), Quality.POWER: (0, 7),
    Quality.DOM7SUS4: (0, 5, 7, 10),
}  # fmt: skip
MAJOR_THIRD = {Quality.MAJ, Quality.DOM7, Quality.MAJ7, Quality.MAJ6, Quality.AUG}
MINOR_THIRD = {Quality.MIN, Quality.MIN7, Quality.MINMAJ7, Quality.MIN6}


@dataclass(frozen=True, slots=True)
class KeyGuess:
    tonic: int
    mode: Mode
    confidence: float


N_FEATURES = 12 + 14  # relative pitch-class mass + chord-function and cadence evidence


def key_features(chords: Sequence[ParsedChord], durations: Sequence[float]) -> F:
    """Features for every candidate key: array (24, N_FEATURES). Key k < 12 is major on
    tonic k; k >= 12 is minor on tonic k - 12. Features are relative to the candidate tonic,
    so one weight vector per mode scores all 12 transpositions."""
    pc = np.zeros(12)
    total = 0.0
    roots_major = np.zeros(12)  # duration of root-position major-third chords on each root
    roots_minor = np.zeros(12)
    roots_any = np.zeros(12)
    dom7 = np.zeros(12)  # dominant-seventh (or major) chords on each root
    for c, d in zip(chords, durations, strict=True):
        tones = QUALITY_TONES[c.quality]
        for t in tones:
            pc[(c.root + t) % 12] += d / len(tones)
        inverted = c.bass is not None and c.bass != c.root
        if c.quality in MAJOR_THIRD and not inverted:
            roots_major[c.root] += d
        if c.quality in MINOR_THIRD and not inverted:
            roots_minor[c.root] += d
        if c.quality in (Quality.DOM7, Quality.MAJ, Quality.DOM7SUS4):
            dom7[c.root] += d
        roots_any[c.root] += d
        total += d
    # Cadences: a major-third chord resolving down a fifth (V -> I) or a fourth (IV -> I).
    to_major = np.zeros(12)  # V -> I where I has a major third, indexed by I's root
    to_minor = np.zeros(12)
    plagal = np.zeros(12)
    pairs = max(len(chords) - 1, 1)
    for a, b in itertools.pairwise(chords):
        if a.quality not in (Quality.DOM7, Quality.MAJ, Quality.DOM7SUS4, Quality.AUG):
            continue
        if (a.root - b.root) % 12 == 7:
            if b.quality in MAJOR_THIRD:
                to_major[b.root] += 1 / pairs
            elif b.quality in MINOR_THIRD:
                to_minor[b.root] += 1 / pairs
        elif (a.root - b.root) % 12 == 5 and b.quality in MAJOR_THIRD:
            plagal[b.root] += 1 / pairs
    if total > 0:
        pc /= total
        roots_major /= total
        roots_minor /= total
        roots_any /= total
        dom7 /= total
    out = np.zeros((24, N_FEATURES))
    first: ParsedChord | None = chords[0] if chords else None
    last: ParsedChord | None = chords[-1] if chords else None
    for k in range(24):
        t, minor = k % 12, k >= 12
        out[k, :12] = np.roll(pc, -t)
        tonic_triad = roots_minor[t] if minor else roots_major[t]
        out[k, 12] = tonic_triad
        out[k, 13] = roots_any[t]
        out[k, 14] = dom7[(t + 7) % 12]  # V / V7
        out[k, 15] = (
            roots_major[(t + 5) % 12] if not minor else roots_minor[(t + 5) % 12]
        )  # IV / iv
        out[k, 20] = roots_major[t] if minor else roots_minor[t]  # tonic with the wrong third
        out[k, 21] = (to_minor if minor else to_major)[t]  # V -> i / V -> I
        out[k, 22] = to_minor[t] + to_major[t]
        out[k, 23] = plagal[t]
        # The relative key's tonic triad (vi in major, bIII in minor) competes with ours.
        out[k, 24] = roots_major[(t + 3) % 12] if minor else roots_minor[(t + 9) % 12]
        out[k, 25] = (to_major[(t + 3) % 12]) if minor else to_minor[(t + 9) % 12]
        for j, edge in ((16, first), (18, last)):
            if edge is None:
                continue
            match = edge.root == t and (
                (edge.quality in MINOR_THIRD) if minor else (edge.quality in MAJOR_THIRD)
            )
            out[k, j] = 1.0 if match else 0.0
            out[k, j + 1] = 1.0 if edge.root == t else 0.0
    return out


@dataclass(frozen=True, slots=True)
class KeyModel:
    """Conditional softmax over the 24 keys; one weight vector per mode."""

    w_major: tuple[float, ...]
    w_minor: tuple[float, ...]

    def scores(self, feats: F) -> F:
        """feats (24, F) or (n, 24, F) -> scores (24,) or (n, 24)."""
        w = np.stack([np.array(self.w_major)] * 12 + [np.array(self.w_minor)] * 12)
        return np.asarray((feats * w).sum(axis=-1), dtype=np.float64)

    def to_json(self) -> dict[str, list[float]]:
        return {"w_major": list(self.w_major), "w_minor": list(self.w_minor)}

    @staticmethod
    def from_json(obj: dict[str, list[float]]) -> KeyModel:
        return KeyModel(tuple(obj["w_major"]), tuple(obj["w_minor"]))


MODEL_FILE = Path(__file__).with_name("key_model.json")


def fit_key_model(
    feats: F,
    labels: npt.NDArray[np.int64],
    steps: int = 1500,
    l2: float = 1e-3,
    minor_weight: float | None = None,
) -> KeyModel:
    """Weighted maximum likelihood (softmax over 24 keys) with Adam; feats (n, 24, F).

    `minor_weight` up-weights minor-key songs; None balances the two modes so the model does
    not learn the corpora's strong major prior (which would drop most minor songs)."""
    n = feats.shape[0]
    is_minor = labels >= 12
    if minor_weight is None:
        minor_weight = int((~is_minor).sum()) / max(int(is_minor.sum()), 1)
    sw = np.where(is_minor, minor_weight, 1.0)
    sw = sw / sw.mean()
    w = np.zeros((2, N_FEATURES))
    m = np.zeros_like(w)
    v = np.zeros_like(w)
    mode_of_key = np.array([0] * 12 + [1] * 12)
    for step in range(1, steps + 1):
        s = (feats * w[mode_of_key]).sum(axis=-1)
        s -= s.max(axis=1, keepdims=True)
        prob = np.exp(s)
        prob /= prob.sum(axis=1, keepdims=True)
        prob[np.arange(n), labels] -= 1.0  # d(-loglik)/ds
        prob *= sw[:, None]
        grad_k = (prob[:, :, None] * feats).sum(axis=0) / n  # (24, F)
        grad = np.stack([grad_k[:12].sum(axis=0), grad_k[12:].sum(axis=0)]) + l2 * w
        m = 0.9 * m + 0.1 * grad
        v = 0.999 * v + 0.001 * grad**2
        w -= 0.05 * (m / (1 - 0.9**step)) / (np.sqrt(v / (1 - 0.999**step)) + 1e-8)
    return KeyModel(tuple(float(x) for x in w[0]), tuple(float(x) for x in w[1]))


def load_key_model() -> KeyModel:
    return KeyModel.from_json(json.loads(MODEL_FILE.read_text()))


def probabilities(model: KeyModel, feats: F) -> F:
    s = model.scores(feats)
    s = s - s.max(axis=-1, keepdims=True)
    e = np.exp(s)
    return np.asarray(e / e.sum(axis=-1, keepdims=True), dtype=np.float64)


def detect_key(
    chords: Sequence[ParsedChord],
    durations: Sequence[float] | None = None,
    model: KeyModel | None = None,
) -> KeyGuess:
    mdl = model or load_key_model()
    d = list(durations) if durations is not None else [1.0] * len(chords)
    prob = probabilities(mdl, key_features(chords, d))
    k = int(np.argmax(prob))
    guess = KeyGuess(k % 12, Mode.MAJOR if k < 12 else Mode.MINOR, float(prob[k]))
    return refine_mode(guess, chords, d)


def refine_mode(
    guess: KeyGuess, chords: Sequence[ParsedChord], durations: Sequence[float]
) -> KeyGuess:
    """Relabel major as mixolydian (bVII used, leading tone avoided) and minor as dorian
    (major IV / natural 6 used, b6 avoided)."""
    t = guess.tonic
    mass = np.zeros(12)
    has_bvii_major = has_iv_major = False
    for c, d in zip(chords, durations, strict=True):
        for x in QUALITY_TONES[c.quality]:
            mass[(c.root + x - t) % 12] += d
        rel = (c.root - t) % 12
        if rel == 10 and c.quality in MAJOR_THIRD:
            has_bvii_major = True
        if rel == 5 and c.quality in MAJOR_THIRD:
            has_iv_major = True
    if guess.mode is Mode.MAJOR and has_bvii_major and mass[10] > 2.0 * mass[11]:
        return KeyGuess(t, Mode.MIXOLYDIAN, guess.confidence)
    if guess.mode is Mode.MINOR and has_iv_major and mass[9] > 2.0 * mass[8]:
        return KeyGuess(t, Mode.DORIAN, guess.confidence)
    return guess


def family(mode: Mode) -> Mode:
    """Major/minor family used when comparing keys (dorian -> minor, mixolydian -> major)."""
    if mode in (Mode.MINOR, Mode.DORIAN):
        return Mode.MINOR
    return Mode.MAJOR


# --------------------------------------------------------------------------------------
# Annotated key text from the corpora

_MODE_WORDS = {
    "major": Mode.MAJOR, "maj": Mode.MAJOR, "ionian": Mode.MAJOR, "": Mode.MAJOR,
    "minor": Mode.MINOR, "min": Mode.MINOR, "aeolian": Mode.MINOR, "-": Mode.MINOR,
    "m": Mode.MINOR, "dorian": Mode.DORIAN, "dor": Mode.DORIAN,
    "mixolydian": Mode.MIXOLYDIAN, "mix": Mode.MIXOLYDIAN,
}  # fmt: skip


def parse_key_text(text: str, flat_minus: bool = False) -> tuple[int, Mode] | None:
    """'C', 'A:minor', 'G:mix', 'Db-maj' (Weimar), 'E- major' (music21), 'C-' (iReal minor).

    `flat_minus`: '-' after the letter is a flat (music21) rather than minor (iReal).
    Returns None for unknown/atonal keys ('N', 'chrom', 'blues' etc. map to their tonic).
    """
    t = text.strip()
    if not t or t in ("N", "n", "X", "None"):
        return None
    m = re.fullmatch(r"([A-Ga-g])([b#♭♯]*)(-?)(?:[\s:_-]*)([A-Za-z]*)", t)
    if not m:
        return None
    letter, acc, minus, word = m.groups()
    pc = NOTE_PC[letter.upper()] + sum(-1 if c in "b♭" else 1 for c in acc)
    mode_word = word.lower()
    if minus and flat_minus:
        pc -= 1
        minus = ""
    if mode_word in _MODE_WORDS:
        mode = _MODE_WORDS[mode_word]
    elif mode_word in ("blues", "chrom", "lyd", "lydian", "phr", "phrygian", "loc", "locrian"):
        mode = Mode.OTHER
    else:
        return None
    if minus and not mode_word:
        mode = Mode.MINOR
    return pc % 12, mode
