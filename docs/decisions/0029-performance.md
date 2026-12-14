# 0029. Performance: measured, no int8 needed

Date: 2026-12-14 · Status: accepted

## Context

M9 says to profile the device, and to quantise the model to int8 only if needed. The author saw no
problems in Live. This ADR records measurements to back that up.

## Decision

`make bench` (`tools/device_bench.cpp`) runs the device core on the installed data, without
Live. It measures:
- load time;
- generation latency;
- the any-key table time;
- every audio block in each play mode. While the blocks run, another thread generates,
  re-voices, and switches alternatives every 150 ms.

It also counts every allocation made inside `process()`. The bench fails if any block uses
more than 25% of its budget, or if the audio thread allocates. A planted allocation was caught:
one per block.

Results on an M3 Pro Mac (Apple silicon, Release, trained model):

| | |
|---|---|
| load | 395 ms |
| generate 4 / 8 / 16 chords | 104 / 215 / 483 ms mean (p99 110 / 237 / 521) |
| generate 4 chords with a 60-rating taste | 105 ms |
| any-key table | 17 ms mean, 28 ms max |
| audio block, worst of all modes (budget 2.67 ms) | 81 µs, 3% of budget |
| audio block, p99.9 | 4–22 µs |
| allocations on the audio thread | 0 in every mode |

Generation runs on the worker thread, so its time only delays when a new progression appears;
it never delays the audio. **No int8 quantisation**: it would only speed up generation, which
is already well under a second, at some risk to quality.

## Consequences

Run `make bench` again after changes to the model size or the player. The audio-thread numbers
leave room for 64-sample buffers (worst case 6% of 1.33 ms).
