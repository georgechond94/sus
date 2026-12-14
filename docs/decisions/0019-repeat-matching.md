# 0019. Repeated cycles at the data's rate

Date: 2026-12-13 · Status: accepted

## Context

With the trained base model, 21 of 30 16-chord progressions on the device were one short
cycle played over again (C F Dm7 G four times). In real music it is 22% of 16-chord
windows (test split).

The model is not the cause. Of the sampled candidates, only 12% are such repeats. The
reranker picks them because:

- A copy is easy to predict, so repeats score high on log-likelihood (scaled: 0.87 against
  0.59).
- The `variety` feature takes off 0.5 for any repeated bigram, which floors it at 0 for
  almost every 16-chord candidate. It cannot tell the two apart.

The spec already handles a similar case for surprise: twists are planned from a calibrated
budget, then candidates are filtered to match.

## Decision

- `cycle_period(chords)` (Python `ml/data/labels.py`, C++ `generator/features`, pinned by
  `tests/golden/features.json`) returns the shortest cycle a progression repeats exactly.
  Only the harmony is compared, not the lengths, and the cycle must fit at least twice.
- `ml.eval.m4 calibrate` writes `repeat_rate[length]` to `config/rerank.json`: the share of
  training windows of that length that are a repeated cycle.
- Rates by length: 4 chords 2.3%, 8 chords 4.0%, 12 chords 19%, 16 chords 22%.
- `compose` makes one seeded draw against that rate. The pool then keeps only repeats or
  only non-repeats, falling back to the whole pool if no candidate fits. Re-rolls with
  locked chords are left alone. A config without `repeat_rate` turns the step off.

## Consequences

- Device after the change (40 progressions per length):

  | Length | Repeats |
  | --- | --- |
  | 8 chords | 1 of 40 |
  | 12 chords | 6 of 40 |
  | 16 chords | 11 of 40 |

  All three are within sampling noise of the data's rates.
- The reranker weights are unchanged. When users rate progressions (M9), a refit may make
  this step unnecessary; deleting `repeat_rate` from the config turns it off.
- `variety` still floors at 0 for long progressions. That is the spec's definition, kept
  as-is.
