# 0004. Max for Live device first; JUCE plugin later

Date: 2026-12-12 · Status: accepted

## Context

The spec targets a JUCE 8 plugin (VST3/AU/standalone). The author produces in Ableton Live 12
Suite (12.2.2 with Max 9.0.7 bundled) and asked whether JUCE is needed for a Max for Live
device. It is not. For a personal tool (decision 2), M4L removes the VST3 MIDI routing
workaround, the JUCE licence question (AGPLv3 or commercial), plugin builds and code signing.
It costs portability: the device runs only in Live Suite or with the M4L add-on.

## Decision

- v1 is a **Max for Live MIDI effect** (`.amxd`) placed before an instrument on the same track.
  A Live 12 **MIDI Generator** device ("write a progression into this clip") is planned
  alongside it, since it is cheap once the external exists.
- The engine runs in a **C++ Max external** built on the Max SDK (MIT) that links the existing
  JUCE-free `engine-cpp`. The engine API is host-agnostic: it renders MIDI events for a window
  of host musical time (PPQ). The same calls would drive a JUCE `processBlock` later.
- Timing comes from Live's transport through Max (`plugsync~`-style beat position, in audio
  interrupt mode). Events are scheduled tempo-relative, so they cannot drift against the
  transport. Jitter is at most one signal vector, and the drift test measures it.
- Controls are `live.*` objects: automatable in Live, saved with the set, mappable to Push.
  State such as the progression, locks, alternatives and seed is stored with the device
  (`pattr`/dictionary), so a set reopens with the same chords.
- The JUCE plugin becomes an **extension after M9**. The JUCE-specific parts of the spec
  (VST3/AU formats, JUCE UI, code signing) are kept as the plan for that extension.

Decisions answered on the same date:

- **2: personal tool.** Licences are still recorded per source in `ml/data/SOURCES.md`, and the
  adapters stay separate so the model can be retrained on a cleared subset.
- **3: use every quality source that is openly downloadable**, including research-only or
  non-commercial ones (allowed for personal use). Sources behind an account or agreement
  that need an account are skipped and listed in SOURCES.md.
- The remaining open decisions took the design's defaults
  unless an ADR records a reasoned exception. Listening packs are still written at every
  milestone; tuning continues on automatic metrics until ratings arrive.

## Consequences

- M7 to M9 change: no VST3/AU or installers. Instead: the external, the `.amxd` device, a
  Live set that demonstrates it, and packaging as a Live Pack or a folder.
- Success criterion "loads in at least one other DAW" moves to the JUCE extension.
- The audio-thread rules still apply: in audio interrupt mode the Max scheduler runs on the
  audio thread, so the external must not allocate, lock or do I/O in its scheduler or perform
  paths.
- Windows: the engine is still built in CI; the external is built for macOS first.
