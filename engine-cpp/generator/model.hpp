// Hand-written forward pass of the harmony transformer (ADR 0007): RMSNorm, rotary attention
// with a KV cache, SwiGLU, tied embeddings. Weights come from ml/model/export.py (CGW1).
//
// Decoding is batched: all rows share one prompt (prefilled once, its keys/values shared) and
// then step in lockstep, each row with its own generated keys/values. Runs on the generator
// thread, never on the audio thread; all buffers are allocated by reserve().
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace chordgen::gen {

struct ModelConfig {
  int n_layers = 0, d_model = 0, n_heads = 0, d_ff = 0, vocab = 0, context = 0;
  float rope_base = 10000.0f;
  std::string vocab_hash;
  int d_head() const { return d_model / n_heads; }
};

class Model {
 public:
  // Throws std::runtime_error on a malformed file.
  static std::unique_ptr<Model> load(const std::filesystem::path& path);
  // Another decoder over the same (shared, read-only) weights, with its own buffers.
  std::unique_ptr<Model> share() const;
  const ModelConfig& config() const { return w_->cfg; }

  // Allocates decoding buffers for `batch` rows, a prompt of up to `max_prompt` tokens and up
  // to `max_new` generated tokens per row.
  void reserve(int batch, int max_prompt, int max_new);

  // Runs the shared prompt; writes its last-position logits (vocab floats) to `logits`.
  void prefill(std::span<const int> prompt, std::span<float> logits);
  // One lockstep step: tokens[b] is row b's next input; writes batch x vocab logits.
  // `batch` may be smaller than reserved (rows beyond it are ignored).
  void step(std::span<const int> tokens, std::span<float> logits);
  int position() const { return prompt_len_ + generated_; }

  // Full single-sequence forward (tests): logits for every position, T x vocab.
  void forward(std::span<const int> tokens, std::vector<float>& logits);

 private:
  struct Layer {
    std::vector<float> n1, qkv, out, n2, gate, up, down;
  };
  struct Weights {
    ModelConfig cfg;
    std::vector<float> embed, norm;
    std::vector<Layer> layers;
    std::vector<float> cos, sin;  // context x d_head/2
  };
  void block(int layer, float* x, int rows, int pos, bool prompt_phase);
  void logits_from(const float* x, int rows, float* logits);

  std::shared_ptr<const Weights> w_;
  // Decoding state.
  int batch_ = 0, max_prompt_ = 0, max_new_ = 0, prompt_len_ = 0, generated_ = 0;
  std::vector<float> pk_, pv_;  // prompt K/V: layer x head x max_prompt x d_head
  std::vector<float> gk_, gv_;  // generated K/V: layer x row x head x max_new x d_head
  std::vector<float> x_, h_, qkv_, att_, ff1_, ff2_, silu_, scores_;  // scores_: rows x width
};

}  // namespace chordgen::gen
