// Checks the C++ forward pass against PyTorch on an exported model (spec M3: logits within
// 1e-4). Usage: chordgen_model_parity <weights.bin> <parity.json>   (ml.model.export --parity)
#include <cmath>
#include <cstdio>
#include <fstream>
#include <vector>

#include <nlohmann/json.hpp>

#include "generator/model.hpp"

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: %s <weights.bin> <parity.json>\n", argv[0]);
    return 2;
  }
  auto model = chordgen::gen::Model::load(argv[1]);
  std::ifstream in(argv[2]);
  const auto j = nlohmann::json::parse(in);
  double worst = 0.0;
  std::size_t positions = 0;
  int argmax_mismatch = 0;
  for (const auto& c : j["cases"]) {
    const auto tokens = c["tokens"].get<std::vector<int>>();
    std::vector<float> logits;
    model->forward(tokens, logits);
    const auto& ref = c["logits"];
    const std::size_t vocab = ref[0].size();
    for (std::size_t t = 0; t < tokens.size(); ++t) {
      std::size_t best_ref = 0, best_cpp = 0;
      for (std::size_t v = 0; v < vocab; ++v) {
        const double r = ref[t][v].get<double>();
        const double x = logits[t * vocab + v];
        worst = std::max(worst, std::abs(r - x));
        if (r > ref[t][best_ref].get<double>()) best_ref = v;
        if (x > logits[t * vocab + best_cpp]) best_cpp = v;
      }
      argmax_mismatch += best_ref != best_cpp ? 1 : 0;
      ++positions;
    }
  }
  std::printf("%zu positions: max |logit diff| %.3g, argmax mismatches %d\n", positions, worst,
              argmax_mismatch);
  return worst < 1e-4 ? 0 : 1;
}
