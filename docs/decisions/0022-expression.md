# 0022. Expression: velocity, mod wheel, pitch bend, sustain

Date: 2026-12-13 · Status: accepted

## Context

The spec ("Expression") lists four inputs:
- **Velocity** shapes the voicing's spread and brightness (`vel_target`; off = velocity only).
- **Mod wheel** upgrades the sounding chord step by step (triad → 7th → 9th → 13th →
  altered), using a fixed table per quality (`mod_depth`).
- **Pitch bend** down gives the tritone sub of a dominant; bend up gives the secondary dominant
  of the next chord. Either applies at the next chord change, not mid-note (`bend`).
- **Sustain** (CC64) latches while held.

Each needs an answer to "when does it take effect?" that never leaves a note hanging.

Before this ADR, a new program (a re-voice) took over at the next bar line, re-striking
whatever sounded.

## Decision

- **Velocity: five voicing levels, chosen at the key press.**
  - With `vel_target` on, the worker voices every published program five ways. Level 2 is the
    parameters as set; levels 0–1 are softer and 3–4 are harder.
  - Velocity bands: 1–40, 41–70, 71–100, 101–118, 119–127. The usual playing range is level 2.
  - The player switches level only on a key press (slot or progression key), because a press
    already releases and re-strikes everything. No note's note-off can then come from a
    different voicing. Releasing a slot key returns the sequence to level 2.
  - Targets are relative to the neutral voicings of each progression:
    - *spread*: the mean span −10/−5/+6/+12 semitones;
    - *brightness*: the mean pitch −7/−4/+4/+7 semitones, with the range shifted to match.
  - Two choices were measured over 1,800 random progressions (3 complexities × 3 voice
    counts):
    - **Relative, not absolute, targets.** With absolute targets, a progression already voiced
      close got *wider* when played softly.
    - **Firmer pulls.** The voicing engine's span and register costs (0.05 and 0.1 a semitone)
      are too weak to beat voice leading, so velocity changed nothing.

    With these, spread moves −6.8/+6.5 semitones on average and brightness −6.5/+6.9, and
    levels are monotonic in all but one case (by 0.2 semitones).
  - Two voicing parameters make this possible, with defaults that leave every existing voicing
    unchanged:
    - `span_weight` and `register_weight` set the pull.
    - `extra_styles` offers shapes besides the chosen style: open and spread when hard, close
      when soft. The chosen style keeps its bonus. A close or drop-2 style cannot open to 30
      semitones by itself.
- **Re-voices take over at the next chord change.**
  - The TripleBuffer now carries publish flags in the same atomic as its fresh bit, so the
    player knows how a waiting program wants to take over before it takes it.
  - The device publishes re-voices (knob changes, expression) with `kTakeAtChange`: they start
    at the next chord change of the sequence instead of re-striking mid-chord at a bar line.
  - New progressions still start at the next bar line. A held slot (one chord) also switches at
    the bar.
- **Mod wheel is state-based.**
  - The tension level is round(CC1 / 127 × 4 × depth). When it changes, the worker re-voices
    the chords upgraded to that level.
  - The state, the strip and saved sets keep the chords as written; the status line shows the
    tension.
  - The table:

    | Family | Level 1 | Level 2 | Level 3 | Level 4 (altered) |
    | --- | --- | --- | --- | --- |
    | major | maj7 | maj9 | maj13 | maj13♯11 |
    | dominant (and V) | 7 | 9 | 13 | 7♭9♭13 |
    | minor | m7 | m9 | m11 | m13 |
    | half-diminished | ø7 | ø9 | ø11 | ø11♭13 |
    | sus | 7sus4 | 9sus4 | 13sus4 | 7sus4♭9♭13 |

    The 6th, diminished-7th and minor-major chords have their own rows.
  - What is written is never taken away. A written ♭9 is not joined by a natural 9. Only the
    altered level replaces written extensions. Sus2, augmented and power chords stay as
    written.
- **Pitch bend is a one-shot gesture.**
  - Crossing half-way down or up is a gesture. The wheel must come back within a quarter of
    the centre to re-arm, so one gesture gives one substitution.
  - The worker substitutes the chord *after* the playing one:
    - down: its tritone sub, if it is a dominant (a 7th, or the major triad on V);
    - up: V7 of the chord following it.

    The substituted program takes over at that chord's change.
  - Once the player has adopted it, the worker publishes the progression as written, which
    takes over at the following change.
  - Holding the bend does not chain substitutions. If it did, holding through C Am F G would
    give E7 C7 D7 G7, a chain of unresolved dominants. A new progression cancels a pending
    substitution.
- **Sustain latches while down.**
  - Latch is the parameter OR the pedal.
  - When latch turns off (pedal up, or the parameter switched off) while no key is held, a
    latched progression stops.
- **The Max device.**
  - `midiparse` controllers go to the external as `cc` and pitch bend as `bend` (its default
    7-bit 0..127, centre 64).
  - The three parameters get an "Expression" column.

## Consequences

- Each publish now voices and arranges five times when velocity is on. A Program grows to
  about 280 KB (×3 buffers). Time is unchanged within noise: an 8-chord generate and publish
  averages 206 ms in Release (it was 200 ms), dominated by the model.
- Knob re-voices now wait for the chord change. With one bar per chord this is the same bar
  line as before; with longer chords, a knob change is heard up to the chord's length later,
  but without a mid-chord re-strike.
- A bend gesture that arrives too close to the change (after the worker's few milliseconds)
  applies one chord later than intended.
- Fixed on the way (pre-existing): a progression key released and pressed again in one block
  stamped its releases at the old sequence position. They then came after the new strike,
  which a sample-accurate host (the JUCE plugin) would hear as cut-off notes. Max ignores
  in-block timing.
- Tests:
  - [expression]: the ladder per quality, never-remove, depth and level mapping, the
    substitutions.
  - [m8]: velocity levels in progression and slot modes; spread and brightness on the device;
    the mod wheel's takeover at the change and its return; one-shot bend with re-arm;
    sustain; latch off; the chord-change takeover.
  - 22 mutants tried; all are caught but one: "a new progression cancels a pending
    substitution". It is harmless, because the revert also follows the new progression
    within one chord. Its only visible effect races the worker thread, so no deterministic
    test can reach it.
