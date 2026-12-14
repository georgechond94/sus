#include <cmath>
#include <fstream>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "generator/model.hpp"
#include "golden.hpp"

using namespace chordgen;

namespace {
const std::string kTiny = std::string(CHORDGEN_GOLDEN_DIR) + "/tiny_model.bin";

float max_abs_diff(const float* a, const std::vector<float>& b) {
  float m = 0.0f;
  for (std::size_t i = 0; i < b.size(); ++i) m = std::max(m, std::abs(a[i] - b[i]));
  return m;
}
}  // namespace

TEST_CASE("C++ forward pass matches PyTorch logits within 1e-4", "[model]") {
  auto model = gen::Model::load(kTiny);
  const auto& cfg = model->config();
  REQUIRE(cfg.n_layers == 2);
  REQUIRE(cfg.vocab == 40);
  const auto golden = test::load_golden("tiny_model_logits.json");
  for (const auto& c : golden.at("cases")) {
    const auto tokens = c.at("tokens").get<std::vector<int>>();
    std::vector<float> logits;
    model->forward(tokens, logits);
    const auto T = tokens.size();
    const auto last = c.at("last_logits").get<std::vector<float>>();
    INFO("length " << T);
    CHECK(max_abs_diff(logits.data() + (T - 1) * 40, last) < 1e-4f);
    const auto row3 = c.at("all_logits_row3").get<std::vector<float>>();
    CHECK(max_abs_diff(logits.data() + std::min<std::size_t>(3, T - 1) * 40, row3) < 1e-4f);
  }
}

TEST_CASE("batched decoding with a shared prompt equals full forwards", "[model]") {
  auto model = gen::Model::load(kTiny);
  const std::vector<int> prompt = {1, 5, 9, 3, 7};
  const std::vector<std::vector<int>> continuations = {{2, 4, 6, 8}, {11, 4, 30, 8}};
  model->reserve(2, 8, 8);
  std::vector<float> plog(40), step(2 * 40);
  model->prefill(prompt, plog);
  // The prompt's last logits equal the full forward's.
  {
    auto ref = gen::Model::load(kTiny);
    std::vector<float> full;
    ref->forward(prompt, full);
    std::vector<float> last(full.end() - 40, full.end());
    CHECK(max_abs_diff(plog.data(), last) < 1e-5f);
  }
  for (std::size_t t = 0; t < 4; ++t) {
    model->step(std::vector<int>{continuations[0][t], continuations[1][t]}, step);
    for (std::size_t row = 0; row < 2; ++row) {
      std::vector<int> seq = prompt;
      seq.insert(seq.end(), continuations[row].begin(),
                 continuations[row].begin() + static_cast<long>(t) + 1);
      auto ref = gen::Model::load(kTiny);
      std::vector<float> full;
      ref->forward(seq, full);
      std::vector<float> last(full.end() - 40, full.end());
      INFO("step " << t << " row " << row);
      CHECK(max_abs_diff(step.data() + row * 40, last) < 1e-4f);
    }
  }
}

TEST_CASE("a wide batch (the parallel attention path) equals full forwards row by row", "[model]") {
  // 12 rows: at least 8, so the per-row attention runs across cores on macOS. Each row has
  // its own continuation, so a row reading another row's cache or scores shows up.
  constexpr std::size_t kRows = 12, kSteps = 6, V = 40;
  auto model = gen::Model::load(kTiny);
  const std::vector<int> prompt = {3, 17, 22, 8, 1, 30, 12};
  std::vector<std::vector<int>> cont(kRows);
  for (std::size_t r = 0; r < kRows; ++r)
    for (std::size_t t = 0; t < kSteps; ++t)
      cont[r].push_back(static_cast<int>((r * 7 + t * 13 + r * t) % V));
  model->reserve(static_cast<int>(kRows), 8, 8);
  std::vector<float> plog(V), step(kRows * V);
  model->prefill(prompt, plog);
  auto ref = gen::Model::load(kTiny);
  for (std::size_t t = 0; t < kSteps; ++t) {
    std::vector<int> next;
    for (std::size_t r = 0; r < kRows; ++r) next.push_back(cont[r][t]);
    model->step(next, step);
    for (std::size_t r = 0; r < kRows; ++r) {
      std::vector<int> seq = prompt;
      seq.insert(seq.end(), cont[r].begin(), cont[r].begin() + static_cast<long>(t) + 1);
      std::vector<float> full;
      ref->forward(seq, full);
      std::vector<float> last(full.end() - static_cast<long>(V), full.end());
      INFO("step " << t << " row " << r);
      CHECK(max_abs_diff(step.data() + r * V, last) < 1e-4f);
    }
  }
}

TEST_CASE("malformed weight files are rejected", "[model]") {
  const std::string bad =
      std::string(CHORDGEN_GOLDEN_DIR) + "/../../engine-cpp/build/bad_weights.bin";
  {
    std::ofstream out(bad, std::ios::binary);
    out << "NOPE";
  }
  CHECK_THROWS(gen::Model::load(bad));
  {
    std::ifstream in(kTiny, std::ios::binary);
    std::vector<char> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::ofstream out(bad, std::ios::binary);
    out.write(data.data(), static_cast<std::streamsize>(data.size() / 2));  // truncated
  }
  CHECK_THROWS(gen::Model::load(bad));
}
