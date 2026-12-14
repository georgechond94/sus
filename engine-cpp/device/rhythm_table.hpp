// Harmonic-rhythm patterns from the timed data (ml/data/rhythm_patterns.py), for the Markov
// fallback, which cannot choose chord lengths itself (ADR 0010).
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace chordgen::device {

class RhythmTable {
 public:
  static RhythmTable load(const std::filesystem::path& json);
  // Lengths (sixteenths) for n chords filling one of `bar_choices` bars, picked in
  // proportion to how often each pattern occurs; the style's own counts when it has them.
  // Empty when the data has no pattern for any of the choices.
  std::optional<std::vector<int>> sample(int n, std::span<const int> bar_choices,
                                         std::uint64_t seed, std::string_view style = {}) const;

 private:
  struct Entry {
    std::vector<int> lengths;
    double count;
  };
  std::unordered_map<std::string, std::vector<Entry>> patterns_;
};

}  // namespace chordgen::device
