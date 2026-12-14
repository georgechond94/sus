#include "device/rhythm_table.hpp"

#include <fstream>
#include <stdexcept>

#include <nlohmann/json.hpp>

namespace chordgen::device {

RhythmTable RhythmTable::load(const std::filesystem::path& path) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("cannot open " + path.string());
  const auto j = nlohmann::json::parse(in);
  if (j.value("format", "") != "chordgen-rhythm")
    throw std::runtime_error("not a chordgen rhythm table");
  RhythmTable t;
  for (const auto& [key, list] : j.at("patterns").items()) {
    auto& dst = t.patterns_[key];
    for (const auto& e : list)
      dst.push_back({e.at(0).get<std::vector<int>>(), e.at(1).get<double>()});
  }
  return t;
}

std::optional<std::vector<int>> RhythmTable::sample(int n, std::span<const int> bar_choices,
                                                    std::uint64_t seed,
                                                    std::string_view style) const {
  std::vector<const Entry*> pool;
  double total = 0;
  for (int bars : bar_choices) {
    const std::string key = std::to_string(n) + "|" + std::to_string(bars);
    auto it = style.empty() ? patterns_.end() : patterns_.find(std::string(style) + "|" + key);
    if (it == patterns_.end()) it = patterns_.find(key);
    if (it == patterns_.end()) continue;
    for (const auto& e : it->second) {
      pool.push_back(&e);
      total += e.count;
    }
  }
  if (pool.empty() || total <= 0) return std::nullopt;
  std::uint64_t z = seed + 0x9E3779B97F4A7C15ull;  // splitmix64
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  z ^= z >> 31;
  double u = static_cast<double>(z >> 11) * 0x1.0p-53 * total;
  for (const Entry* e : pool) {
    if ((u -= e->count) < 0) return e->lengths;
  }
  return pool.back()->lengths;
}

}  // namespace chordgen::device
