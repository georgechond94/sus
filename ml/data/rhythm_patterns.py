"""Harmonic-rhythm patterns from the timed data, for systems that cannot choose chord lengths
themselves (the Markov baseline, the device's fallback generator).

    uv run python -m ml.data.rhythm_patterns          # writes artifacts/rhythm_patterns.json

For every (chord count, bars of 4/4) the most common length patterns of windows that fill
whole bars, overall and per style (when a style has enough windows). Only notated harmonic
rhythm is kept: lengths the model can also produce, with every chord change on a beat.
Transcriptions of recordings also encode pushes (a chord an 8th early shows up as 14+18 or
6+10); those belong to the performance layer (rhythm engine), not here. Sampling picks a
pattern in proportion to how often it occurs, so a 4-chord, 4-bar progression mostly gets
one bar each, but also the 2+1+½+½ and 1½+½+1+1 shapes real songs use.
"""

from __future__ import annotations

import itertools
import json
import sys
from collections import Counter, defaultdict
from collections.abc import Sequence
from dataclasses import dataclass
from pathlib import Path

import numpy as np
import pyarrow.parquet as pq

from ml.model.tokenizer import DURATIONS

WINDOWS = Path("data/processed/windows.parquet")
OUT = Path("artifacts/rhythm_patterns.json")
BAR = 16
TOP = 64  # patterns kept per key
DURATION_SET = frozenset(DURATIONS)
MIN_STYLE = 200  # windows a (style, n, bars) key needs to get its own entry


def build(windows: Path = WINDOWS, out: Path = OUT) -> None:
    table = pq.read_table(windows, columns=["timing", "style", "chords"])
    counts: dict[str, Counter[tuple[int, ...]]] = defaultdict(Counter)
    for timed, style, chords in zip(
        table.column("timing").to_pylist(),
        table.column("style").to_pylist(),
        table.column("chords").to_pylist(),
        strict=True,
    ):
        if not timed:
            continue
        durs = []
        for ch in chords.split(";"):
            parts = ch.split(",")
            if len(parts) < 5 or not parts[4]:
                break
            durs.append(int(parts[4]))
        else:
            total = sum(durs)
            if total % BAR or not 1 <= total // BAR <= 16 or len(durs) > 16:
                continue
            onsets = itertools.accumulate(durs[:-1])
            if any(d not in DURATION_SET for d in durs) or any(o % 4 for o in onsets):
                continue  # pushed (anticipated) changes or non-standard lengths
            key = f"{len(durs)}|{total // BAR}"
            counts[key][tuple(durs)] += 1
            if style and style != "unknown":
                counts[f"{style}|{key}"][tuple(durs)] += 1
    data: dict[str, list[list[object]]] = {}
    for key, c in counts.items():
        if key.count("|") == 2 and sum(c.values()) < MIN_STYLE:
            continue
        data[key] = [[list(p), n] for p, n in c.most_common(TOP)]
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps({"format": "chordgen-rhythm", "version": 1, "patterns": data}))
    print(f"wrote {out} ({out.stat().st_size / 1e6:.2f} MB, {len(data)} keys)")


@dataclass
class RhythmPatterns:
    patterns: dict[str, list[tuple[tuple[int, ...], int]]]

    @staticmethod
    def load(path: Path = OUT) -> RhythmPatterns | None:
        if not path.exists():
            return None
        raw = json.loads(path.read_text())["patterns"]
        return RhythmPatterns({k: [(tuple(p), int(n)) for p, n in v] for k, v in raw.items()})

    def sample(
        self,
        n: int,
        bar_choices: Sequence[int],
        seed: int,
        style: str | None = None,
    ) -> list[int] | None:
        """Lengths (sixteenths) for n chords filling one of `bar_choices` bars, weighted by
        frequency in the data; style-specific counts when available. None: no data."""
        pool: list[tuple[tuple[int, ...], int]] = []
        for bars in bar_choices:
            key = f"{n}|{bars}"
            pool += self.patterns.get(f"{style}|{key}") or self.patterns.get(key, [])
        if not pool:
            return None
        weights = np.array([w for _, w in pool], dtype=np.float64)
        rng = np.random.default_rng(seed ^ 0x5157)
        return list(pool[int(rng.choice(len(pool), p=weights / weights.sum()))][0])


if __name__ == "__main__":
    build(Path(sys.argv[1]) if len(sys.argv) > 1 else WINDOWS)
