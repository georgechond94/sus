# 0008. Quality over size: the Markov fallback keeps its conditioning

Date: 2026-12-12 · Status: accepted

## Context

The spec caps the exported Markov table at 5 MB. An order-1, mode-only table fits in 2 MB,
but it ignores style and complexity, so a fallback "jazz, complexity 5" request returns
generic pop harmony. The cap was lifted: no size limits that cost quality.

## Decision

The fallback table (`ml/baseline/export_markov.py`, `engine-cpp/device/fallback`) has three
layers, used in this order:

1. per (style, complexity bucket, mode) cell: first chords and order-1 rows for the cell's
   300 most frequent contexts;
2. order-2 rows for chord pairs seen at least 50 times;
3. per-mode order-1 rows for every reachable chord.

Probabilities are the full Kneser–Ney estimates of the baseline, renormalised over the kept
successors. The table is parsed once, on the device's background thread.

General rule: when a design size or count limit would cost quality, choose
quality and record the change.

## Consequences

- The device package is larger. Load time is measured in M9.
- Fallback output follows the style and complexity controls like the full baseline does.
