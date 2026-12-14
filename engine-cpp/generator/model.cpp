#include "generator/model.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <stdexcept>

#if defined(__APPLE__) && defined(__clang__)  // Accelerate headers need clang
#define ACCELERATE_NEW_LAPACK 1
#include <Accelerate/Accelerate.h>
#define CHORDGEN_HAVE_CBLAS 1
#endif
#if defined(__APPLE__) && defined(__clang__)  // libdispatch's headers need clang too
#include <dispatch/dispatch.h>
#define CHORDGEN_HAVE_DISPATCH 1
#endif
#if defined(_MSC_VER) && !defined(__clang__)
// MSVC's parallel algorithms run on the Windows thread pool: no threads of our own to start or
// join (joining them while Max unloads the DLL could deadlock).
#include <array>
#include <execution>
#define CHORDGEN_HAVE_PAR 1
#endif

namespace chordgen::gen {
namespace {

// fn(i) for i in [0, n): across cores (libdispatch on macOS, the Windows thread pool with
// MSVC; each i writes only its own memory), else in order. Worker thread only.
template <typename F>
void parallel_for(int n, F&& fn) {
#if CHORDGEN_HAVE_DISPATCH
  if (n >= 8) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wnullability-extension"
    dispatch_apply_f(
        static_cast<std::size_t>(n), DISPATCH_APPLY_AUTO, &fn,
        [](void* ctx, std::size_t i) { (*static_cast<F*>(ctx))(static_cast<int>(i)); });
#pragma clang diagnostic pop
    return;
  }
#elif CHORDGEN_HAVE_PAR
  if (n >= 8) {
    // At most kChunks tasks, each a contiguous run of i (an index array needs no allocation).
    static constexpr int kChunks = 64;
    static constexpr auto ids = [] {
      std::array<int, kChunks> a{};
      for (int c = 0; c < kChunks; ++c) a[static_cast<std::size_t>(c)] = c;
      return a;
    }();
    const int chunks = std::min(n, kChunks);
    std::for_each(std::execution::par, ids.begin(), ids.begin() + chunks, [&](int c) {
      for (int i = n * c / chunks; i < n * (c + 1) / chunks; ++i) fn(i);
    });
    return;
  }
#endif
  for (int i = 0; i < n; ++i) fn(i);
}

// Whether a fallback matrix product is big enough to be worth spreading across cores.
[[maybe_unused]] bool worth_parallel(long long flops) {
  return flops >= 1 << 16;
}

// Dot product with independent partial sums, so compilers vectorise it without fast-math.
float dot(const float* a, const float* b, int n) {
  float acc[8] = {};
  int i = 0;
  for (; i + 8 <= n; i += 8)
    for (int j = 0; j < 8; ++j) acc[j] += a[i + j] * b[i + j];
  float s = ((acc[0] + acc[1]) + (acc[2] + acc[3])) + ((acc[4] + acc[5]) + (acc[6] + acc[7]));
  for (; i < n; ++i) s += a[i] * b[i];
  return s;
}

// y[M x N] = x[M x K] * W^T, W stored N x K (PyTorch Linear layout).
void matmul_t(const float* x, const float* w, float* y, int m, int n, int k) {
#if CHORDGEN_HAVE_CBLAS
  cblas_sgemm(CblasRowMajor, CblasNoTrans, CblasTrans, m, n, k, 1.0f, x, k, w, k, 0.0f, y, n);
#else
  // Without BLAS: each output is a dot product of two contiguous rows, which dot() vectorises.
  // Split over output columns: W's rows are read once per column block, by one core.
  auto column = [&](int j) {
    const float* wj = w + static_cast<std::ptrdiff_t>(j) * k;
    for (int i = 0; i < m; ++i)
      y[static_cast<std::ptrdiff_t>(i) * n + j] =
          dot(x + static_cast<std::ptrdiff_t>(i) * k, wj, k);
  };
  if (worth_parallel(static_cast<long long>(m) * n * k))
    parallel_for(n, column);
  else
    for (int j = 0; j < n; ++j) column(j);
#endif
}

// C[M x N] = A[M x K] * B (B is K x N, or N x K with trans_b), with leading dimensions.
void gemm(bool trans_b, int m, int n, int k, const float* a, int lda, const float* b, int ldb,
          float* c, int ldc) {
#if CHORDGEN_HAVE_CBLAS
  cblas_sgemm(CblasRowMajor, CblasNoTrans, trans_b ? CblasTrans : CblasNoTrans, m, n, k, 1.0f, a,
              lda, b, ldb, 0.0f, c, ldc);
#else
  // Without BLAS: rows of B^T are dot products; otherwise C's row accumulates rows of B
  // (i-t-j order), both contiguous inner loops that compilers vectorise.
  auto row = [&](int i) {
    const float* ai = a + static_cast<std::ptrdiff_t>(i) * lda;
    float* ci = c + static_cast<std::ptrdiff_t>(i) * ldc;
    if (trans_b) {
      for (int j = 0; j < n; ++j) ci[j] = dot(ai, b + static_cast<std::ptrdiff_t>(j) * ldb, k);
    } else {
      std::fill(ci, ci + n, 0.0f);
      for (int t = 0; t < k; ++t) {
        const float at = ai[t];
        const float* bt = b + static_cast<std::ptrdiff_t>(t) * ldb;
        for (int j = 0; j < n; ++j) ci[j] += at * bt[j];
      }
    }
  };
  if (worth_parallel(static_cast<long long>(m) * n * k))
    parallel_for(m, row);
  else
    for (int i = 0; i < m; ++i) row(i);
#endif
}

// x[i] = exp(x[i]) for n values.
void exp_inplace(float* x, int n) {
#if CHORDGEN_HAVE_CBLAS
  vvexpf(x, x, &n);
#else
  for (int i = 0; i < n; ++i) x[i] = std::exp(x[i]);
#endif
}

void rmsnorm(const float* x, const float* w, float* y, int d) {
  float ss = 0.0f;
  for (int i = 0; i < d; ++i) ss += x[i] * x[i];
  const float inv = 1.0f / std::sqrt(ss / static_cast<float>(d) + 1e-6f);
  for (int i = 0; i < d; ++i) y[i] = x[i] * inv * w[i];
}

std::size_t sz(long long v) {
  return static_cast<std::size_t>(v);
}

}  // namespace

std::unique_ptr<Model> Model::load(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) throw std::runtime_error("cannot open " + path.string());
  char magic[4];
  in.read(magic, 4);
  if (std::memcmp(magic, "CGW1", 4) != 0) throw std::runtime_error("not a CGW1 weights file");
  std::uint32_t hdr[7];
  in.read(reinterpret_cast<char*>(hdr), sizeof hdr);
  if (hdr[0] != 1) throw std::runtime_error("unsupported weights version");
  auto w = std::make_shared<Weights>();
  ModelConfig& c = w->cfg;
  c.n_layers = static_cast<int>(hdr[1]);
  c.d_model = static_cast<int>(hdr[2]);
  c.n_heads = static_cast<int>(hdr[3]);
  c.d_ff = static_cast<int>(hdr[4]);
  c.vocab = static_cast<int>(hdr[5]);
  c.context = static_cast<int>(hdr[6]);
  in.read(reinterpret_cast<char*>(&c.rope_base), sizeof(float));
  char hash[64];
  in.read(hash, 64);
  c.vocab_hash.assign(hash, strnlen(hash, 64));
  if (c.n_layers <= 0 || c.d_model <= 0 || c.n_heads <= 0 || c.d_model % c.n_heads || c.vocab <= 0)
    throw std::runtime_error("bad model header");
  auto read = [&](std::vector<float>& v, long long n) {
    v.resize(sz(n));
    in.read(reinterpret_cast<char*>(v.data()), static_cast<std::streamsize>(n * 4));
    if (!in) throw std::runtime_error("truncated weights file");
  };
  const long long d = c.d_model, ff = c.d_ff;
  read(w->embed, static_cast<long long>(c.vocab) * d);
  w->layers.resize(sz(c.n_layers));
  for (auto& L : w->layers) {
    read(L.n1, d);
    read(L.qkv, 3 * d * d);
    read(L.out, d * d);
    read(L.n2, d);
    read(L.gate, ff * d);
    read(L.up, ff * d);
    read(L.down, d * ff);
  }
  read(w->norm, d);
  // Rotary tables, computed as in PyTorch (float32 angles).
  const int half = c.d_head() / 2;
  w->cos.resize(sz(static_cast<long long>(c.context) * half));
  w->sin.resize(w->cos.size());
  for (int t = 0; t < c.context; ++t)
    for (int i = 0; i < half; ++i) {
      const float inv =
          1.0f / std::pow(c.rope_base, static_cast<float>(i) / static_cast<float>(half));
      const float a = static_cast<float>(t) * inv;
      w->cos[sz(static_cast<long long>(t) * half + i)] = std::cos(a);
      w->sin[sz(static_cast<long long>(t) * half + i)] = std::sin(a);
    }
  auto m = std::unique_ptr<Model>(new Model());
  m->w_ = std::move(w);
  return m;
}

std::unique_ptr<Model> Model::share() const {
  auto m = std::unique_ptr<Model>(new Model());
  m->w_ = w_;
  return m;
}

void Model::reserve(int batch, int max_prompt, int max_new) {
  const auto L = static_cast<long long>(w_->cfg.n_layers);
  const auto H = static_cast<long long>(w_->cfg.n_heads);
  const auto D = static_cast<long long>(w_->cfg.d_head());
  batch_ = std::max(batch, 1);
  max_prompt_ = max_prompt;
  max_new_ = max_new;
  pk_.assign(sz(L * H * max_prompt * D), 0.0f);
  pv_.assign(pk_.size(), 0.0f);
  gk_.assign(sz(L * batch_ * H * max_new * D), 0.0f);
  gv_.assign(gk_.size(), 0.0f);
  const long long rows = std::max(batch_, 1), d = w_->cfg.d_model;
  x_.assign(sz(rows * d), 0.0f);
  h_.assign(sz(rows * d), 0.0f);
  qkv_.assign(sz(rows * 3 * d), 0.0f);
  att_.assign(sz(rows * d), 0.0f);
  ff1_.assign(sz(rows * w_->cfg.d_ff), 0.0f);
  ff2_.assign(sz(rows * w_->cfg.d_ff), 0.0f);
  silu_.assign(sz(rows * w_->cfg.d_ff), 0.0f);
  scores_.assign(sz(rows * (max_prompt + max_new + 1)), 0.0f);
  prompt_len_ = generated_ = 0;
}

// Runs one block for `rows` rows at sequence position `pos` (all rows at the same position).
// In the prompt phase there is a single row whose K/V go to the shared prompt cache.
void Model::block(int layer, float* x, int rows, int pos, bool prompt_phase) {
  const Layer& Lw = w_->layers[sz(layer)];
  const int d = w_->cfg.d_model, H = w_->cfg.n_heads, D = w_->cfg.d_head(), half = D / 2;
  for (int r = 0; r < rows; ++r)
    rmsnorm(x + sz(static_cast<long long>(r) * d), Lw.n1.data(),
            h_.data() + sz(static_cast<long long>(r) * d), d);
  matmul_t(h_.data(), Lw.qkv.data(), qkv_.data(), rows, 3 * d, d);
  const float* cs = w_->cos.data() + sz(static_cast<long long>(pos) * half);
  const float* sn = w_->sin.data() + sz(static_cast<long long>(pos) * half);
  const float scale = 1.0f / std::sqrt(static_cast<float>(D));
  // Rotary embedding and this position's K/V, for every row and head.
  for (int r = 0; r < rows; ++r) {
    float* q = qkv_.data() + sz(static_cast<long long>(r) * 3 * d);
    float* k = q + d;
    float* v = q + 2 * d;
    for (int hh = 0; hh < H; ++hh) {
      for (float* vec : {q + hh * D, k + hh * D}) {
        for (int i = 0; i < half; ++i) {
          const float a = vec[i], b = vec[i + half];
          vec[i] = a * cs[i] - b * sn[i];
          vec[i + half] = a * sn[i] + b * cs[i];
        }
      }
      float* kdst;
      float* vdst;
      if (prompt_phase) {
        const long long off = ((static_cast<long long>(layer) * H + hh) * max_prompt_ + pos) * D;
        kdst = pk_.data() + sz(off);
        vdst = pv_.data() + sz(off);
      } else {
        const long long off =
            (((static_cast<long long>(layer) * batch_ + r) * H + hh) * max_new_ + generated_) * D;
        kdst = gk_.data() + sz(off);
        vdst = gv_.data() + sz(off);
      }
      std::copy_n(k + hh * D, D, kdst);
      std::copy_n(v + hh * D, D, vdst);
    }
  }
  // Attention, one head at a time. Every row attends over the shared prompt cache (one
  // matrix product for all rows), then over its own generated cache.
  const int np = prompt_phase ? pos + 1 : prompt_len_;
  const int ng = prompt_phase ? 0 : generated_ + 1;
  const int width = np + ng;  // scores per row
  for (int hh = 0; hh < H; ++hh) {
    const float* pk = pk_.data() + sz((static_cast<long long>(layer) * H + hh) * max_prompt_ * D);
    const float* pv = pv_.data() + sz((static_cast<long long>(layer) * H + hh) * max_prompt_ * D);
    const float* q0 = qkv_.data() + hh * D;
    gemm(true, rows, np, D, q0, 3 * d, pk, D, scores_.data(), width);
    parallel_for(rows, [&](int r) {  // softmax over the prompt and the row's own tokens
      float* srow = scores_.data() + sz(static_cast<long long>(r) * width);
      const float* qh = q0 + sz(static_cast<long long>(r) * 3 * d);
      const float* gk =
          gk_.data() + sz((((static_cast<long long>(layer) * batch_ + r) * H + hh) * max_new_) * D);
      for (int t = 0; t < ng; ++t)
        srow[np + t] = dot(qh, gk + sz(static_cast<long long>(t) * D), D);
      float mx = -1e30f;
      for (int t = 0; t < width; ++t) mx = std::max(mx, srow[t] *= scale);
      for (int t = 0; t < width; ++t) srow[t] -= mx;
      exp_inplace(srow, width);
      float sum = 0.0f;
      for (int t = 0; t < width; ++t) sum += srow[t];
      const float inv = 1.0f / sum;
      for (int t = 0; t < width; ++t) srow[t] *= inv;
    });
    float* o0 = att_.data() + hh * D;
    gemm(false, rows, D, np, scores_.data(), width, pv, D, o0, d);
    if (ng > 0)
      parallel_for(rows, [&](int r) {  // the row's own tokens' values
        const float* srow = scores_.data() + sz(static_cast<long long>(r) * width) + np;
        float* o = o0 + sz(static_cast<long long>(r) * d);
        const float* gv =
            gv_.data() +
            sz((((static_cast<long long>(layer) * batch_ + r) * H + hh) * max_new_) * D);
        for (int t = 0; t < ng; ++t) {
          const float p = srow[t];
          const float* vt = gv + sz(static_cast<long long>(t) * D);
          for (int i = 0; i < D; ++i) o[i] += p * vt[i];
        }
      });
  }
  matmul_t(att_.data(), Lw.out.data(), h_.data(), rows, d, d);
  for (long long i = 0; i < static_cast<long long>(rows) * d; ++i) x[sz(i)] += h_[sz(i)];
  for (int r = 0; r < rows; ++r)
    rmsnorm(x + sz(static_cast<long long>(r) * d), Lw.n2.data(),
            h_.data() + sz(static_cast<long long>(r) * d), d);
  matmul_t(h_.data(), Lw.gate.data(), ff1_.data(), rows, w_->cfg.d_ff, d);
  matmul_t(h_.data(), Lw.up.data(), ff2_.data(), rows, w_->cfg.d_ff, d);
  // SiLU(gate) * up, with the exponentials vectorised.
  const long long nff = static_cast<long long>(rows) * w_->cfg.d_ff;
  for (long long i = 0; i < nff; ++i) silu_[sz(i)] = -ff1_[sz(i)];
  exp_inplace(silu_.data(), static_cast<int>(nff));
  for (long long i = 0; i < nff; ++i)
    ff1_[sz(i)] = ff1_[sz(i)] / (1.0f + silu_[sz(i)]) * ff2_[sz(i)];
  matmul_t(ff1_.data(), Lw.down.data(), h_.data(), rows, d, w_->cfg.d_ff);
  for (long long i = 0; i < static_cast<long long>(rows) * d; ++i) x[sz(i)] += h_[sz(i)];
}

void Model::logits_from(const float* x, int rows, float* logits) {
  const int d = w_->cfg.d_model;
  for (int r = 0; r < rows; ++r)
    rmsnorm(x + sz(static_cast<long long>(r) * d), w_->norm.data(),
            h_.data() + sz(static_cast<long long>(r) * d), d);
  matmul_t(h_.data(), w_->embed.data(), logits, rows, w_->cfg.vocab, d);
}

void Model::prefill(std::span<const int> prompt, std::span<float> logits) {
  if (static_cast<int>(prompt.size()) > max_prompt_ || prompt.empty())
    throw std::runtime_error("prompt does not fit");
  const int d = w_->cfg.d_model;
  prompt_len_ = 0;
  generated_ = 0;
  for (std::size_t t = 0; t < prompt.size(); ++t) {
    std::copy_n(w_->embed.data() + sz(static_cast<long long>(prompt[t]) * d), d, x_.data());
    for (int l = 0; l < w_->cfg.n_layers; ++l) block(l, x_.data(), 1, static_cast<int>(t), true);
  }
  prompt_len_ = static_cast<int>(prompt.size());
  logits_from(x_.data(), 1, logits.data());
}

void Model::step(std::span<const int> tokens, std::span<float> logits) {
  const int rows = static_cast<int>(tokens.size());
  if (rows > batch_ || generated_ >= max_new_)
    throw std::runtime_error("decoding buffers too small");
  const int d = w_->cfg.d_model;
  for (int r = 0; r < rows; ++r)
    std::copy_n(w_->embed.data() + sz(static_cast<long long>(tokens[sz(r)]) * d), d,
                x_.data() + sz(static_cast<long long>(r) * d));
  const int pos = prompt_len_ + generated_;
  for (int l = 0; l < w_->cfg.n_layers; ++l) block(l, x_.data(), rows, pos, false);
  ++generated_;
  logits_from(x_.data(), rows, logits.data());
}

void Model::forward(std::span<const int> tokens, std::vector<float>& logits) {
  const int T = static_cast<int>(tokens.size());
  reserve(1, T, 1);
  logits.assign(sz(static_cast<long long>(T) * w_->cfg.vocab), 0.0f);
  const int d = w_->cfg.d_model;
  for (int t = 0; t < T; ++t) {
    std::copy_n(w_->embed.data() + sz(static_cast<long long>(tokens[sz(t)]) * d), d, x_.data());
    for (int l = 0; l < w_->cfg.n_layers; ++l) block(l, x_.data(), 1, t, true);
    logits_from(x_.data(), 1, logits.data() + sz(static_cast<long long>(t) * w_->cfg.vocab));
  }
}

}  // namespace chordgen::gen
