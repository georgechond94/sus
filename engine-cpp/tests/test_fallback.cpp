#include <filesystem>
#include <fstream>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include "device/fallback.hpp"
#include "tests/temp_dir.hpp"

using namespace chordgen;

namespace {
device::MarkovFallback tiny() {
  return device::MarkovFallback::load(std::string(CHORDGEN_GOLDEN_DIR) + "/markov_tiny.json");
}
}  // namespace

TEST_CASE("fallback generates the requested length without immediate repeats", "[fallback]") {
  const auto m = tiny();
  for (std::uint64_t s = 0; s < 50; ++s) {
    const auto p = m.generate(8, Mode::Major, false, s);
    REQUIRE(p.size() == 8);
    for (std::size_t i = 1; i < p.size(); ++i) CHECK_FALSE(p[i].harmony_equals(p[i - 1]));
  }
}

TEST_CASE("fallback is deterministic per seed", "[fallback]") {
  const auto m = tiny();
  CHECK(m.generate(6, Mode::Major, true, 9) == m.generate(6, Mode::Major, true, 9));
}

TEST_CASE("fallback uses the style/complexity cell when one exists", "[fallback]") {
  const auto m = tiny();
  for (std::uint64_t s = 0; s < 20; ++s) {
    const auto p = m.generate(4, Mode::Major, false, s, {}, {}, "jazz", 5);
    CHECK(p[0].quality() == Quality::Min7);  // the cell only starts on ii7
    CHECK(p[1].quality() == Quality::Dom7);
  }
  // Unknown cell: falls back to the mode table, which never starts on ii7.
  for (std::uint64_t s = 0; s < 20; ++s)
    CHECK(m.generate(4, Mode::Major, false, s, {}, {}, "pop", 1)[0].quality() != Quality::Min7);
}

TEST_CASE("fallback keeps locked chords and falls back to major for missing modes", "[fallback]") {
  const auto m = tiny();
  const auto first = m.generate(4, Mode::Major, false, 1);
  const std::array<bool, 4> locked = {false, true, false, true};
  for (std::uint64_t s = 0; s < 20; ++s) {
    const auto p = m.generate(4, Mode::Mixolydian, false, 100 + s, first, locked);
    CHECK(p[1].harmony_equals(first[1]));
    CHECK(p[3].harmony_equals(first[3]));
  }
}

TEST_CASE("fallback by_root: the likeliest chord on each root after the history", "[fallback]") {
  const auto m =
      device::MarkovFallback::load(std::string(CHORDGEN_GOLDEN_DIR) + "/markov_tiny.json");
  const auto dm7 = Chord::make(2, Quality::Min7), g7 = Chord::make(7, Quality::Dom7);
  // No history: the start row (C, Am), else the scale's triads, major off the scale.
  const auto start = m.by_root(Mode::Major, {});
  REQUIRE(start.size() == 12);
  for (int d = 0; d < 12; ++d) CHECK(start[static_cast<std::size_t>(d)].degree() == d);
  CHECK(start[0] == Chord::make(0, Quality::Maj));
  CHECK(start[9] == Chord::make(9, Quality::Min));
  CHECK(start[2] == Chord::make(2, Quality::Min));
  CHECK(start[7] == Chord::make(7, Quality::Maj));
  CHECK(start[11] == Chord::make(11, Quality::Dim));
  CHECK(start[1] == Chord::make(1, Quality::Maj));
  CHECK(start[10] == Chord::make(10, Quality::Maj));
  // After Dm7 the row leads to G7; after Dm7 G7 (order 2) to C.
  const std::vector<Chord> h1 = {dm7};
  CHECK(m.by_root(Mode::Major, h1)[7] == g7);
  const std::vector<Chord> h2 = {dm7, g7};
  CHECK(m.by_root(Mode::Major, h2)[0] == Chord::make(0, Quality::Maj));
  // The style and complexity cell first: jazz at 5 starts on Dm7.
  CHECK(m.by_root(Mode::Major, {}, "jazz", 5)[2] == dm7);
  CHECK(m.by_root(Mode::Major, {})[2] != dm7);
  // A slash chord in the history still counts; the result is always in root position.
  const std::vector<Chord> h3 = {Chord::make(2, Quality::Min7, {}, 5)};
  for (const auto& c : m.by_root(Mode::Major, h3)) CHECK_FALSE(c.bass().has_value());
}

TEST_CASE("fallback by_root: the row after the history comes before the start row", "[fallback]") {
  // C starts most often, Am next; after C comes A major. On A: A after C, Am from nothing.
  const auto path = chordgen::test::temp_dir() / "by_root_test.json";
  {
    std::ofstream f(path);
    f << R"({"format": "chordgen-markov", "version": 2, "eos": 1,
      "states": ["<s>", "</s>", "<unk>", "0,maj,,", "9,min,,", "9,maj,,"],
      "tables": {"major": {"start": [[3, 0.6], [4, 0.4]], "next": {"3": [[5, 1.0]]}}},
      "order2": {"major": {}, "minor": {}}, "cells": {}})";
  }
  const auto m = device::MarkovFallback::load(path);
  std::filesystem::remove(path);
  CHECK(m.by_root(Mode::Major, {})[9] == Chord::make(9, Quality::Min));
  const std::vector<Chord> after_c = {Chord::make(0, Quality::Maj)};
  CHECK(m.by_root(Mode::Major, after_c)[9] == Chord::make(9, Quality::Maj));
}

TEST_CASE("fallback next: the likeliest next chords, then the starting ones", "[fallback]") {
  const auto m =
      device::MarkovFallback::load(std::string(CHORDGEN_GOLDEN_DIR) + "/markov_tiny.json");
  const auto c = Chord::make(0, Quality::Maj), f = Chord::make(5, Quality::Maj),
             g = Chord::make(7, Quality::Maj), am = Chord::make(9, Quality::Min);
  // After F: G (0.6) then C (0.4); then the start row's Am (C is already in).
  const std::vector<Chord> after_f = {f};
  CHECK(m.next(Mode::Major, after_f, 3) == std::vector<Chord>{g, c, am});
  CHECK(m.next(Mode::Major, after_f, 1) == std::vector<Chord>{g});
  // Nothing played: the starting chords.
  CHECK(m.next(Mode::Major, {}, 4) == std::vector<Chord>{c, am});
}
