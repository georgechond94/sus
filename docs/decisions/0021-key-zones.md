# 0021. Key zones: key switches, bass override and the playing chord

Date: 2026-12-13 · Status: accepted

## Context

The spec (Play, "Key zones") splits the keyboard into three zones:
- C1–B1 are key switches. C1 re-rolls, D1/E1 step through alternatives, F1 locks the current
  chord, G1 toggles latch and A1 is panic.
- C2–B2 override the bass: the held note becomes the chord's bass, for live slash chords.
- C3 and up are the chord keys.

Before this ADR, every key was a chord key. Slot mode used C3 up (ADR 0017). Progression mode
used any key, as a transposition (ADR 0018). The engine had no notion of "alternatives" or
"the chord that is playing", and nothing marked which rendered note was the bass.

## Decision

- **Naming and default.** Zones use Live's octave naming (C1 = MIDI 36, C2 = 48, C3 = 60). A
  new `key_zones` toggle parameter, on by default, turns them off so that every key is a chord
  key again, as before.
- **Routing on the audio thread.** `DeviceCore::process` splits each block's keys:
  - Key switches become lock-free requests to the worker: `kReroll`, plus three new command
    bits, `kNextAlt`, `kPrevAlt` and `kLockCurrent`.
  - Latch (G1) is flipped with the atomic `set_param`.
  - Panic is a `Keys` flag: the player sends every note-off at the block start and forgets its
    keys, so a latched progression stops.
  - Nothing in this path allocates or locks.
- **Alternatives.** Each generation keeps its best progression plus the composer's three
  alternatives. The Markov fallback makes three more from derived seeds, kept only if they
  differ. D1/E1 cycle through them, wrapping round. They are saved in the device state. An
  alternative was made around the locks of its generation. If the locks have changed since,
  D1/E1 re-roll around the new locks instead of bringing back a chord that ignores them.
- **The playing chord.** The player reports the chord sounding at the end of each block:
  - the held slot;
  - else the position in the progression or the transport loop;
  - else -1 when stopped.
  This drives F1 (lock the chord being heard) and the strip highlight. A `version` counter in
  the snapshot changes with everything the strip shows, so locks made from the keyboard
  redraw it.
- **Bass override.**
  - `rhythm::Event` gains a `bass` flag. It sits in existing padding, so the size is
    unchanged. The renderer and the chase set it on the bass line's notes: root, fifth,
    walking, pedal, and the bass inside arpeggios that include it. It works whatever the bass
    channel is, including the chord channel.
  - The player maps flagged notes to the held pitch class, choosing the nearest such note to
    the written one (from a fifth below to a fourth above), so the register is kept.
  - A per-note map keeps each note-off balanced with its note-on.
  - Pressing or releasing a bass key re-strikes the sounding bass at once. Chord tones are
    untouched.
  - If several bass keys are held, the last one pressed wins.
- **The Max device.**
  - The external echoes parameter changes the engine made itself (`paramout <id> <v>`). The
    patcher applies them to the Live control with `set`, so G1's latch shows in Live and is
    saved. The echo starts from the engine's defaults, so it never overwrites a set's saved
    values while they load.
  - The playing cell turns blue-grey, or light amber if it is locked.

## Consequences

- Chord keys below C3 need `key_zones` off. In progression mode the old any-key transposition
  over the whole keyboard is still available that way.
- The override is pitch-class only: it re-voices no chord tones. A held E under C major gives
  C/E as voiced, which is the slash chord the spec asks for.
- A bass note that is already being swept by a chase or a new progression has its map entry
  cleared, so no note-off can refer to a pitch that never sounded.
- Tests:
  - [m8]: 12 player and core cases, including random runs of bass keys, slot keys, panics,
    jumps and publishes, with bass and chords sharing a channel.
  - Two patcher tests.
  - 20 mutants were tried and all are caught. Six of them first survived and exposed weak
    tests, which were fixed:
    - A block jump hid a missing re-strike.
    - Only the upward register case was tested.
    - The walking and arpeggio bass paths were not covered.
    - A colour test compared the message with the function that builds it.
- Remaining M8 work: velocity, mod wheel and bend expression; sustain as latch; any-key and
  follow modes; UI v1.
