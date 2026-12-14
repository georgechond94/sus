# 0024. Follow mode

Date: 2026-12-13 · Status: accepted

## Context

The spec's follow mode: the user plays their own chords, which pass through. The UI shows the
model's suggested next chords, and a footswitch key plays the top suggestion. It shares any-key
mode's live prediction (the last 8 chords plus the controls).

This needs four things: to recognise chords from held notes, to rank next chords, to choose
which keys pass through, and to choose the footswitch.

## Decision

- **Pass-through.** In follow mode, every key from C2 up comes out as played, at once, on the
  chord channel and with its own velocity. The bass zone is the left hand here, not a bass
  override. With key zones off, every key passes through.
  - The device's own sequence is silent.
  - The key switches (C1–A1) still work.
  - Passed-through notes are kept apart from the device's note tracker, so a suggestion's
    note-offs never cut the player's notes.
  - Panic releases them.
  - A key-up always passes, even after leaving follow mode, so no note can stick.
- **Recognition.** The worker tracks the held notes and names the chord they spell, with root
  and bass as degrees above the Key parameter. It tries every root and quality:
  - Notes beyond a quality's own tones become the extensions it takes. On seventh chords:
    ♭9 9 ♯9 11 ♯11 ♭13 13. On triads: add9 and add11. Anything else is unexplained.
  - The cheapest reading wins. Costs: a missing guide tone 3, an unexplained note 4, a bass
    that is a chord tone 0.8, a foreign bass 1.5, a missing root 1, each extension 0.25, a
    missing fifth 0.3.
  - So C E G A is C6 (not Am7/C), and E G B C over C is Cmaj7 (not Em♭13/C). F/G is read as
    G9sus4, a rootless 3–7–9 as its chord, and inversions keep their root. Fewer than three
    pitch classes name nothing.
  - 25 voicings are checked against what a pianist would call them.
- **History.** A chord with the same root as the current one refines it, as adding a 7th to a
  triad does. A new root moves the current chord into the history (the last 8). Releasing keys
  does not end the chord: it stays current until the next one is heard.
- **Suggestions.** The 4 likeliest next chords, never the chord already sounding:
  - **With the model:** the any-key batch is greedy over all 12 roots. Each root is scored by
    log P(root) (among the 12 degree tokens) + log P(quality) + log P(extensions), with style
    strength applied, and the top 4 are kept.
  - **Without it:** the most specific Markov row after the history, then the starting chords.
  - On the trained model:
    - C → G F Am Em
    - C Am F → G C Dm Am
    - F G → C Am F G7
    - Dm7 → G7 Em7 Cmaj7 A7
    - Dm7 G7 → Cmaj7
    - Cmaj7 A7 → Dm7

    About 15–20 ms each, on the worker.
- **The footswitch.** B1 (key zones on) or CC67 (the soft pedal; with or without zones) plays the
  top suggestion like a slot key while down:
  - with the pattern, in time with the song;
  - at the key's velocity level (CC67: the neutral level);
  - voiced on from the notes being played.

  Once struck it is the chord heard, so the suggestions move on.
- **The Max device.** The status line shows "follow C → F · G · Am". The UI v1 strip will
  show the suggestions properly.

## Consequences

- A suggestion's note and a held note on the same pitch and channel share one MIDI note. The
  first note-off ends both.
- Legato changes (notes of two chords held together) are read as whatever the union spells,
  for the moment they overlap. The history keeps only root changes, so a passing overlap with
  the same root as either chord leaves no trace.
- Suggestions follow chords as heard, with no timing: the model is prompted untimed.
- Tests:
  - `[recognize]`: 25 voicings, tonic-relative degrees, too few notes.
  - `[fallback]`: next.
  - `[core][m8][follow]`:
    - pass-through, stopped and playing, with velocity, channel, release and panic;
    - recognition, refinement and new roots, with the exact suggestions;
    - the bass zone;
    - the footswitch by B1 and by CC67, leaving the player's notes alone and becoming the
      heard chord;
    - note-offs after leaving the mode;
    - model suggestions: four, none the current chord.
  - 16 mutants tried; all are caught but one: "a program published during a block is taken
    only at the next one". The check before the keys already takes any program waiting at the
    block start. The later check only covers one published mid-block, a race with the worker
    thread that no deterministic test can reach.
- The snapshot's `heard` lists the chords before the current one (any-key and follow), for the
  UI.
