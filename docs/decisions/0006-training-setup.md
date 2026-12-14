# 0006. Transformer training setup on Apple MPS

Date: 2026-12-12 · Status: accepted

## Context

The spec's starting point is 6 layers × 384 wide (~10M parameters), AdamW at 3e-4 with cosine
decay and 2k warmup, ~64k-token batches, bf16, early stopping on validation infilling loss.
Training runs locally on an M3 Pro (18 GB unified memory). The local-run budget is 12 hours;
past that, the spec says ask about a cloud GPU.

## Decision

- **Model:** 6 × 384, 6 heads, SwiGLU (hidden 1024), RoPE, RMSNorm, tied embeddings:
  10.68M parameters. Vocabulary: 156 tokens (32 extension combos with ≥ 50 occurrences).
- **Throughput:** MPS sustains ~22k tokens/s for this model. It is launch-bound: fused
  RMSNorm, bf16 and hand-written attention changed nothing. The CPU manages ~7.6k tokens/s.
- **Budget:** 9,000 steps of ~64k tokens is ~580M tokens (~54 tokens per parameter), about
  8.7 hours. That is under the 12-hour local limit, so no cloud spend. Warmup is scaled to
  900 steps (10%), because the spec's 2k assumed a longer run.
- **Memory:** activations take ~260 KB per token in fp32, so a 64k-token batch cannot run in
  one pass. Each step uses micro-batches of 128 windows, sorted by length so little is wasted
  on padding, and accumulates gradients weighted by token count. The MPS allocator is capped
  (`PYTORCH_MPS_HIGH_WATERMARK_RATIO=0.6`); without the cap it grew until the machine swapped.
- **Loss:** computed only on chord tokens and EOS (and the appended spans for infilling).
  Predicting control tokens would only learn the dropout noise.
- **Sampling weights:** source quality weight × family size^-0.5. Chordonomicon (80% of
  windows) becomes ~56% of samples; jazz and the curated sources rise accordingly.
- **Objectives:** 60% next-token, 40% infilling (1–3 non-adjacent spans covering 20–60% of the
  chords). Control dropout is 0.15 per control.

## Consequences

- A larger model, or more steps, needs a faster GPU than a laptop's.
- The step count is a budget, not a convergence guarantee. Early stopping and the model card
  history show whether validation loss was still falling.
