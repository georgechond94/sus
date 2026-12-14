# 0015. Device core: parameters, worker thread, state

Date: 2026-12-12 · Status: accepted

## Context

M7 needs one engine object the Max external can wrap. Parameter changes and key switches can
arrive on Live's audio thread (automation, MIDI in), so they must be wait-free. Generation
takes tens of milliseconds and must never touch the audio thread.

## Decision

`DeviceCore` (`engine-cpp/device/core.*`):

- **Parameters**: one `std::atomic<float>` per stable ID (`device/params.hpp`), clamped to
  their range. `set_param` works from any thread. Voicing and arrangement parameters (key,
  voicing, pattern, harmonic rhythm, bars, loop, complexity) request a re-voice; rhythm and
  performance parameters are read live by the audio thread each block.
- **Requests** (`kGenerate`, `kReroll`, `kRevoice`, `kRestore`) are bits OR-ed into an
  atomic. That's wait-free from any thread. The worker polls every 3 ms (no
  condition-variable notify on the audio thread).
- **Worker**: the composer (or the Markov fallback when there's no model, it fails to load
  or it returns nothing) → voicing → arrangement → publish to the player (ADR 0014). The
  fallback's chord lengths come from the rhythm table; a re-roll keeps existing lengths.
- **State** (chords with lengths, locks, per-chord overrides, seed) is shared only between
  the main thread and the worker, under a mutex. The audio thread never takes it.
- **Save/load**: JSON with the progression, edits, seed, model version and every parameter
  by stable ID. Unknown IDs are ignored and missing ones keep their value, so sets survive
  device updates. A restored set plays the same notes at the same times (tested).
- Parameter table changes before the first release: Harmonic rhythm "model" is now shown
  as "natural" and is the default (ADR 0010); a Pace parameter is added.

## Verification

Tests cover model and fallback generation, re-roll with locks and edits, live vs re-voice
parameters, save/load giving identical playback, and the audio thread processing while the
worker generates. Each behaviour is mutation-checked. The core and player tests run clean
under ThreadSanitizer.

## Consequences

- The Max external wraps `DeviceCore`: parameters from `live.*` objects, transport from Live,
  events out as MIDI, and `save`/`load` through the device's stored state.
