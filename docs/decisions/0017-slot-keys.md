# 0017. Slot keys

Date: 2026-12-12 · Status: accepted

## Context

M7 needs slot and sequencer modes. Per the spec, keys from C3 upward trigger chord slots 1–16
(chromatic or white keys only); hold = the pattern plays in sync, tap = one hit; in sequencer
mode keys can still override.

## Decision

- Each published program carries one **solo arrangement** per chord: that chord alone,
  looping the pattern over the pattern's length (at least a bar), with the progression's
  arrangement options. A held slot key switches the Player to it on the **song grid**
  (origin 0), so its pattern lines up with the bars whenever the key goes down.
- **A press strikes the chord at once**, with the key's velocity, even between pattern
  hits. The strike sounds until the pattern re-strikes those pitches or the key is released.
  A pattern note-on landing within a 64th of the press merges into the strike, so a press on
  a hit never flams or double-strikes.
- **Release:** sequencer mode chases the sequence back in at that moment (its chord sounds
  at once). Slot mode goes silent. Pressing another slot key switches to it; the last key
  pressed wins.
- **Transport stopped:** a key sounds its chord while held, in every mode.
- C3 is MIDI 60 (Live's naming). Notes below C3 are swallowed for now: C1–B2 are reserved
  for key switches and bass override (M8). Slots beyond the progression's length are ignored.
- Keys travel from Max's scheduler to the audio thread through a wait-free SPSC queue and act
  at the start of the next block (about 1.5 ms).
- Any-key and follow (M8) play like sequencer until they're implemented.

## Verification

Player tests: a held key overrides the sequence and only its chord sounds while held; the
press strikes at once with the key's velocity; release inside a hit resumes the sequence;
solo hits match an offline render on the song grid (one-bar charleston figure); stopped
keys; layouts and the zone; a random key/transport/publish property test (30 trials × 800
blocks) with no stuck notes. Each behaviour is mutation-checked: two weak tests were found
this way and strengthened. ThreadSanitizer is clean. In standalone Max 9, `note 61 100` with
the transport stopped sent five note-ons (bass plus four upper voices).
