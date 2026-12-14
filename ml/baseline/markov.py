"""Variable-order Markov baseline (docs/DESIGN.md "Baseline Markov model").

States are whole chords (degree, quality, extensions, bass). Interpolated Kneser–Ney, orders
1–3. Hierarchy: global -> per mode -> per (style, complexity bucket, mode) cell. A table is only
used with at least 2,000 transitions; each level smooths into the level above instead of into a
unigram, so sparse cells back off to the global table as the spec asks. (Mode is an addition
to the spec's cells, so a minor request gets minor harmony and the A/B comparison is fair.)

    uv run python -m ml.baseline.markov train     # fit on the train split, report test perplexity
    uv run python -m ml.baseline.markov sample --style jazz --cplx 4 --n 8 --seed 1
"""

from __future__ import annotations

import argparse
import json
import math
import pickle
from collections import Counter, defaultdict
from collections.abc import Iterable, Sequence
from dataclasses import dataclass, field
from pathlib import Path

import numpy as np
import numpy.typing as npt
import pyarrow.parquet as pq

from ml.core.chord import Chord
from ml.core.codec import decode_chords

F = npt.NDArray[np.float64]
BOS, EOS, UNK = 0, 1, 2
SPECIAL = ("<s>", "</s>", "<unk>")
DISCOUNT = 0.75
MIN_CELL_TRANSITIONS = 2000
ORDER = 3


def state_of(c: Chord) -> str:
    ext = "+".join(e.value for e in c.extensions)
    return f"{c.degree},{c.quality.value},{ext},{'' if c.bass is None else c.bass}"


def chord_of(state: str) -> Chord:
    return decode_chords(state + ",")[0]


@dataclass
class KNTable:
    """Interpolated Kneser–Ney counts for one corpus (global or a cell)."""

    order: int = ORDER
    # counts[n][context] = Counter(next -> count); context is a tuple of length n-1
    counts: list[dict[tuple[int, ...], Counter[int]]] = field(default_factory=list)
    transitions: int = 0

    def fit(self, sequences: Iterable[Sequence[int]]) -> KNTable:
        highest: dict[tuple[int, ...], Counter[int]] = defaultdict(Counter)
        for seq in sequences:
            padded = [BOS] * (self.order - 1) + list(seq) + [EOS]
            for i in range(self.order - 1, len(padded)):
                ctx = tuple(padded[i - self.order + 1 : i])
                highest[ctx][padded[i]] += 1
                self.transitions += 1
        # Lower orders use continuation counts: distinct contexts a word follows.
        levels: list[dict[tuple[int, ...], Counter[int]]] = [dict(highest)]
        for _ in range(self.order - 1):
            upper = levels[-1]
            lower: dict[tuple[int, ...], Counter[int]] = defaultdict(Counter)
            for ctx, nxt in upper.items():
                for w in nxt:
                    lower[ctx[1:]][w] += 1
            levels.append(dict(lower))
        self.counts = list(reversed(levels))  # counts[0]: unigram (empty context)
        return self

    def _totals(self, n: int, ctx: tuple[int, ...]) -> tuple[int, int]:
        cache = self.__dict__.setdefault("_tot", {})
        key = (n, ctx)
        if key not in cache:
            nxt = self.counts[n].get(ctx)
            cache[key] = (sum(nxt.values()), len(nxt)) if nxt else (0, 0)
        return cache[key]  # type: ignore[no-any-return]

    def prob(
        self, w: int, history: Sequence[int], vocab: int, base: float | None, base_bos: float = 0.0
    ) -> float:
        """Scalar P(w | history), exactly `dist(history)[w]`, in O(order)."""
        if w == BOS:
            return 0.0
        raw = self._raw(w, history, vocab, base)
        raw_bos = self._raw(BOS, history, vocab, base_bos if base is not None else None)
        return raw / (1.0 - raw_bos)

    def _raw(self, w: int, history: Sequence[int], vocab: int, base: float | None) -> float:
        h = [BOS] * (self.order - 1) + list(history)
        if base is None:
            total, distinct = self._totals(0, ())
            uni = self.counts[0].get((), Counter())
            p = 1.0 / vocab
            if total:
                p = max(uni.get(w, 0) - DISCOUNT, 0.0) / total + DISCOUNT * distinct / total * p
        else:
            p = base
        for n in range(1, self.order):
            ctx = tuple(h[len(h) - n :])
            total, distinct = self._totals(n, ctx)
            if not total:
                continue
            c = self.counts[n][ctx].get(w, 0)
            p = max(c - DISCOUNT, 0.0) / total + DISCOUNT * distinct / total * p
        return p

    def dist(self, history: Sequence[int], vocab: int, base: F | None) -> F:
        """P(. | history) as a dense vector over the vocabulary."""
        h = [BOS] * (self.order - 1) + list(history)
        if base is None:  # bottom: continuation unigram, interpolated with uniform
            uni = self.counts[0].get((), Counter())
            p = np.full(vocab, 1.0 / vocab)
            total = sum(uni.values())
            if total:
                vec = np.zeros(vocab)
                for w, c in uni.items():
                    vec[w] = max(c - DISCOUNT, 0.0)
                lam = DISCOUNT * len(uni) / total
                p = vec / total + lam * p
        else:
            p = base.copy()
        for n in range(1, self.order):
            ctx = tuple(h[len(h) - n :]) if n else ()
            nxt = self.counts[n].get(ctx)
            if not nxt:
                continue
            total = sum(nxt.values())
            vec = np.zeros(vocab)
            for w, c in nxt.items():
                vec[w] = max(c - DISCOUNT, 0.0)
            lam = DISCOUNT * len(nxt) / total
            p = vec / total + lam * p
        p[BOS] = 0.0
        return p / p.sum()


@dataclass
class MarkovModel:
    states: list[str]
    index: dict[str, int]
    global_table: KNTable
    cells: dict[tuple[str, int, str], KNTable]
    modes: dict[str, KNTable] = field(default_factory=dict)

    @property
    def vocab(self) -> int:
        return len(self.states)

    def encode(self, chords: Sequence[Chord]) -> list[int]:
        return [self.index.get(state_of(c), UNK) for c in chords]

    def dist(
        self, history: Sequence[int], style: str | None = None, cplx: int | None = None,
        mode: str | None = None,
    ) -> F:  # fmt: skip
        p = self.global_table.dist(history, self.vocab, None)
        mt = self.modes.get(mode or "")
        if mt is not None:
            p = mt.dist(history, self.vocab, p)
        cell = self.cells.get((style or "", cplx or 0, mode or ""))
        if cell is not None:
            p = cell.dist(history, self.vocab, p)
        return p

    def prob(
        self, w: int, history: Sequence[int], style: str | None = None, cplx: int | None = None,
        mode: str | None = None,
    ) -> float:  # fmt: skip
        """Scalar probability, exactly dist(history)[w]."""
        p = self.global_table.prob(w, history, self.vocab, None)
        mt = self.modes.get(mode or "")
        if mt is not None:
            p = mt.prob(w, history, self.vocab, p)
        cell = self.cells.get((style or "", cplx or 0, mode or ""))
        if cell is not None:
            p = cell.prob(w, history, self.vocab, p)
        return p

    def logprob(
        self, chords: Sequence[Chord], style: str | None, cplx: int | None, mode: str | None = None
    ) -> tuple[float, int]:
        """Total natural-log probability of the chords plus EOS, and the number of events."""
        ids = [*self.encode(chords), EOS]
        lp = 0.0
        for i, w in enumerate(ids):
            p = self.prob(w, ids[max(0, i - ORDER + 1) : i], style, cplx, mode)
            lp += math.log(max(p, 1e-12))
        return lp, len(ids)

    def surprisal(
        self, chords: Sequence[Chord], style: str | None, cplx: int | None, mode: str | None = None
    ) -> list[float]:
        ids = self.encode(chords)
        out = []
        for i, w in enumerate(ids):
            p = self.prob(w, ids[max(0, i - ORDER + 1) : i], style, cplx, mode)
            out.append(-math.log(max(p, 1e-12)))
        return out


def load_windows(
    path: Path, split: str, columns: Sequence[str] = ("chords", "style", "cplx", "mode")
) -> dict[str, list]:  # type: ignore[type-arg]
    t = pq.read_table(path, columns=["split", *columns], filters=[("split", "=", split)])
    return {c: t.column(c).to_pylist() for c in columns}


def train(data: Path, min_count: int = 2) -> MarkovModel:
    w = load_windows(data, "train")
    seqs = [decode_chords(c) for c in w["chords"]]
    counts: Counter[str] = Counter(state_of(c) for s in seqs for c in s)
    states = list(SPECIAL) + sorted(s for s, n in counts.items() if n >= min_count)
    index = {s: i for i, s in enumerate(states)}

    def ids(s: Sequence[Chord]) -> list[int]:
        return [index.get(state_of(c), UNK) for c in s]

    encoded = [ids(s) for s in seqs]
    global_table = KNTable().fit(encoded)
    by_cell: dict[tuple[str, int, str], list[list[int]]] = defaultdict(list)
    by_mode: dict[str, list[list[int]]] = defaultdict(list)
    for e, style, cplx, mode in zip(encoded, w["style"], w["cplx"], w["mode"], strict=True):
        by_cell[(style, cplx, mode)].append(e)
        by_mode[mode].append(e)

    def enough(seqs: list[list[int]]) -> bool:
        return sum(len(s) + 1 for s in seqs) >= MIN_CELL_TRANSITIONS

    cells = {k: KNTable().fit(v) for k, v in by_cell.items() if enough(v)}
    modes = {k: KNTable().fit(v) for k, v in by_mode.items() if enough(v)}
    return MarkovModel(states, index, global_table, cells, modes)


# --------------------------------------------------------------------------------------
# Generation


def _sample(p: F, rng: np.random.Generator, temperature: float) -> int:
    q = np.power(np.maximum(p, 1e-300), 1.0 / temperature)
    q[BOS] = q[UNK] = q[EOS] = 0.0
    q /= q.sum()
    return int(rng.choice(len(q), p=q))


def generate(
    model: MarkovModel,
    n: int,
    seed: int,
    style: str | None = None,
    cplx: int | None = None,
    loop: bool = False,
    temperature: float = 1.0,
    max_tries: int = 500,
    mode: str | None = None,
) -> list[Chord]:
    """Forward sampling; with `loop`, rejection sampling (up to 500 tries) for a last chord
    that leads back into the first, scored by the order-1 transition probability."""
    rng = np.random.default_rng(seed)
    best: tuple[float, list[int]] = (-1.0, [])
    for _ in range(max_tries if loop else 1):
        seq: list[int] = []
        while len(seq) < n:
            p = model.dist(seq[-(ORDER - 1) :], style, cplx, mode).copy()
            if len(seq) >= 2 and seq[-1] == seq[-2]:
                p[seq[-1]] = 0.0  # never three identical chords in a row
            if seq:
                p[seq[-1]] *= 0.05  # collapsed training data: repeats are rare
            seq.append(_sample(p, rng, temperature))
        if not loop:
            best = (1.0, seq)
            break
        closure = model.dist([seq[-1]], style, cplx, mode)[seq[0]]
        if closure > best[0]:
            best = (closure, seq)
        if closure >= 0.05:
            break
    return [chord_of(model.states[i]) for i in best[1]]


def reroll(
    model: MarkovModel,
    chords: Sequence[Chord],
    locked: Sequence[bool],
    seed: int,
    style: str | None = None,
    cplx: int | None = None,
    sweeps: int = 50,
    temperature: float = 1.0,
    mode: str | None = None,
) -> list[Chord]:
    """Gibbs sampling over the unlocked positions using bigram scores of both neighbours."""
    rng = np.random.default_rng(seed)
    seq = model.encode(chords)
    for i, lk in enumerate(locked):
        if not lk:
            seq[i] = _sample(
                model.dist(seq[max(0, i - 1) : i], style, cplx, mode), rng, temperature
            )
    for _ in range(sweeps):
        for i, lk in enumerate(locked):
            if lk:
                continue
            p = model.dist(seq[i - 1 : i] if i else [], style, cplx, mode).copy()
            p[BOS] = p[EOS] = p[UNK] = 0.0
            if i + 1 < len(seq):
                # Score only the most likely candidates against the right neighbour.
                cand = np.argsort(p)[-200:]
                q = np.zeros_like(p)
                nxt = seq[i + 1]
                for c in cand:
                    q[c] = p[c] * model.prob(nxt, [int(c)], style, cplx, mode)
                p = q
            seq[i] = _sample(p, rng, temperature)
    return [chord_of(model.states[i]) for i in seq]


# --------------------------------------------------------------------------------------
# CLI


def perplexity(model: MarkovModel, data: Path, split: str = "test", limit: int = 50_000) -> float:
    w = load_windows(data, split)
    total_lp, total_n = 0.0, 0
    rows = list(zip(w["chords"], w["style"], w["cplx"], w["mode"], strict=True))[:limit]
    for chords_text, style, cplx, mode in rows:
        lp, n = model.logprob(decode_chords(chords_text), style, cplx, mode)
        total_lp += lp
        total_n += n
    return math.exp(-total_lp / total_n)


MODEL_PATH = Path("artifacts/markov/model.pkl")


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)
    t = sub.add_parser("train")
    t.add_argument("--data", type=Path, default=Path("data/processed/windows.parquet"))
    s = sub.add_parser("sample")
    s.add_argument("--style")
    s.add_argument("--cplx", type=int)
    s.add_argument("--n", type=int, default=8)
    s.add_argument("--seed", type=int, default=0)
    s.add_argument("--loop", action="store_true")
    s.add_argument("--mode", default="major")
    args = ap.parse_args(argv)
    if args.cmd == "train":
        # Build through the importable module so the pickle names ml.baseline.markov classes,
        # not __main__ ones (which other processes could not unpickle).
        from ml.baseline import markov as module

        model = module.train(args.data)
        MODEL_PATH.parent.mkdir(parents=True, exist_ok=True)
        with open(MODEL_PATH, "wb") as f:
            pickle.dump(model, f)
        ppl = module.perplexity(model, args.data)
        out = {"states": model.vocab, "cells": len(model.cells), "test_perplexity_per_chord": ppl}
        (MODEL_PATH.parent / "metrics.json").write_text(json.dumps(out, indent=1))
        print(json.dumps(out, indent=1))
    else:
        with open(MODEL_PATH, "rb") as f:
            model = pickle.load(f)
        from ml.core.format import chord_symbol
        from ml.core.key import Key

        chords = generate(
            model, args.n, args.seed, args.style, args.cplx, args.loop, mode=args.mode
        )
        print(" ".join(chord_symbol(c, Key(0)) for c in chords))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
