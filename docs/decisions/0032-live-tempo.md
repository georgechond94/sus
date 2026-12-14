# 0032. The tempo comes from Live's API

Date: 2026-12-14 · Status: accepted

## Context

With Live set to 87 BPM, but sus kept playing at 120 and the readout under the cards said
120.00. The external read the tempo from Max's transport (`itm_gettempo` on the global ITM). In
that Live, the clock reported 120 while the set ran at 87. Progression, slot, any-key and
follow modes all run on the device's own clock at "the host tempo", so they all drifted out of
time, and so did a `.mid` export.

## Decision

- The device watches Live's tempo through the Live API. When the device is ready
  (`live.thisdevice`), it finds `live_set` with `live.path`, then has `live.observer` watch its
  `tempo`. The observer gives the current value straight away and again on every change, and
  each value reaches the engine as `tempo <bpm>`.
- The external stores the last tempo atomically, ignoring values outside 20–999. The audio
  thread, the readout and the `.mid` export all use it. Max's transport tempo is used only
  until the first value arrives.
- The patcher test checks the wiring. The standalone Max smoke patch sends `tempo 87.` and
  records the readout. It wasn't run this time, because Live was open and shares the same Max.

## Consequences

Tempo changes, including tempo automation, reach the engine at the observer's rate, which is
fine for a tempo setting. The beat position in sequencer mode still comes from the ITM.
