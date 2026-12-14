# 0010. Harmonic rhythm: the model chooses chord lengths, in whole bars

Date: 2026-12-12 · Status: accepted

## Context

Equal lengths with every change on beat 1 sound mechanical. The model was trained
with chord-length tokens (`DUR_*`) and a harmonic-rhythm control (`HRHY_fast|medium|slow`,
derived from the average chord length), but the composer never asked for lengths, and the
harness gave every chord one bar.

What the timed data says (about 600k windows; Chordonomicon, 85 % of all windows, has no
timing):

- With chord count and bar count fixed, equal lengths dominate: 4 chords in 4 bars are one
  bar each 84 % of the time (pop 81 %; jazz, 8 chords in 4 bars, 85 %). Real songs mostly
  are "C | G | Am | F".
- Variety comes from a chord count that does not match the bars (5 in 4, 6 in 4, 7 in 8)
  and from phrase-end shapes (16 8 8 32, 16 16 24 8).
- Pushes: transcriptions of recordings (Hooktheory) put 16.5 % of changes off the beat.
  Lead sheets almost never do (iReal 2.8 %, Real Book 0 %); players add pushes.

## Decision

- **The composer generates lengths** (`Request.timing`, on by default). The HRHY token is set
  from the planned average length with the training labels' exact thresholds (a hypothesis
  test checks they agree).
- **Whole bars.** The sampler masks every `DUR` choice so that some allowed total stays
  reachable (dynamic programming over reachable sums). Loops therefore always close on a
  bar line. Locked chords' lengths count toward the total when re-rolling.
- **Length floor.** The reachability check alone let the model spend the bars early and
  crush the last chords into 16ths (8 chords, fast). Chords are now at least a beat long
  whenever the bars allow it, else an 8th.
- **Bars on auto.** Phrase-friendly counts (1, 2, 4, 8, 16 for loops) whose average length
  matches the pace (slow, medium, fast). Never faster than a chord per beat, and never
  longer than the longest chord token can fill.
- **Harmony log-probabilities exclude length tokens**, so the surprise calibration and the
  reranker's log-likelihood feature mean the same as before.
- **Markov and the device fallback** sample lengths from a table of the most common notated
  patterns per (chord count, bars) in the data, per style where there are at least 200
  windows. Pushed lengths (14+18, 6+10) and non-token lengths are excluded: pushes belong to
  the performance layer, and the table must match what the model can produce.
- **Harness:** Harmonic rhythm (natural / even), Bars, Pace, and per-chord length (±1 beat).
  The loop length follows the chords' lengths.

## Consequences

- Most 4-chord, 4-bar progressions stay even, as in real music. The human feel has to come
  as much from pushes, groove and phrase-end variation (next steps) as from lengths.
- The C++ composer needs the same constraint, and the device export needs the rhythm table.
