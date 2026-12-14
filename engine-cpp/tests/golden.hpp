// Loads the shared golden fixtures in tests/golden/.
#pragma once

#include <fstream>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>

namespace chordgen::test {

inline nlohmann::json load_golden(const std::string& name) {
  const std::string path = std::string(CHORDGEN_GOLDEN_DIR) + "/" + name;
  std::ifstream in(path, std::ios::binary);
  if (!in) throw std::runtime_error("cannot open golden file " + path);
  return nlohmann::json::parse(in);
}

}  // namespace chordgen::test
