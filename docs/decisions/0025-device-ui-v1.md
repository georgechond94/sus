# 0025. Device UI v1

Date: 2026-12-14 · Status: accepted

## Context

The spec's M8 UI work, for the Max for Live device. That device is the first platform (ADR 0004);
the JUCE plugin comes later and gets its own UI. The old panel had 10 parameter columns side by
side, 16 small toggle cells and two buttons. It had no history, no way to rate a progression,
and no way to get a progression out of the device.

A mock-up was approved before building. For getting progressions out, "write to clip +
.mid file" was chosen over drag-to-DAW.

## Decision

- **Layout (920 × 169 px).** The panel has three areas:
  - **Actions (left):**
    - Generate (amber), Re-roll, Undo / Redo;
    - Like / Nah / Keep, → Clip / .mid;
    - a Names / Roman toggle and the count of ratings logged.
  - **Middle:** the card strip, a keyboard and the status line.
  - **Parameters (right):** a tab bar (Generate, Voicing, Rhythm, Dynamics, Play, Model) over a
    2 × 7 grid.
- **Parameters.** Every parameter sits in exactly one tab; the generator checks this.
  - Tabs switch by scripting (`thispatcher` `script show/hide`).
  - The tab, and the Roman toggle, are saved with the set but not automatable
    (`parameter_invisible 2`).
  - Parameter IDs are unchanged.
  - Generate and Re-roll keep their Live parameter names, so existing MIDI mappings still work.
- **Cards (`chordgen_strip.js`, jsui).** 16 cards in 2 rows of 8. Each card shows the chord name
  and Roman numeral, either first.
  - The lock is a padlock corner: an amber outline means locked. Blue means sounding.
  - Pressing a card auditions it (a block chord, held while pressed), over whatever is playing.
    Auditioning bypasses the note tracker.
  - The alternatives show as dots; a click on a dot selects that alternative directly.
  - What the cards show depends on the play mode:
    - progression modes: the progression;
    - any-key: the chord on each root;
    - follow: the chords heard, with the current one lit, on the first row, and the suggestions
      on the second row.
- **Keyboard (`chordgen_keys.js`).** C1 to B5. It shows every note the device sends, over the
  key-zone colours (switches, bass, chords).
- **Undo / redo.** Every generation, re-roll and choice of alternative can be undone. The worker
  keeps the last 50 states. A new generation clears redo, and loading a set clears both.
- **Ratings.** Like (+1), Nah (−1) and Keep (2) append one JSON line to
  `~/Library/Application Support/chordgen/ratings.jsonl`. Each line holds:
  - the chords (in the golden-fixture format), their symbols and locks;
  - the seed, the alternative, fallback or model, and every parameter by ID.

  The logged features are recomputed offline. Nothing is learnt in the device.
- **Export.**
  - **→ Clip:** the engine renders the last published arrangement over one loop: the same
    notes the device plays, including the rhythm and bass. `chordgen_clip.js` writes them
    through the Live API, following the view in front:
    - **Arrangement:** on the selected MIDI track, at the playhead's bar (`create_midi_clip`,
      Live 12.1+).
    - **Session:** into the selected slot, or the first empty slot below it on that track.

    The writer never overwrites a clip, refuses audio tracks, and shows the new clip in the clip
    view. It warns when the clip lands on chordgen's own track, where its notes would play
    chordgen's keys.
  - **.mid:** a format-0 SMF at 480 ppq, at the song tempo, saved to `~/Music/chordgen/`. At a
    shared tick, note-offs come before note-ons, and every note lasts at least one tick. The
    file ends at the loop length.
- **Not doable in a Max for Live device** (left for the JUCE plugin):
  - a resizable, scalable panel;
  - drag-to-reorder cards;
  - drag-a-MIDI-file-to-the-DAW.
- **Later (decision 9):** reharmonising a single card.

## Consequences

- **First release bug (found from Live's log):** the clip writer's box had maxclass `js`. Max
  cannot build that, so it dropped the box and its patch cords, and → Clip did nothing. A
  `js` object is a `newobj` box with the text `js <file>`. New tests check that every box uses
  a class Max builds and that every patch cord fits its boxes.
- The same log showed two harmless errors, also fixed:
  - messages meant for no panel object reached the card strip;
  - a new device's empty saved state arrived as a bare `restore`.

- **A bug the tests found:** at Gate 100% the last chord rings over the loop end, so the
  performer emits its note-offs at the loop start, in the same moment as the first chord's
  note-ons. The two times differ by one unit of float rounding, so a shared pitch was struck and
  then cut at once. The export now compares times on a grid of a millionth of a beat, with
  endings first at each moment.
- **Untested here:** the panel itself (jsui drawing, tab switching, the Live API calls) can only
  be checked by eye in Live.
  - The scripts' logic runs under Node with Max's globals mocked: 7 tests.
  - The patcher's wiring, tabs and geometry (in bounds, no overlaps per tab) are unit-tested.
- **Mutation results:**
  - Engine: 24 valid mutants. 20 were caught; the 4 survivors are equivalent or guard
    impossible input:
    - Selecting the alternative already shown is a no-op in `switch_option` anyway.
    - A 1e-15-beat time grid merges the same one-ulp jitter that the 1e-6 grid does. (Exact
      float comparison is caught.)
    - In the .mid file, the "offs first" order key: notes are added in start order and sorted
      stably, so a note's off always precedes a later note's on at the same tick anyway. It is
      kept as the explicit rule.
    - The one-tick minimum note: the shortest real note (Gate 5% of a 16th) is 6 ticks.
  - Scripts: 10 of 10 caught.
  - One line was deleted rather than tested: undo's "drop a running generation". Undo runs on
    the generating worker thread, so no generation can be in flight when it runs.
