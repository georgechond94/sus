#include <catch2/catch_test_macros.hpp>

#include "core/chord.hpp"
#include "core/format.hpp"
#include "core/json.hpp"
#include "golden.hpp"

using chordgen::Chord;
using chordgen::ChordError;
using chordgen::Extension;
using chordgen::ExtensionSet;
using chordgen::Quality;

TEST_CASE("golden chords: canonical form, symbol and Roman numeral", "[chord][golden]") {
  const auto golden = chordgen::test::load_golden("chords.json");
  for (const auto& c : golden.at("cases")) {
    INFO("case: " << c.dump());
    const Chord chord = chordgen::chord_from_json(c.at("input"));
    const auto key = chordgen::key_from_json(c.at("key"));
    CHECK(chordgen::chord_to_json(chord) == c.at("canonical"));
    CHECK(chordgen::chord_symbol(chord, key) == c.at("symbol").get<std::string>());
    CHECK(chordgen::roman_numeral(chord, key) == c.at("roman").get<std::string>());
  }
}

TEST_CASE("golden chords: invalid inputs are rejected", "[chord][golden]") {
  const auto golden = chordgen::test::load_golden("chords.json");
  for (const auto& c : golden.at("invalid")) {
    INFO("case: " << c.at("note"));
    CHECK_THROWS_AS(chordgen::chord_from_json(c.at("input")), ChordError);
  }
}

TEST_CASE("random golden: C++ agrees with Python on every field", "[chord][golden]") {
  const auto golden = chordgen::test::load_golden("random.json");
  REQUIRE(golden.at("cases").size() == 1000);
  for (const auto& c : golden.at("cases")) {
    INFO("case: " << c.dump());
    const Chord chord = chordgen::chord_from_json(c.at("input"));
    const auto key = chordgen::key_from_json(c.at("key"));
    REQUIRE(chordgen::chord_to_json(chord) == c.at("canonical"));
    REQUIRE(chordgen::chord_symbol(chord, key) == c.at("symbol").get<std::string>());
    REQUIRE(chordgen::roman_numeral(chord, key) == c.at("roman").get<std::string>());
  }
}

TEST_CASE("JSON booleans are not degrees", "[chord]") {
  const auto j = nlohmann::json::parse(R"({"degree": true, "quality": "maj"})");
  CHECK_THROWS_AS(chordgen::chord_from_json(j), ChordError);
}

TEST_CASE("canonicalisation is idempotent over every quality and extension subset", "[chord]") {
  for (int q = 0; q < chordgen::kNumQualities; ++q) {
    for (unsigned bits = 0; bits < (1u << chordgen::kNumExtensions); ++bits) {
      ExtensionSet exts;
      for (int e = 0; e < chordgen::kNumExtensions; ++e)
        if (bits & (1u << e)) exts.insert(static_cast<Extension>(e));
      const Chord a = Chord::make(3, static_cast<Quality>(q), exts, 3, 8);
      const Chord b = Chord::make(a.degree(), a.quality(), a.extensions(), a.bass(), a.duration());
      REQUIRE(a == b);
      REQUIRE_FALSE(a.bass().has_value());
      if (a.quality() == Quality::Power) REQUIRE(a.extensions().empty());
    }
  }
}

TEST_CASE("harmony equality ignores duration", "[chord]") {
  const Chord a = Chord::make(2, Quality::Min7, {}, std::nullopt, 8);
  CHECK(a.harmony_equals(a.with_duration(16)));
  CHECK_FALSE(a == a.with_duration(16));
}
