# 0023. Any-key mode

Date: 2026-12-13 · Status: accepted

## Context

The spec's any-key mode: "any note in the chord zone" plays "a chord built on that root, picked
by the model to fit the key, style, complexity and the last chords played". Its live prediction
section asks for one forward pass over the last 8 played chords plus the controls, within 10 ms,
with the Markov table answering if it misses.

The audio thread cannot run the model, and a press must sound at once.

## Decision

- **A table, prepared before the press.** On the worker, every published program in any-key
  mode carries the chord for each of the 12 roots, voiced and arranged with the pattern (and at
  each velocity level).
  - A press plays its root's entry at once, with nothing computed on the audio thread.
  - The player reports each chord it strikes, with its exact voicing, through a wait-free queue.
  - The worker then builds the next table from the new history and voices it on from that
    voicing. The player takes a new table at once, and before handling a press in the same block.
- **The model's choice per root.**
  - The prompt is the controls (style, complexity, mode, untimed), then the last 8 chords played.
  - The root's degree token is forced for all 12 rows of one batch; the model picks the quality,
    then the extensions.
  - With surprise at 0 the choice is greedy, so the table depends only on what was played.
  - Surprise samples at a temperature of 0.4–1.2, seeded by the progression's seed, the press
    count and the history the model sees.
  - Style strength applies as in generation (guidance against the style-free prompt).
  - Chords are in root position. A held bass key still sets the bass, and the Bass inversions
    setting still applies.
- **Timing.** One prefill and two batched steps take about 22 ms on the trained model (Release,
  M-series), against the spec's 10 ms. Because the table is ready before the press, this only
  limits how soon the next table follows a press. Only a second press within ~25 ms of the first
  (a roll or a grace note) plays from the table before it. The Markov table answers only when
  the model is missing or fails.
- **Without the model**, the Markov table gives the likeliest chord on each root:
  - first from the most specific row after the history (style and complexity cell, order 2,
    order 1);
  - then the row of starting chords;
  - then the scale's triad (a major triad on a root off the scale).
- **A held chord is the player's own copy.** At the press the player copies the entry (a
  fixed-size arrangement, no allocation), so a table built after the press never changes a chord
  while it is held. Knob changes apply from the next press.
- **What plays without a key:** nothing, as in slot mode. The octave of the key does not matter,
  only its pitch class above the Key parameter. The voicing follows the Register setting, as
  slot keys do.
- **Expression:**
  - The mod wheel's tension applies to the table. The table and the history keep chords as
    written, so the model sees the chords as written.
  - Velocity levels work as in slot mode.
  - Pitch bend does nothing in any-key mode: it substitutes "the next chord" of a progression.
- **Rebuilds.** Entering any-key mode builds the table. In any-key mode, changing the style,
  mode, surprise or style strength rebuilds it, as voicing changes already do.
- **The Max device.** The status line names the chord struck ("any-key ▸ Dm7"), because the
  strip shows the progression, not what plays.

## Consequences

- On the trained model the picks fit the key:
  - **C major:** diatonic chords on the scale degrees, borrowed D♭, E♭, A♭ and B♭ on the
    black keys.
  - **Jazz after Dm7:** G7, D7, Bm7♭5.
  - **Minor:** Cm, Fm, a major V, A♭, B♭.
- Each press costs a publish: the sequence's voicings plus the table, about 30 ms on the worker.
- The history is the last 8 chords struck, whenever they were struck. A pause does not reset it.
- Tests:
  - `[composer][anykey]`: roots, root position, greedy determinism, seeded sampling, style
    strength, the 8-chord window.
  - `[fallback]`: by_root's rows and scale triads.
  - `[core][m8][anykey]`:
    - each key plays its table chord with the model and without;
    - roots count from the Key parameter;
    - the next table follows the history;
    - a held chord stays as struck while the table changes, and release is silent;
    - voice leading from the last chord;
    - the mod wheel and velocity;
    - entering the mode builds the table and its controls rebuild it.
  - 17 mutants tried; all are caught but one: "the same seed at every press". With surprise
    above 0, the press count varies the sampling when the same 8-chord window comes back (a
    repeated vamp). A test cannot force that window while the chords struck are themselves
    sampled. The history already varies the seed in every other case.
- Fixed on the way: a press in the block right after a new table arrived played the table
  before it (keys were handled before the program was taken).
