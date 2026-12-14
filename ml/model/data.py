"""Training data for the transformer: vocab, pre-tokenised splits, batches, grammar.

    uv run python -m ml.model.data prepare     # vocab.json + {train,valid,test}.npz

Windows are tokenised once into flat arrays (chord tokens; controls stored separately as
token ids). Control dropout and the infilling rearrangement are applied per batch:

next-token  BOS STYLE CPLX MODE LEN HRHY LOOP SEP  c1 c2 ... cn  EOS
infilling   BOS STYLE CPLX MODE LEN HRHY LOOP SEP  c1 MASK_0 c4 MASK_1 c7  SEP
            MASK_0 c2 c3 MASK_1 c5 c6  EOS          (loss only on the part after the 2nd SEP)

Loss is computed on chord tokens and EOS only; predicting control tokens would just learn the
dropout noise (ADR 0006).
"""

from __future__ import annotations

import argparse
import json
from collections import Counter
from dataclasses import dataclass
from pathlib import Path

import numpy as np
import numpy.typing as npt
import pyarrow.parquet as pq

from ml.core.chord import Extension
from ml.core.codec import decode_chords
from ml.core.controls import HarmonicRhythm, Style
from ml.core.key import Mode
from ml.model.tokenizer import (
    BOS,
    EOS,
    NUM_MASKS,
    PAD,
    SEP,
    Tokenizer,
    Vocab,
)

DATA = Path("data/processed/windows.parquet")
OUT = Path("artifacts/data")
EXT_MIN_COUNT = 50
CONTROL_DROPOUT = 0.15
INFILL_SHARE = 0.4
I16 = npt.NDArray[np.int16]
I64 = npt.NDArray[np.int64]


def build_vocab(data: Path = DATA) -> Vocab:
    t = pq.read_table(data, columns=["chords"], filters=[("split", "=", "train")])
    combos: Counter[tuple[Extension, ...]] = Counter()
    for text in t.column("chords").to_pylist():
        for c in decode_chords(text):
            if c.extensions:
                combos[c.extensions] += 1
    return Vocab(c for c, n in combos.items() if n >= EXT_MIN_COUNT)


@dataclass
class Split:
    tokens: I16  # flat chord tokens
    offsets: I64  # (n + 1,) start of each window in `tokens`
    n_chords: npt.NDArray[np.int8]
    tokens_per_chord: npt.NDArray[np.int8]  # 4, or 5 with DUR
    controls: npt.NDArray[np.int16]  # (n, 6): STYLE CPLX MODE LEN HRHY LOOP token ids
    weight: npt.NDArray[np.float32]  # sampling weight
    source: npt.NDArray[np.int16]
    sources: list[str]

    def __len__(self) -> int:
        return len(self.offsets) - 1

    def save(self, path: Path) -> None:
        np.savez(
            path,
            tokens=self.tokens,
            offsets=self.offsets,
            n_chords=self.n_chords,
            tokens_per_chord=self.tokens_per_chord,
            controls=self.controls,
            weight=self.weight,
            source=self.source,
            sources=np.array(self.sources),
        )

    @staticmethod
    def load(path: Path) -> Split:
        z = np.load(path)
        return Split(
            z["tokens"],
            z["offsets"],
            z["n_chords"],
            z["tokens_per_chord"],
            z["controls"],
            z["weight"],
            z["source"],
            list(z["sources"]),
        )


def family(source: str) -> str:
    return source.split("/")[0].split("-")[0]


def encode_split(vocab: Vocab, split: str, data: Path = DATA) -> Split:
    tok = Tokenizer(vocab)
    cols = [
        "chords",
        "style",
        "cplx",
        "mode",
        "length",
        "hrhy",
        "loop",
        "timing",
        "weight",
        "source",
    ]
    t = pq.read_table(data, columns=cols, filters=[("split", "=", split)])
    d = {c: t.column(c).to_pylist() for c in cols}
    n = t.num_rows
    sources = sorted(set(d["source"]))
    src_idx = {s: i for i, s in enumerate(sources)}
    fam_counts = Counter(family(s) for s in d["source"])
    flat: list[int] = []
    offsets = np.zeros(n + 1, dtype=np.int64)
    n_chords = np.zeros(n, dtype=np.int8)
    tpc = np.zeros(n, dtype=np.int8)
    controls = np.zeros((n, 6), dtype=np.int16)
    weight = np.zeros(n, dtype=np.float32)
    source = np.zeros(n, dtype=np.int16)
    for i in range(n):
        chords = decode_chords(d["chords"][i])
        with_dur = bool(d["timing"][i]) and all(c.duration is not None for c in chords)
        for c in chords:
            flat += vocab.ids(tok.chord_tokens(c, with_duration=with_dur))
        offsets[i + 1] = len(flat)
        n_chords[i] = len(chords)
        tpc[i] = 5 if with_dur else 4
        style = d["style"][i]
        controls[i] = [
            vocab.id(f"STYLE_{style}")
            if style in {s.value for s in Style}
            else vocab.id("STYLE_any"),
            vocab.id(f"CPLX_{d['cplx'][i]}"),
            vocab.id(f"MODE_{Mode(d['mode'][i]).value}"),
            vocab.id(f"LEN_{len(chords)}"),
            vocab.id(f"HRHY_{HarmonicRhythm(d['hrhy'][i]).value}"),
            vocab.id("LOOP_yes" if d["loop"][i] else "LOOP_no"),
        ]
        # Families are re-balanced to sqrt(count) shares, then the source quality weight.
        f = family(d["source"][i])
        weight[i] = float(d["weight"][i]) / np.sqrt(fam_counts[f])
        source[i] = src_idx[d["source"][i]]
    return Split(
        np.array(flat, dtype=np.int16), offsets, n_chords, tpc, controls, weight, source, sources
    )


# --------------------------------------------------------------------------------------
# Batches


@dataclass
class Batch:
    tokens: I64  # (B, T) input
    targets: I64  # (B, T) next tokens, -100 where not scored
    infill: npt.NDArray[np.bool_]  # (B,) which rows are infilling examples


class Batcher:
    """Turns window indices into padded training batches (numpy; moved to torch by caller)."""

    def __init__(self, vocab: Vocab, split: Split, rng: np.random.Generator) -> None:
        self.v = vocab
        self.s = split
        self.rng = rng
        self.any_ids = np.array(
            [vocab.id(f"{p}_any") for p in ("STYLE", "CPLX", "MODE", "LEN", "HRHY", "LOOP")],
            dtype=np.int16,
        )
        self.bos, self.eos, self.sep, self.pad = (vocab.id(x) for x in (BOS, EOS, SEP, PAD))
        self.masks = [vocab.id(f"MASK_{k}") for k in range(NUM_MASKS)]

    def sample_indices(self, n: int) -> I64:
        """Weighted sampling with replacement (cumulative table built once)."""
        if getattr(self, "_cdf", None) is None:
            w = self.s.weight.astype(np.float64)
            self._cdf = np.cumsum(w) / w.sum()
        idx = np.searchsorted(self._cdf, self.rng.random(n), side="right")
        return np.minimum(idx, len(self.s) - 1).astype(np.int64)

    def controls(self, i: int, dropout: float) -> list[int]:
        c = self.s.controls[i].copy()
        drop = self.rng.random(6) < dropout
        c[drop] = self.any_ids[drop]
        return [self.bos, *c.tolist(), self.sep]

    def chords(self, i: int) -> list[list[int]]:
        a, b = self.s.offsets[i], self.s.offsets[i + 1]
        k = int(self.s.tokens_per_chord[i])
        flat = self.s.tokens[a:b].tolist()
        return [flat[j : j + k] for j in range(0, len(flat), k)]

    def example(
        self, i: int, infill: bool, dropout: float = CONTROL_DROPOUT
    ) -> tuple[list[int], int]:
        """(tokens, index of the first scored target position)."""
        prefix = self.controls(i, dropout)
        chords = self.chords(i)
        if not infill or len(chords) < 2:
            return [*prefix, *[t for c in chords for t in c], self.eos], len(prefix) - 1
        spans = self.choose_spans(len(chords))
        body: list[int] = []
        tail: list[int] = [self.sep]
        j = 0
        for k, (start, end) in enumerate(spans):
            body += [t for c in chords[j:start] for t in c] + [self.masks[k]]
            tail += [self.masks[k]] + [t for c in chords[start:end] for t in c]
            j = end
        body += [t for c in chords[j:] for t in c]
        tokens = [*prefix, *body, *tail, self.eos]
        return tokens, len(prefix) + len(body)  # first target: the token after the 2nd SEP

    def choose_spans(self, n: int) -> list[tuple[int, int]]:
        """1-3 non-adjacent spans covering 20-60% of the chords (at least one chord)."""
        k = int(self.rng.integers(1, min(3, (n + 1) // 2) + 1))
        cover = max(k, round(n * self.rng.uniform(0.2, 0.6)))
        cover = min(cover, n - (k - 1))
        lengths = np.ones(k, dtype=int)
        for _ in range(cover - k):
            lengths[self.rng.integers(k)] += 1
        gaps_total = n - cover
        # k+1 gaps; inner gaps must be >= 1 so spans never touch.
        inner = k - 1
        free = gaps_total - inner
        if free < 0:
            return [(0, n)]
        cuts = np.sort(self.rng.integers(0, free + 1, size=k))
        gaps = np.diff(np.concatenate([[0], cuts, [free]]))
        gaps[1:k] += 1
        spans = []
        pos = int(gaps[0])
        for idx in range(k):
            spans.append((pos, pos + int(lengths[idx])))
            pos += int(lengths[idx]) + int(gaps[idx + 1])
        return spans

    def batch(self, indices: I64, infill_share: float = INFILL_SHARE) -> Batch:
        rows, starts, flags = [], [], []
        for i in indices:
            infill = bool(self.rng.random() < infill_share)
            toks, start = self.example(int(i), infill)
            rows.append(toks)
            starts.append(start)
            flags.append(infill)
        width = max(len(r) for r in rows) - 1
        x = np.full((len(rows), width), self.pad, dtype=np.int64)
        y = np.full((len(rows), width), -100, dtype=np.int64)
        for r, (toks, start) in enumerate(zip(rows, starts, strict=True)):
            n = len(toks) - 1
            x[r, :n] = toks[:-1]
            y[r, start:n] = toks[start + 1 :]
        return Batch(x, y, np.array(flags))


# --------------------------------------------------------------------------------------
# Grammar: which token types may follow, for constrained decoding


class Grammar:
    """Token-type masks for chord regions: DEG -> QUAL -> EXT -> BASS -> [DUR] -> DEG|EOS."""

    def __init__(self, vocab: Vocab) -> None:
        toks = vocab.tokens
        size = len(toks)

        def mask(pred: object) -> npt.NDArray[np.bool_]:
            return np.array([bool(pred(t)) for t in toks])  # type: ignore[operator]

        self.deg = mask(lambda t: t.startswith("DEG_"))
        self.qual = mask(lambda t: t.startswith("QUAL_"))
        # EXT_rare cannot be decoded into real extensions: never generate it.
        self.ext = mask(lambda t: t.startswith("EXT_") and t != "EXT_rare")
        self.bass = mask(lambda t: t.startswith("BASS_"))
        self.dur = mask(lambda t: t.startswith("DUR_"))
        self.eos = np.zeros(size, dtype=bool)
        self.eos[vocab.id(EOS)] = True
        self.masks = mask(lambda t: t.startswith("MASK_"))
        self.vocab = vocab
        self.qual_power = vocab.id("QUAL_power")

    def allowed(self, prev_type: str, with_dur: bool, can_end: bool) -> npt.NDArray[np.bool_]:
        """prev_type: one of start|DEG|QUAL|EXT|BASS|DUR (the type of the last chord token)."""
        if prev_type == "DEG":
            m = self.qual.copy()
            m[self.qual_power] = False  # power chords are kept as data, not generated
            return m
        if prev_type == "QUAL":
            return self.ext
        if prev_type == "EXT":
            return self.bass
        if prev_type == "BASS" and with_dur:
            return self.dur
        m = self.deg.copy()
        if can_end:
            m |= self.eos
        return m


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("cmd", choices=["prepare"])
    ap.add_argument("--data", type=Path, default=DATA)
    ap.add_argument("--out", type=Path, default=OUT)
    args = ap.parse_args(argv)
    args.out.mkdir(parents=True, exist_ok=True)
    vocab = build_vocab(args.data)
    (args.out / "vocab.json").write_text(json.dumps(vocab.to_json(), indent=1))
    print(
        f"vocab: {len(vocab)} tokens ({len(vocab.extension_combos)} extension combos), "
        f"hash {vocab.hash[:12]}"
    )
    for split in ("train", "valid", "test"):
        s = encode_split(vocab, split, args.data)
        s.save(args.out / f"{split}.npz")
        print(f"{split}: {len(s):,} windows, {len(s.tokens):,} chord tokens")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
