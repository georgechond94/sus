"""Export the Markov baseline as a table for the device's fallback generator.

    uv run python -m ml.baseline.export_markov artifacts/export/base/markov.json

Three layers, used in this order when sampling the next chord (the design's 5 MB cap was
lifted so the fallback can honour the controls; ADR 0008):

1. cells: per (style, complexity bucket, mode), the 150 most likely first chords and, for the
   300 most frequent contexts, the 12 most likely successors (order 1);
2. order2: for chord pairs seen at least 50 times, the 16 most likely successors (major and
   minor families);
3. tables: per mode, 600 first chords and, for every chord reachable from them, the 16 most
   likely successors (order 1).

All probabilities are full Kneser-Ney estimates, renormalised over the kept successors.
"""

from __future__ import annotations

import json
import pickle
import sys
from pathlib import Path

import numpy as np

from ml.baseline.markov import BOS, EOS, MODEL_PATH, UNK, MarkovModel

TOP_START, TOP_NEXT = 600, 16
CELL_START, CELL_CONTEXTS, CELL_NEXT = 150, 300, 12
ORDER2_MIN, ORDER2_NEXT = 50, 16


def _row(p: np.ndarray, k: int) -> list[list[float]]:
    p = p.copy()
    p[[BOS, UNK]] = 0
    idx = np.argsort(p)[::-1][:k]
    total = float(p[idx].sum()) or 1.0
    return [[int(j), round(float(p[j]) / total, 4)] for j in idx if p[j] > 0]


def _start(p: np.ndarray, k: int) -> list[list[float]]:
    p = p.copy()
    p[[BOS, EOS, UNK]] = 0
    idx = np.argsort(p)[::-1][:k]
    return [[int(j), round(float(p[j]), 5)] for j in idx if p[j] > 0]


def export(path: Path) -> None:
    with open(MODEL_PATH, "rb") as f:
        model: MarkovModel = pickle.load(f)
    usable = {i for i in range(len(model.states)) if i not in (BOS, EOS, UNK)}
    out: dict[str, object] = {
        "format": "chordgen-markov",
        "version": 2,
        "states": model.states,
        "eos": EOS,
    }
    tables = {}
    for mode in ("major", "minor", "dorian", "mixolydian"):
        start = model.dist([], None, None, mode)
        rows: dict[str, list[list[float]]] = {}
        frontier = [int(j) for j, _ in _start(start, TOP_START)]
        seen = set(frontier)
        while frontier:  # only chords reachable from a start chord need a row
            i = frontier.pop()
            if i not in usable:
                continue
            rows[str(i)] = _row(model.dist([i], None, None, mode), TOP_NEXT)
            for j, _ in rows[str(i)]:
                if int(j) not in seen and j != EOS:
                    seen.add(int(j))
                    frontier.append(int(j))
        tables[mode] = {"start": _start(start, TOP_START), "next": rows}
    out["tables"] = tables
    # Order-2 rows for frequent pairs, from the global table's highest-order counts.
    order2: dict[str, dict[str, list[list[float]]]] = {"major": {}, "minor": {}}
    for ctx, nxt in model.global_table.counts[2].items():
        if sum(nxt.values()) < ORDER2_MIN or any(c in (BOS, UNK) for c in ctx):
            continue
        for mode, rows2 in order2.items():
            rows2[f"{ctx[0]},{ctx[1]}"] = _row(model.dist(list(ctx), None, None, mode), ORDER2_NEXT)
    out["order2"] = order2
    # Style / complexity cells: order 1 within the cell, smoothed into mode and global.
    cells: dict[str, object] = {}
    for (style, cplx, mode), table in model.cells.items():
        counts = [
            (sum(v.values()), c[0]) for c, v in table.counts[1].items() if c and c[0] in usable
        ]
        top = sorted(counts, reverse=True)[:CELL_CONTEXTS]
        cells[f"{style}|{cplx}|{mode}"] = {
            "start": _start(model.dist([], style, cplx, mode), CELL_START),
            "next": {str(c): _row(model.dist([c], style, cplx, mode), CELL_NEXT) for _, c in top},
        }
    out["cells"] = cells
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(out, separators=(",", ":")))
    n2 = sum(len(v) for v in order2.values())
    size = path.stat().st_size / 1e6
    print(f"wrote {path} ({size:.2f} MB; {len(cells)} cells, {n2} order-2 rows)")


if __name__ == "__main__":
    export(Path(sys.argv[1]) if len(sys.argv) > 1 else Path("artifacts/export/base/markov.json"))
