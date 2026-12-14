# 0013. Ties across the loop, chase, and overlapping notes

Date: 2026-12-12 · Status: accepted

## Context

With pushes repeating every pass (ADR 0011), three playback problems showed up on real output:

1. **Stutter at the loop boundary.** A pushed change inside the loop is tied over (its
   downbeat isn't struck again), but the push back to chord 1 at the end of the loop was
   struck again on the next pass's downbeat, because each pass is built on its own.
2. **Sustain lost the push.** With the Sustain pattern the loop-end push only shortened the
   last chord: chord 1 never came in early, leaving a gap.
3. **Common tones cut short.** A pushed chord re-strikes notes shared with the old chord.
   The old chord's note-off came later and ended the new note (seen as C missing from the
   chord held at the loop start).

## Decision

- Each pass works out whether the previous pass pushed its last change (push decisions are
  per chord since ADR 0011, so this is exact) and then **ties over its first downbeat**.
  Sustain gets a real anticipation hit that rings into the next pass. A single-chord loop
  never pushes into itself.
- **NoteTracker counts overlapping notes of one pitch.** A re-strike still sends off then on,
  but an older note's off only lowers the count, so the note sounds until its own off.
- **`Performer::chase(at)`** returns note-ons for everything that should be sounding at
  `at` (same counting rules), without allocating. The device sends it on transport start or
  jump, before rendering, so tied, pushed and long chords are heard wherever playback
  starts. A property test checks it against a full-history replay at random positions,
  beat positions, loop boundaries and exact note-off times.
- **The harness plays the steady state**: the window [L, 2L) of a three-pass render, plus
  `first` note-ons (the chase at the loop start) for the very first pass only. It used to
  repeat pass 0, which has no previous pass and so always struck its first downbeat.

## Consequences

- Loops sound the same in the harness as on the device from the second pass on.
- The device (M7) must call `chase` on transport start/jump; the header says so.
