#include <catch2/catch_test_macros.hpp>

#include "core/json.hpp"
#include "core/tokenizer.hpp"
#include "golden.hpp"

using namespace chordgen;

namespace {

Vocab vocab_from_names(const nlohmann::json& names) {
  std::vector<ExtensionSet> combos;
  for (const auto& n : names) combos.push_back(parse_ext_combo(n.get<std::string>()));
  return Vocab(combos);
}

Controls controls_from_json(const nlohmann::json& j) {
  Controls c;
  if (!j.at("style").is_null())
    c.style = style_from_string(j.at("style").get<std::string>()).value();
  if (!j.at("complexity").is_null()) c.complexity = j.at("complexity").get<int>();
  if (!j.at("mode").is_null()) c.mode = mode_from_string(j.at("mode").get<std::string>()).value();
  if (!j.at("length").is_null()) c.length = j.at("length").get<int>();
  if (!j.at("harmonic_rhythm").is_null())
    c.harmonic_rhythm =
        harmonic_rhythm_from_string(j.at("harmonic_rhythm").get<std::string>()).value();
  if (!j.at("loop").is_null()) c.loop = j.at("loop").get<bool>();
  return c;
}

std::vector<std::string> strings(const nlohmann::json& j) {
  return j.get<std::vector<std::string>>();
}

}  // namespace

TEST_CASE("golden tokens: fixed layout and EXT order", "[tokenizer][golden]") {
  const auto g = test::load_golden("tokens.json");
  const Vocab v = vocab_from_names(g.at("extension_combos"));
  CHECK(fixed_tokens().size() == g.at("num_fixed_tokens").get<std::size_t>());
  for (const auto& [token, id] : g.at("fixed_ids").items()) {
    INFO(token);
    CHECK(v.id(token) == id.get<int>());
  }
  const std::vector<std::string> ext(v.tokens().begin() + tok::kNumFixedTokens, v.tokens().end());
  CHECK(ext == strings(g.at("expected_ext_order")));
}

TEST_CASE("golden tokens: duration quantisation", "[tokenizer][golden]") {
  const auto g = test::load_golden("tokens.json");
  for (const auto& pair : g.at("durations")) {
    INFO(pair.dump());
    CHECK(quantize_duration(pair[0].get<int>()) == pair[1].get<int>());
  }
  for (int d = 1; d < 10000; ++d) REQUIRE(quantize_duration(d) <= quantize_duration(d + 1));
}

TEST_CASE("golden tokens: chords", "[tokenizer][golden]") {
  const auto g = test::load_golden("tokens.json");
  const Vocab v = vocab_from_names(g.at("extension_combos"));
  for (const auto& c : g.at("chords")) {
    INFO(c.dump());
    const Chord chord = chord_from_json(c.at("chord"));
    CHECK(to_strings(v, chord_ids(v, chord, c.at("with_duration").get<bool>())) ==
          strings(c.at("tokens")));
  }
}

TEST_CASE("golden tokens: sequences encode and round-trip", "[tokenizer][golden]") {
  const auto g = test::load_golden("tokens.json");
  const Vocab v = vocab_from_names(g.at("extension_combos"));
  for (const auto& s : g.at("sequences")) {
    INFO(s.dump());
    const Controls controls = controls_from_json(s.at("controls"));
    const bool with_dur = s.at("with_durations").get<bool>();
    std::vector<Chord> chords;
    for (const auto& c : s.at("chords")) chords.push_back(chord_from_json(c));
    const auto ids = encode(v, controls, chords, with_dur);
    CHECK(to_strings(v, ids) == strings(s.at("tokens")));
    const Decoded d = decode(v, ids);
    CHECK(d.controls == controls);
    REQUIRE(d.chords.size() == chords.size());
    for (std::size_t i = 0; i < chords.size(); ++i)
      CHECK(d.chords[i] == (with_dur ? chords[i] : chords[i].with_duration(std::nullopt)));
  }
}

TEST_CASE("golden tokens: decode accepts and rejects", "[tokenizer][golden]") {
  const auto g = test::load_golden("tokens.json");
  const Vocab v = vocab_from_names(g.at("extension_combos"));
  for (const auto& c : g.at("decode_ok")) {
    INFO(c.at("note"));
    const auto tokens = strings(c.at("tokens"));
    const Decoded d = decode(v, to_ids(v, tokens));
    CHECK(d.controls == controls_from_json(c.at("controls")));
    nlohmann::json got = nlohmann::json::array();
    for (const auto& ch : d.chords) got.push_back(chord_to_json(ch));
    CHECK(got == c.at("chords"));
  }
  for (const auto& c : g.at("decode_error")) {
    INFO(c.at("note"));
    const auto tokens = strings(c.at("tokens"));
    // An unknown token string fails at lookup; everything else fails in decode.
    CHECK_THROWS_AS(decode(v, to_ids(v, tokens)), TokenizeError);
  }
}

TEST_CASE("random golden: vocab hash and chord ids match Python", "[tokenizer][golden]") {
  const auto g = test::load_golden("random.json");
  const Vocab v = Vocab::from_json(g.at("vocab"));  // verifies tokens and hash
  CHECK(v.hash() == g.at("vocab").at("hash").get<std::string>());
  CHECK(v.to_json() == g.at("vocab"));
  for (const auto& c : g.at("cases")) {
    INFO(c.dump());
    const Chord chord = chord_from_json(c.at("input"));
    const auto ids = chord_ids(v, chord, chord.duration().has_value());
    REQUIRE(ids == c.at("ids").get<std::vector<int>>());
    REQUIRE(to_strings(v, ids) == strings(c.at("tokens")));
    REQUIRE(decode_chord(v, ids).harmony_equals(chord) ==
            (ids[2] != tok::kExtRare || chord.extensions().empty()));
  }
}

TEST_CASE("a tampered vocab file is refused", "[tokenizer]") {
  const auto g = test::load_golden("random.json");
  auto j = g.at("vocab");
  j["tokens"].back() = "EXT_9+13";
  CHECK_THROWS_AS(Vocab::from_json(j), TokenizeError);
  auto k = g.at("vocab");
  k["hash"] = std::string(64, '0');
  CHECK_THROWS_AS(Vocab::from_json(k), TokenizeError);
}
