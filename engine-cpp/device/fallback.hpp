// Markov fallback generator, used when the transformer cannot be loaded (spec: "If the model
// fails to load, fall back to the Markov table and show a warning in the UI").
#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "core/chord.hpp"

namespace chordgen::device {

class MarkovFallback {
 public:
  static MarkovFallback load(const std::filesystem::path& markov_json);
  // A progression of `n` chords; with `loop`, prefers endings that lead back to the first
  // chord (rejection sampling, up to 50 tries). `locked` chords from `current` are kept.
  // `style` is a data style name ("jazz", ...) or empty; `complexity` a bucket 1..5 or 0.
  // Rows are looked up per (style, complexity, mode) cell, then order 2, then order 1.
  std::vector<Chord> generate(int n, Mode mode, bool loop, std::uint64_t seed,
                              std::span<const Chord> current = {},
                              std::span<const bool> locked = {}, std::string_view style = {},
                              int complexity = 0) const;
  // Any-key mode: for each degree, the likeliest chord on that root after `history` (the most
  // specific row that has one, as in generate), else the likeliest one to start with, else
  // the scale's triad on it (a major triad off the scale). Root position.
  std::vector<Chord> by_root(Mode mode, std::span<const Chord> history, std::string_view style = {},
                             int complexity = 0) const;
  // Follow mode: the `k` likeliest next chords after `history` (the most specific row, then the
  // starting chords), best first, in root position, without repeats.
  std::vector<Chord> next(Mode mode, std::span<const Chord> history, int k,
                          std::string_view style = {}, int complexity = 0) const;
  bool empty() const { return states_.empty(); }

 private:
  struct Table {
    std::vector<std::pair<int, float>> start;
    std::unordered_map<int, std::vector<std::pair<int, float>>> next;
  };
  using Row = std::vector<std::pair<int, float>>;
  const Table& table(Mode m) const;
  const Table* cell(std::string_view style, int complexity, Mode mode) const;
  // The most specific row for the chord after `prev2, prev` (-1: none; prev -1 = the start).
  const Row& row_for(Mode mode, const Table* cell, int prev2, int prev) const;
  int index_of(const Chord& c) const;  // -1: not a state
  std::vector<Chord> states_;
  std::vector<bool> valid_;
  std::unordered_map<int, Table> tables_;                               // by Mode
  std::unordered_map<std::string, Table> cells_;                        // "style|cplx|mode"
  std::unordered_map<std::uint64_t, Row> order2_major_, order2_minor_;  // (a << 32) | b
  int eos_ = 1;
};

}  // namespace chordgen::device
