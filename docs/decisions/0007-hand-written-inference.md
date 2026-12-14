# 0007. Decision 5: a hand-written C++ forward pass instead of ONNX Runtime

Date: 2026-12-12 · Status: accepted

## Context

Decision 5 chooses between ONNX Runtime, statically linked (the default), and a hand-written
C++ forward pass. The spec allows the fallback "if that proves painful". v1 is a Max for Live
device (ADR 0004): it runs inside Live's process next to other devices, the risk the spec
flags for ORT. ORT ships prebuilt binaries only as shared libraries. Static linking means
building ORT from source (hours of build time, several GB of disk) and maintaining that build
on every platform.

## Decision

- The device runs the model through a hand-written forward pass (`engine-cpp/generator/model`):
  RMSNorm, rotary attention with a KV cache, SwiGLU, tied embeddings, about 300 lines.
- Matrix products use Apple's Accelerate (`cblas_sgemm`) on macOS and a portable loop
  elsewhere.
- Batched decoding shares the prompt's keys and values across all candidates (computed
  once); each row keeps only its generated positions. That cuts cache memory about 3×.
- Weights ship in a small binary format (`CGW1`, `ml/model/export.py`) with the vocab hash.
  The device refuses mismatched files.
- Verification is the same bar the spec sets for ONNX: logits within 1e-4 of PyTorch. A
  committed tiny model, `tests/golden/tiny_model.*`, checks full forwards and batched cached
  decoding (2 rows, and 12 rows for the parallel path) in CI. `make export` checks the
  trained checkpoint against PyTorch at every position of 8 real test windows
  (`chordgen_model_parity`).
- `make export` also writes a full-sequence ONNX graph (`artifacts/export/model.onnx`, no
  KV cache) and checks it against ONNX Runtime on the same windows, for the M3 criterion.
  That keeps a JUCE build free to use ORT later; it would need prefill and decode graphs
  then.

## Results (base model, 2026-12-13)

- 10.7M parameters; 42.7 MB of weights. Parity at 297 positions: C++ 2.0e-5, ONNX 2.0e-5,
  with the same top token everywhere.
- Speed (Release, Apple M1, 64 candidates with guidance): load 0.4 s; 4 chords 100 ms;
  8 chords 200 ms; 16 chords 450 ms. The spec's 150 ms for 8 chords assumed a smaller model.
  ADR 0008 lifted the size cap, and the cost is now the matrix products themselves (BLAS
  thread count makes no difference). Generation runs on the device's worker thread, so the
  audio never waits; a re-roll is heard on the next bar boundary either way. If it ever
  matters: fewer candidates, int8 weights, or a distilled model, each checked by ear.

## Consequences

- No third-party runtime in the device: no symbol clashes, no ORT version drift, a smaller
  bundle.
- We own the kernel code; any architecture change must be made in both PyTorch and C++.
  The parity tests catch a mismatch.
- int8 quantisation (M9, if latency needs it) would be our own code too.
