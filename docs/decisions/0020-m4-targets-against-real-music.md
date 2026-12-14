# 0020. Memorisation and style targets are read against real held-out music

Date: 2026-12-13 · Status: accepted

## Context

The spec's M4 gate asks for two numbers that turned out not to be reachable, even by the
music the model learns from.

**Memorisation under 2%** ("a run of 6+ chords identical to a training section"). The
training split holds 382k songs and 2.07M distinct 6-chord runs. Of real 8-chord test
windows, from songs the model never saw:

- 75% share a 6-chord run with the training set.
- 19% share a run that only one training song contains.

Most of the first number is shared vocabulary (C G Am F C G). The second comes from covers,
duplicate transcriptions and coincidence.

The generated output, by comparison:

- Base model: 27% share a training run, and 4% share a one-song run.
- Changing the penalty to cover only one-song runs makes things worse. On the same seeds,
  shared runs rise to 94%, distinct bigrams halve (0.35 to 0.18), and pop accuracy falls
  from 40% to 22%.
- The literal penalty therefore works as useful anti-cliché pressure, and it stays.

**Style accuracy over 70% for jazz, pop and gospel.** The style classifier (3-way logistic
regression on chord features) recognises real held-out windows at 72.5% (jazz), 49.5%
(pop) and 65.7% (gospel). Real pop scores 49.5%, so the classifier, not the model, caps
the pop number.

## Decision

- The reranker is unchanged: the −1.0 memorisation penalty still applies to any 6-chord
  run found in training, as the spec defines it.
- The M4 report (`ml.eval.m4 metrics`) puts real-music baselines next to each number:
  - `heldout.memorisation_rate` and `heldout.memorisation_rare_rate`, from 4,000 real
    8-chord test windows;
  - `heldout.style_accuracy`, the classifier's accuracy on real test windows
    (`artifacts/eval/style_classifier.json`).
- `memorisation_rare_rate` counts outputs that copy a run found in only one training song.
  The index now stores songs per run (`artifacts/index/run_songs.npz`).
- **Pass condition:** generated output is at or below the held-out rate on both
  memorisation measures, and at or above the held-out accuracy for each style. The spec's
  2% and 70% stay in the report for reference.

## Consequences

- The gate now measures what it was meant to: copying distinctive material, and sounding
  like the style. It no longer measures how common a progression is, or how good a small
  classifier is.
- Reaching a literal 2% would mean avoiding almost every common 6-chord run. Then simple,
  idiomatic progressions at low complexity would be impossible.
- A better style classifier (M9) would raise both the baseline and the bar.
