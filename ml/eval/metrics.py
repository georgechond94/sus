"""Automatic metrics (docs/DESIGN.md "Evaluation"). `make eval` runs `python -m ml.eval.metrics`.

Perplexity is per chord, so the transformer and the Markov baseline are comparable: the
transformer's chord log-probability is the sum over its DEG, QUAL, EXT and BASS tokens (DUR
tokens are conditioned on but not scored), plus the final EOS, exactly like the Markov model's
chords + </s>.
"""

from __future__ import annotations

import argparse
import json
import math
import time
from pathlib import Path

import numpy as np
import torch

from ml.core.chord import Chord
from ml.core.controls import Controls, HarmonicRhythm, Style
from ml.core.key import Mode
from ml.model.data import OUT, Split
from ml.model.sample import Generator, SampleParams

REPORT = Path("artifacts/eval")


@torch.no_grad()
def transformer_perplexity(
    gen: Generator, split: Split, limit: int | None = None, batch: int = 512
) -> float:
    """Per-chord perplexity on a split (all windows by default) with true controls."""
    v = gen.vocab
    rng = np.random.default_rng(0)
    n = len(split)
    idx = np.arange(n) if limit is None else rng.choice(n, size=limit, replace=False)
    dur_ids = torch.tensor([i for i, t in enumerate(v.tokens) if t.startswith("DUR_")])
    total_lp, total_events = 0.0, 0
    for s in range(0, len(idx), batch):
        rows = []
        for i in idx[s : s + batch]:
            prefix = [v.id("BOS"), *split.controls[i].tolist(), v.id("SEP")]
            a, b = split.offsets[i], split.offsets[i + 1]
            rows.append((prefix + split.tokens[a:b].tolist() + [v.id("EOS")], len(prefix)))
        width = max(len(r) for r, _ in rows)
        x = torch.full((len(rows), width), v.id("PAD"), dtype=torch.long)
        for r, (toks, _) in enumerate(rows):
            x[r, : len(toks)] = torch.tensor(toks)
        logits, _ = gen.model(x.to(gen.device))
        logp = torch.log_softmax(logits.float(), dim=-1).cpu()
        for r, (toks, plen) in enumerate(rows):
            t = torch.tensor(toks[plen:])
            lp = logp[r, plen - 1 : len(toks) - 1].gather(1, t[:, None]).squeeze(1)
            scored = ~torch.isin(t, dur_ids)
            total_lp += float(lp[scored].sum())
            total_events += int(split.n_chords[idx[s + r]]) + 1  # chords + EOS
    return math.exp(-total_lp / total_events)


def markov_perplexity(data: Path, limit: int = 10**9) -> float | None:
    model_path = Path("artifacts/markov/model.pkl")
    if not model_path.exists():
        return None
    import pickle

    from ml.baseline.markov import perplexity

    with open(model_path, "rb") as f:
        model = pickle.load(f)
    return perplexity(model, data, "test", limit)


def malformed_rate(gen: Generator, samples: int = 10_000, seed: int = 0) -> dict[str, float]:
    """Constrained decoding must make malformed chords impossible: decode every candidate's
    tokens through the strict tokenizer and the chord canonicaliser."""
    rng = np.random.default_rng(seed)
    styles = [None, *Style]
    bad = total = 0
    t0 = time.time()
    while total < samples:
        n = int(rng.integers(2, 13))
        c = Controls(
            style=styles[int(rng.integers(len(styles)))],
            complexity=int(rng.integers(1, 6)),
            mode=[Mode.MAJOR, Mode.MINOR, Mode.DORIAN, Mode.MIXOLYDIAN][int(rng.integers(4))],
            length=n,
            harmonic_rhythm=HarmonicRhythm.UNKNOWN,
            loop=bool(rng.integers(2)),
        )
        cands = gen.generate(c, n, seed=int(rng.integers(1 << 30)), params=SampleParams(num=64))
        for cand in cands:
            total += 1
            ok = len(cand.chords) == n and all(isinstance(ch, Chord) for ch in cand.chords)
            ok = ok and all(ch == Chord.from_json(ch.to_json()) for ch in cand.chords)
            bad += 0 if ok else 1
        bad += 64 - len(cands)  # dropped (truncated) candidates count as malformed
        total += 64 - len(cands)
    return {"samples": total, "malformed": bad, "rate": bad / total, "seconds": time.time() - t0}


def locks_respected(gen: Generator, trials: int = 200, seed: int = 0) -> dict[str, float]:
    rng = np.random.default_rng(seed)
    va = Split.load(OUT / "valid.npz")
    kept = total = 0
    for _ in range(trials):
        i = int(rng.integers(len(va)))
        a, b = va.offsets[i], va.offsets[i + 1]
        k = int(va.tokens_per_chord[i])
        strings = gen.vocab.strings(va.tokens[a:b].tolist())
        chords = [
            gen.tok.decode_chord(strings[j : j + k]).with_duration(None)
            for j in range(0, len(strings), k)
        ]
        if len(chords) < 2:
            continue
        locked = [bool(x) for x in rng.random(len(chords)) < 0.5]
        if all(locked):
            locked[0] = False
        c = Controls(length=len(chords))
        seed_i = int(rng.integers(1 << 30))
        for cand in gen.infill(c, chords, locked, seed=seed_i, params=SampleParams(num=8)):
            total += 1
            kept += all(cand.chords[j] == chords[j] for j in range(len(chords)) if locked[j])
    return {"trials": total, "respected": kept, "rate": kept / max(total, 1)}


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--checkpoint", type=Path, default=Path("artifacts/model/base/best.pt"))
    ap.add_argument("--data", type=Path, default=Path("data/processed/windows.parquet"))
    ap.add_argument("--samples", type=int, default=10_000)
    args = ap.parse_args(argv)
    dev = torch.device("mps" if torch.backends.mps.is_available() else "cpu")
    gen = Generator.load(args.checkpoint, dev)
    te = Split.load(OUT / "test.npz")
    out: dict[str, object] = {"checkpoint": str(args.checkpoint)}
    out["transformer_test_perplexity_per_chord"] = transformer_perplexity(gen, te)
    out["markov_test_perplexity_per_chord"] = markov_perplexity(args.data)
    out["malformed"] = malformed_rate(gen, args.samples)
    out["locks"] = locks_respected(gen)
    REPORT.mkdir(parents=True, exist_ok=True)
    (REPORT / "m3.json").write_text(json.dumps(out, indent=1))
    print(json.dumps(out, indent=1))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
