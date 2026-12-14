# 0016. The Max external and the generated .amxd

Date: 2026-12-12 · Status: accepted

## Context

M7 v1 is a Max for Live MIDI effect (ADR 0004) wrapping `DeviceCore` (ADR 0015). Several
choices are not obvious from the spec.

## Decision

**External (`engine-cpp/max/chordgen_tilde.cpp`, `chordgen~`).** An MSP object, so its
perform routine runs once per signal vector on the audio thread:

- Transport from Max's global ITM (Live drives it in Max for Live): ticks → PPQ, tempo,
  playing state.
- `HostClock` (`device/host_clock.hpp`, tested) turns per-block host readings into the
  contiguous blocks the Player needs. Host positions are rounded, and the Player treats any
  gap as a jump (release everything, chase). So while playing, each block starts where the
  last ended and its end follows the host. Drift is absorbed by stretching or shrinking a block
  (within 0.5–2× its nominal length), and a reading more than half a beat off is a real
  relocation.
- MIDI goes from the perform routine through a lock-free SPSC ring to a clock (scheduler),
  which sends the bytes to `[midiout]`. Timing is quantised to the signal vector: 64 samples
  in Max for Live, about 1.5 ms at 44.1 kHz. That's below what can be heard, and far below
  the Feel offsets.
- Data: `~/Library/Application Support/chordgen` (installed by `make device-install`),
  else `chordgen-data` next to the external. Frozen devices unpack to a cache, so the
  first location is the reliable one.
- Built universal (arm64 + x86_64), ad-hoc signed, against the official Max SDK headers
  (`max-sdk-base`, MIT, pinned commit). Max resolves its API at load time, so no Max
  library is linked.

**State in the Live set.** The external sends `state <base64 JSON>` whenever the progression
or an edit changes. A hidden blob parameter (`pattr`, `parameter_type` 3) stores it with the
set and sends it back on load as `restore`. Base64 means no JSON character ever needs
escaping by Max or Live. Each generation is an undoable change in Live. Parameters are
`live.*` objects (stored and automated by Live), with the engine's stable IDs as scripting
names.

**Restore vs generate.** A new device generates once (`init` from `live.thisdevice`) only if
nothing was restored. In the core, a restore wins over generate requests queued before it,
and a generation that finishes after a load is discarded. A lock or edit made while a re-roll
runs is kept: the re-roll runs again on top of it. Tests use a before-commit hook to land
the load or edit at exactly that point, and each case is mutation-checked.

**The .amxd is generated** (`ml/device/amxd.py`) from the engine's parameter table, so IDs,
ranges, defaults and option lists can't drift from the C++. The container layout was checked
against the MIDI effect template that ships with Live 12. Performance parameters (play mode,
slot keys, latch, velocity shapes, mod wheel, bend) are left out until they're implemented.

## Verification

- C++ tests for the clock (contiguity, no drift over 9 minutes of jittery input, tempo
  mismatch, start/stop/relocation), base64 (RFC 4648 vectors, random round trips, malformed
  input) and the core races. Each is mutation-checked. ThreadSanitizer is clean.
- `chordgen_device_smoke` runs the core on the installed data. On 2026-12-12 it generated
  with the Markov fallback and real rhythm patterns, and every note-on had its note-off
  after stop.
- `engine-cpp/max/smoke.py`: in standalone Max 9.0.7 (bundled with Live 12) the external
  loaded, found the data, generated on `init`, and sent cells, status and a state that decodes
  to the progression. With DSP and the transport running it sent MIDI: 1,000 blocks, beat 7.8
  after 4 s at 120 BPM, two chords of note-ons and offs.
- Not yet verified: the device inside Live (the parameter UI, the blob state across a
  save/reopen, `[midiout]` into an instrument). They were checked by hand in Live.

## Consequences

- `make device` builds it all; `make device-install` installs the data and puts the device in
  the Live User Library. CI builds the external on macOS (universal, `ext_main` exported).
