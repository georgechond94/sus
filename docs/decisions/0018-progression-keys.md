# 0018. Progression keys (the default play mode)

Date: 2026-12-12 · Status: accepted

## Context

In use, a progression that plays only while Live's transport runs is
unusable: a player wants to press a key (or send a MIDI note) and hear the whole sequence. The
spec's modes don't cover this: slot plays one chord per key, and sequencer follows the host
transport.

## Decision

A fifth play mode, **progression**, appended to `play_mode` (existing option numbers are
unchanged) and made the default:

- Holding a key plays the whole progression from chord 1, with its chord lengths, pattern,
  push and feel. Releasing it stops everything.
- The key transposes: C3 (60) plays it as written, other keys by their distance from C3,
  e.g. D3 a tone up, C4 an octave up, G2 a fourth down. Notes moved outside 0–127 are dropped
  (on and off alike, so nothing hangs).
- It runs on the device's own clock, in beats from the press, at the host's tempo, whatever
  the transport does (stopped, playing, looping). Events go out at the host time of the block.
- Pressing another key while one is held transposes in place: same position, the sounding
  chord re-struck in the new key. The last key pressed is the one that plays.
- **Latch** (existing parameter, now in the device): releasing keeps it playing; pressing that
  key again stops it, and another key transposes.
- A new progression (Generate) takes over at the next bar of the playing sequence.
- Starting from chord 1 chases what the previous pass ties into it (e.g. a pushed first
  chord), as the harness does.

## Verification

Player tests check the sequence from a press against an offline render, note for note, at
three transpositions, with the transport stopped and playing. They also cover in-place
transposition, latch, restarting from chord 1 on each press, and the random key/transport
property test with progression mode and latch. Each behaviour is mutation-checked (two weak
tests found and strengthened). The core test covers the default mode with the host
stopped. In standalone Max 9 a held key played the progression through its chord changes
with the transport stopped.

## Update: the pressed key is the tonic heard

With plain transposition, the strip's chords and the Key selector didn't match what
was heard. Now the pressed key sets the tonic: transpose = note − (60 + Key), so D3 plays the
progression in D whatever the Key is, and the Key's tonic in the C3 octave plays as written.
While a key plays, the chord strip names the chords in the key being heard and the status
line says "playing in D". When idle, the strip shows the Key selector's key, which still
sets the key for sequencer and slot modes. Tests cover Key = E with E3, C3 and F3 and the
snapshot's heard key; mutation-checked. In standalone Max, C♯3 with Key = C showed "playing in D♭".
