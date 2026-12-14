// Reranker features and corpus lookups; C++ twins of ml/model/controls.py, ml/data/labels.py
// and ml/model/index.py, pinned by tests/golden/features.json.
#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <unordered_set>
#include <vector>

#include "core/chord.hpp"

namespace chordgen::gen {

double chord_complexity(const Chord& c, Mode mode);
double window_complexity(std::span<const Chord> chords, Mode mode);
bool loops(std::span<const Chord> chords);
// Shortest cycle the progression repeats exactly (harmony only), or its length if none.
int cycle_period(std::span<const Chord> chords);
double tension(const Chord& c, Mode mode);
double tension_arc(std::span<const Chord> chords, Mode mode);
double variety(std::span<const Chord> chords);
// Jaccard similarity of the chord-bigram sets.
double bigram_similarity(std::span<const Chord> a, std::span<const Chord> b);

// "deg,qual,ext+ext,bass," per chord joined by ';' (the Python codec without durations).
std::string harmony_key(std::span<const Chord> chords);
std::uint64_t fnv1a64(std::string_view data);
// Hashes of every 6-chord run (FNV-1a of the chords' keys joined by '|').
std::vector<std::uint64_t> run_hashes(std::span<const Chord> chords, int n = 6);

class BloomFilter {
 public:
  static BloomFilter load(const std::filesystem::path& path);
  bool contains(std::uint64_t h) const;
  bool empty() const { return bits_.empty(); }

 private:
  std::uint64_t m_ = 0;
  std::uint32_t k_ = 0;
  std::vector<std::uint8_t> bits_;
};

class CorpusIndex {
 public:
  static CorpusIndex load(const std::filesystem::path& bloom, const std::filesystem::path& cliches);
  bool memorised(std::span<const Chord> chords) const;
  bool cliche(std::span<const Chord> chords) const;

 private:
  BloomFilter bloom_;
  std::unordered_set<std::string> cliches_;
};

}  // namespace chordgen::gen
