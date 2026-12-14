#include <cmath>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "core/json.hpp"
#include "generator/features.hpp"
#include "golden.hpp"

using namespace chordgen;

TEST_CASE("reranker features match Python on 300 random progressions", "[features][golden]") {
  const auto g = test::load_golden("features.json");
  for (const auto& c : g.at("cases")) {
    std::vector<Chord> chords;
    for (const auto& j : c.at("chords")) chords.push_back(chord_from_json(j));
    const Mode mode = mode_from_string(c.at("mode").get<std::string>()).value();
    INFO(c.at("harmony_key").get<std::string>());
    CHECK(std::abs(gen::window_complexity(chords, mode) - c.at("complexity").get<double>()) < 1e-9);
    CHECK(gen::loops(chords) == c.at("loops").get<bool>());
    CHECK(gen::cycle_period(chords) == c.at("cycle_period").get<int>());
    CHECK(std::abs(gen::tension_arc(chords, mode) - c.at("tension_arc").get<double>()) < 1e-9);
    CHECK(std::abs(gen::variety(chords) - c.at("variety").get<double>()) < 1e-9);
    std::vector<Chord> reversed(chords.rbegin(), chords.rend());
    CHECK(std::abs(gen::bigram_similarity(chords, reversed) -
                   c.at("similarity_to_reversed").get<double>()) < 1e-9);
    CHECK(gen::harmony_key(chords) == c.at("harmony_key").get<std::string>());
    const auto runs = gen::run_hashes(chords);
    const auto expected = c.at("runs").get<std::vector<std::string>>();
    REQUIRE(runs.size() == expected.size());
    for (std::size_t i = 0; i < runs.size(); ++i) CHECK(std::to_string(runs[i]) == expected[i]);
  }
}
