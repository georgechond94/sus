# 0009. Inversions: voice-leading controls, bass-line inversions, per-chord overrides

Date: 2026-12-12 · Status: accepted

## Context

The main fault of chord generators is that they sound mechanical, every chord in
root position. Movement should be minimal and use inversions; the user should be able to
pick a chord's inversion.

The training data cannot teach this. Its chords are symbols: 12.4 % carry a slash bass (measured on the training windows),
and none record the upper voices. Which inversion to play is a voicing decision, so it
belongs in the voicing engine, not the model.

What the engine already did: Viterbi over every inversion and octave placement of each
style, minimising total voice movement. Close voicing on I–V–vi–IV moves 9 semitones in
total; root position at the best octaves moves 32. What was missing:

- The two rootless forms were separate styles. A rootless-A ii–V–I jumped (it moved 952
  semitones over the snapshot set), where pianists alternate A and B.
- The bass always played the written root, so a line like C G/B Am never appeared unless
  the model wrote the slash.
- There was no way to adjust a single chord.

## Decision

- **Rootless A/B pairing.** Choosing either style offers both forms. The chosen one gets a
  1-point preference per chord, so voice leading decides (ii–V–I: C E F A, B E F A,
  B D E G). Snapshot movement for rootless styles fell from 952 to 276 semitones.
- **Bass inversions (0–1).** A small dynamic program over (root, 3rd, 5th, 7th) × octave
  per chord. Leaps cost 0.6 per semitone, steps are free and a held note costs 0.5.
  Inversions carry penalties that shrink as the knob rises. Rules: a 5th in the bass moves
  by step or holds (passing or pedal 6/4); a 7th resolves down by step; the first chord does
  not open on a 6/4 or a 7th in the bass; written slash basses are never changed. At 0 the
  original greedy nearest-octave bass is used, bit for bit. Device default 0.5: it gives
  C G/B Am F, Canon's C G/B Am Em/G F C/E F G, and C F/C C G7/B C, and leaves I–vi–IV–V
  alone.
- **Voice leading (0–2)** scales the movement and top-leap costs. **Root position** removes
  inverted candidates for styles that contain the root.
- **Per-chord overrides** (`ChordOverride`): a pinned bass tone, and an inversion shift that
  rotates the planned voicing. The Viterbi pass then runs again, so the neighbouring chords
  lead into and out of it.
- The rhythm engine's alternating and walking basses are now measured from the chord root,
  not the bass note. This also fixes written slash chords, where the old "bass + 7" was
  not a chord tone.
- The harness shows the chord as it sounds (G/B, not G) and has the controls, including
  per-chord buttons that re-voice in place.

## Consequences

- The rootless entries of the voicing snapshot changed; nothing else changed.
- The device state must save per-chord overrides alongside locks (M7).
- The bass-inversion default was set by ear (listening pack m5-voicing).
