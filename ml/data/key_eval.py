"""Fit and evaluate key detection against songs with annotated keys (spec: >= 85% agreement).

    uv run python -m ml.data.key_eval     # fit on half the songs, report on the other half,
                                          # then refit on all and write ml/data/key_model.json

Agreement is exact tonic + major/minor family; relative-key confusion counts as an error.
Songs that modulate (several annotated keys) are excluded: they have no single right answer.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import random
from collections.abc import Iterable, Iterator
from pathlib import Path

import numpy as np
import numpy.typing as npt

from ml.core.key import Mode
from ml.data.keys import MODEL_FILE, family, fit_key_model, key_features, probabilities
from ml.data.records import ParseStats, RawSong
from ml.data.sources import choco, hooktheory, ireal

RAW = Path("data/raw")
OUT = Path("data/key_eval.json")
# Minor songs are ~14% of the annotated data; up-weighting them 3x keeps agreement on kept songs
# above the spec's 85% while roughly doubling how many minor songs survive (ADR 0005).
MINOR_WEIGHT = 3.0


def annotated_songs(raw_dir: Path, per_source: int = 4000, seed: int = 0) -> Iterator[RawSong]:
    stats = ParseStats()
    rng = random.Random(seed)
    for it in (ireal.iter_songs(raw_dir, stats), hooktheory.iter_songs(raw_dir, stats),
               choco.iter_songs(raw_dir, stats)):  # fmt: skip
        by_source: dict[str, list[RawSong]] = {}
        for s in it:
            if s.key is None or s.key[1] is Mode.OTHER:
                continue
            if len({e.key for e in s.events if e.key}) > 1:
                continue
            by_source.setdefault(s.source, []).append(s)
        for songs in by_source.values():
            rng.shuffle(songs)
            yield from songs[:per_source]


def features(
    songs: Iterable[RawSong],
) -> tuple[npt.NDArray[np.float64], npt.NDArray[np.int64], list[str]]:
    feats, labels, sources = [], [], []
    for s in songs:
        pairs = [(e.chord, float(e.duration) if e.duration else 1.0) for e in s.events if e.chord]
        if len(pairs) < 3 or s.key is None:
            continue
        chords, durs = zip(*pairs, strict=True)
        feats.append(key_features(chords, durs))
        t, m = s.key
        labels.append(t + (12 if family(m) is Mode.MINOR else 0))
        sources.append(s.source)
    return np.array(feats), np.array(labels, dtype=np.int64), sources


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--raw", type=Path, default=RAW)
    ap.add_argument("--per-source", type=int, default=4000)
    args = ap.parse_args(argv)
    x, y, sources = features(annotated_songs(args.raw, args.per_source))
    half = np.array([int(hashlib.sha1(f"{i}".encode()).hexdigest(), 16) % 2 for i in range(len(y))])
    tr, te = half == 0, half == 1
    model = fit_key_model(x[tr], y[tr], minor_weight=MINOR_WEIGHT)
    prob = probabilities(model, x[te])
    pred = prob.argmax(axis=1)
    conf = prob.max(axis=1)
    correct = pred == y[te]
    kept = conf >= 0.6
    src_te = np.array(sources)[te]
    is_minor = y[te] >= 12
    result = {
        "minor_weight": MINOR_WEIGHT,
        "minor_recall": float(correct[is_minor].mean()),
        "minor_kept_at_0.6": float(kept[is_minor].mean()),
        "major_accuracy": float(correct[~is_minor].mean()),
        "n_train": int(tr.sum()),
        "n_test": int(te.sum()),
        "agreement": float(correct.mean()),
        "kept_at_0.6": float(kept.mean()),
        "agreement_when_kept": float(correct[kept].mean()) if kept.any() else 0.0,
        "per_source": {
            s: round(float(correct[src_te == s].mean()), 4) for s in sorted(set(src_te))
        },
    }
    final = fit_key_model(x, y, minor_weight=MINOR_WEIGHT)  # ship weights fitted on everything
    MODEL_FILE.write_text(json.dumps(final.to_json(), indent=1) + "\n")
    result["model"] = final.to_json()
    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_text(json.dumps(result, indent=2))
    print(json.dumps({k: v for k, v in result.items() if k != "model"}, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
