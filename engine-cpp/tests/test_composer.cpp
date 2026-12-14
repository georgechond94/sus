#include <algorithm>
#include <fstream>
#include <set>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include "generator/composer.hpp"

#include <nlohmann/json.hpp>

using namespace chordgen;

namespace {
std::unique_ptr<gen::Composer> tiny() {
  return gen::Composer::load(std::string(CHORDGEN_GOLDEN_DIR) + "/tiny_export");
}
}  // namespace

TEST_CASE("composer returns well-formed progressions of the requested length", "[composer]") {
  auto c = tiny();
  for (int n : {1, 2, 4, 8, 12, 16}) {
    gen::Request r;
    r.length = n;
    r.seed = static_cast<std::uint64_t>(n);
    r.complexity = 3.0;
    const auto res = c->compose(r);
    INFO("length " << n);
    REQUIRE(static_cast<int>(res.best.chords.size()) == n);
    REQUIRE(res.best.chord_logprobs.size() == static_cast<std::size_t>(n));
    for (const auto& ch : res.best.chords)
      CHECK(ch.quality() != Quality::Power);  // never generated
    CHECK(res.alternatives.size() <= 3);
  }
}

TEST_CASE("same seed, same result; different seed, different result", "[composer]") {
  auto a = tiny();
  auto b = tiny();
  gen::Request r;
  r.length = 8;
  r.seed = 42;
  r.surprise = 0.5;
  r.loop = true;
  const auto x = a->compose(r), y = b->compose(r);
  CHECK(x.best.chords == y.best.chords);
  r.seed = 43;
  const auto z = b->compose(r);
  CHECK(z.best.chords != x.best.chords);
}

TEST_CASE("locked chords are kept exactly when re-rolling", "[composer]") {
  auto c = tiny();
  gen::Request r;
  r.length = 6;
  r.seed = 7;
  const auto first = c->compose(r);
  r.chords = first.best.chords;
  r.locked = {true, false, false, true, false, true};
  for (std::uint64_t s = 0; s < 10; ++s) {
    r.seed = 100 + s;
    const auto res = c->compose(r);
    REQUIRE(res.best.chords.size() == 6);
    for (std::size_t i = 0; i < 6; ++i)
      if (r.locked[i]) CHECK(res.best.chords[i].harmony_equals(first.best.chords[i]));
    for (const auto& alt : res.alternatives)
      for (std::size_t i = 0; i < 6; ++i)
        if (r.locked[i]) CHECK(alt.chords[i].harmony_equals(first.best.chords[i]));
  }
}

TEST_CASE("twist budget and positions follow the surprise slider", "[composer]") {
  CHECK(gen::twist_budget(0.0, 8, 0.5) == 0);
  CHECK(gen::twist_budget(0.25, 8, 0.99) == 1);
  CHECK(gen::twist_budget(0.75, 8, 0.99) == 2);
  CHECK(gen::twist_budget(1.0, 8, 0.99) == 3);
  CHECK(gen::twist_budget(1.0, 16, 0.99) == 6);  // scaled for longer progressions
  const std::array<bool, 8> locked = {false, false, true, false, false, false, false, false};
  for (std::uint64_t s = 0; s < 50; ++s) {
    const auto pos = gen::twist_positions(8, 3, locked, true, s);
    CHECK(pos.size() == 3);
    for (int p : pos) {
      CHECK(p != 0);  // never the first chord
      CHECK(p != 2);  // never a locked chord
    }
    CHECK(std::set<int>(pos.begin(), pos.end()).size() == pos.size());
  }
}

TEST_CASE("the composer refuses a weights file with a different vocab", "[composer]") {
  // tiny_model.bin has a zero hash and a 40-token vocab.
  auto model = gen::Model::load(std::string(CHORDGEN_GOLDEN_DIR) + "/tiny_model.bin");
  auto vocab = Vocab::load(std::string(CHORDGEN_GOLDEN_DIR) + "/tiny_export/vocab.json");
  CHECK_THROWS(gen::Composer(std::move(model), vocab, gen::ComposerConfig{}));
}

// ---- Harmonic rhythm (ADR 0010) ------------------------------------------------------------

namespace {
std::optional<HarmonicRhythm> pace_from(const nlohmann::json& j) {
  if (j.is_null()) return std::nullopt;
  const auto s = j.get<std::string>();
  if (s == "fast") return HarmonicRhythm::Fast;
  if (s == "medium") return HarmonicRhythm::Medium;
  if (s == "slow") return HarmonicRhythm::Slow;
  return HarmonicRhythm::Unknown;
}
const char* hrhy_name(HarmonicRhythm h) {
  switch (h) {
    case HarmonicRhythm::Fast: return "fast";
    case HarmonicRhythm::Medium: return "medium";
    case HarmonicRhythm::Slow: return "slow";
    default: return "unknown";
  }
}
}  // namespace

TEST_CASE("timing plans match Python for every chord count, pace and loop", "[composer][timing]") {
  std::ifstream in(std::string(CHORDGEN_GOLDEN_DIR) + "/timing.json");
  REQUIRE(in.good());
  const auto cases = nlohmann::json::parse(in);
  REQUIRE(cases.size() >= 600);
  for (const auto& c : cases) {
    gen::Request r;
    r.length = c.at("n").get<int>();
    r.loop = c.at("loop").get<bool>();
    r.pace = pace_from(c.at("pace"));
    if (!c.at("bars").is_null()) r.bars = c.at("bars").get<int>();
    INFO(c.dump());
    CHECK(gen::bar_choices(r.length, r.bars, r.pace, r.loop) ==
          c.at("choices").get<std::vector<int>>());
    const auto plan =
        gen::timing_plan(r, c.at("generated").get<int>(), c.at("locked_sum").get<int>());
    const auto& want = c.at("plan");
    REQUIRE(plan.has_value() == !want.is_null());
    if (!plan) continue;
    auto totals = plan->totals;
    std::sort(totals.begin(), totals.end());
    CHECK(totals == want.at("totals").get<std::vector<int>>());
    CHECK(plan->min_duration == want.at("min_duration").get<int>());
    CHECK(std::string(hrhy_name(plan->hrhy)) == want.at("hrhy").get<std::string>());
  }
}

TEST_CASE("timed generation fills the bars with chords of at least a beat", "[composer][timing]") {
  auto c = tiny();
  for (auto [n, bars] : std::vector<std::pair<int, int>>{{4, 4}, {5, 4}, {3, 2}, {8, 2}, {7, 8}}) {
    for (std::uint64_t s = 0; s < 3; ++s) {
      gen::Request r;
      r.length = n;
      r.bars = bars;
      r.loop = true;
      r.seed = s;
      const auto res = c->compose(r);
      INFO(n << " chords in " << bars << " bars, seed " << s);
      REQUIRE(static_cast<int>(res.best.chords.size()) == n);
      int total = 0;
      for (const auto& ch : res.best.chords) {
        REQUIRE(ch.duration().has_value());
        CHECK(*ch.duration() >= 4);
        total += *ch.duration();
      }
      CHECK(total == bars * gen::kBar);
    }
  }
}

TEST_CASE("timing off gives untimed chords; re-roll keeps locked lengths", "[composer][timing]") {
  auto c = tiny();
  gen::Request r;
  r.length = 5;
  r.bars = 4;
  r.seed = 21;
  r.timing = false;
  for (const auto& ch : c->compose(r).best.chords) CHECK_FALSE(ch.duration().has_value());
  r.timing = true;
  const auto first = c->compose(r).best.chords;
  r.chords = first;
  r.locked = {true, false, true, false, false};
  for (std::uint64_t s = 0; s < 5; ++s) {
    r.seed = 300 + s;
    const auto got = c->compose(r).best.chords;
    REQUIRE(got.size() == 5);
    CHECK(got[0] == first[0]);  // harmony and length
    CHECK(got[2] == first[2]);
    int total = 0;
    for (const auto& ch : got) total += ch.duration().value_or(0);
    CHECK(total == 4 * gen::kBar);
  }
}

TEST_CASE("any-key: one chord per root, root position, deterministic", "[composer][anykey]") {
  auto c = tiny();
  gen::Request r;
  r.complexity = 3.0;
  r.seed = 7;
  const std::vector<Chord> history = {Chord::make(0, Quality::Maj), Chord::make(9, Quality::Min)};
  const auto a = c->chords_by_root(r, history);
  REQUIRE(a.size() == 12);
  for (int d = 0; d < 12; ++d) {
    CHECK(a[static_cast<std::size_t>(d)].degree() == d);
    CHECK(!a[static_cast<std::size_t>(d)].bass().has_value());
    CHECK(a[static_cast<std::size_t>(d)].quality() != Quality::Power);
  }
  // Greedy (no surprise): the same whatever the seed.
  r.seed = 8;
  CHECK(c->chords_by_root(r, history) == a);
  // Sampled: seeded, and the seed matters across the 12 roots.
  r.surprise = 1.0;
  const auto s1 = c->chords_by_root(r, history);
  CHECK(c->chords_by_root(r, history) == s1);
  bool differs = false;
  for (std::uint64_t seed = 100; seed < 110 && !differs; ++seed) {
    r.seed = seed;
    differs = c->chords_by_root(r, history) != s1;
  }
  CHECK(differs);
}

TEST_CASE("any-key: style strength guides the table; only the last 8 chords count",
          "[composer][anykey]") {
  auto c = tiny();
  gen::Request r;
  r.complexity = 3.0;
  r.style = Style::Jazz;
  r.surprise = 1.0;  // sampled: sensitive to small changes in the model's scores
  r.seed = 5;
  std::vector<Chord> history;
  for (int i = 0; i < 12; ++i)
    history.push_back(Chord::make((i * 5) % 12, i % 2 ? Quality::Min7 : Quality::Dom7));
  const auto plain = c->chords_by_root(r, history);
  r.guidance = 3.0;
  CHECK(c->chords_by_root(r, history) != plain);
  r.guidance = 1.0;
  const std::vector<Chord> last8(history.end() - 8, history.end());
  CHECK(c->chords_by_root(r, last8) == plain);
  const std::vector<Chord> last9(history.end() - 9, history.end());
  CHECK(c->chords_by_root(r, last9) == plain);
}
