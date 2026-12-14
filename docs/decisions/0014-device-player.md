# 0014. Device player: transport, swaps and safety (audio side of M7)

Date: 2026-12-12 · Status: accepted

## Context

The Max external (ADR 0004) needs an audio-thread core that turns Live's transport windows
into MIDI: no allocation, no locks, no stuck notes, and nothing drifting. It must accept new
progressions from a worker thread at any time.

## Decision

- **Hand-off: a lock-free triple buffer** of `Program` (an `Arrangement` plus `restart` and
  a serial). The worker fills and publishes; the player takes the newest when it chooses.
  Neither side waits.
- **Start or jump**: release everything, realign the loop to the song grid (PPQ 0, so bar 1
  plays chord 1), then **chase** (ADR 0013) so tied and held chords sound at once.
- **Stop**: release everything, including the pedal.
- **New progression while playing**: it takes over at the **next bar line** of the current
  loop. Everything is released there and the new chord is struck (chase), and a new
  progression (`restart`) starts its loop at that bar. A re-voice (`restart = false`) keeps
  the loop position.
- **Events come out in time order by construction.** Sorting after the note tracker has seen
  them could reorder simultaneous on/off pairs and unbalance notes.
- **Safety sweep**: a note older than the longest slot + a bar + 1.5 beats can never get a
  note-off from the renderer (a knob change can move its off into the past). It is released
  at the next block start.

Renderer fixes found by the new tests:

- A pattern's own anticipation (`push` steps) was applied on top of Push. When Push had
  already moved the next chord's start onto that hit, the hit was pushed a second time, and
  two chords were struck together (e.g. Am7 + Dm7). The pattern's push now means "the chord
  after the one written here".
- Hits moved onto the same instant (Push, Variation moves, arps) are merged into one strike
  at the louder velocity (voice sets combined), and hits moved onto or past the loop end
  are dropped (they doubled the next pass's downbeat).

## Verification

- 10 minutes at 174 BPM in random 32-1024-sample blocks equals one offline render, within a
  sample.
- A property test: 40 runs of 600 random blocks mixing play, stop, jumps, publishes
  (restart or re-voice) and knob changes (gate, legato, swing, humanise, push, variation,
  feel, pedal). Output is in time order and inside its window; no note is struck twice or
  released while silent; no note outlives the limit; nothing sounds after stop.
- Starting exactly on a note-off while another same-pitch note continues (578 positions
  found in real renders) keeps the continuing note.
- Each guard is mutation-checked.

## Consequences

- The Max wrapper only converts PPQ to sample offsets and passes events on.
- Still to do in M7: the worker (generation, voicing, arranging, publishing), parameters,
  state save/restore, and the Max external itself.
