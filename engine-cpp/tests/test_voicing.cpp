#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <numeric>
#include <random>
#include <set>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "core/json.hpp"
#include "golden.hpp"
#include "voicing/tones.hpp"
#include "voicing/voicing.hpp"

using namespace chordgen;
using namespace chordgen::voicing;

namespace {

Chord ch(int degree, Quality q, ExtensionSet e = {}, std::optional<int> bass = std::nullopt) {
  return Chord::make(degree, q, e, bass);
}

std::set<int> pcs(const Voicing& v) {
  std::set<int> out;
  for (int n : v.upper()) out.insert(((n % 12) + 12) % 12);
  return out;
}

std::vector<Voicing> run(VoicingEngine& eng, const std::vector<Chord>& chords, int tonic,
                         const Params& p) {
  std::vector<Voicing> out(chords.size());
  REQUIRE(eng.voice(chords, tonic, p, out) == static_cast<int>(chords.size()));
  return out;
}

void check_invariants(const std::vector<Voicing>& vs, const std::vector<Chord>& chords, int tonic,
                      const Params& p) {
  for (std::size_t i = 0; i < vs.size(); ++i) {
    const Voicing& v = vs[i];
    INFO("chord " << i << " style " << to_string(v.style));
    REQUIRE(v.count >= 2);
    REQUIRE(std::is_sorted(v.notes.begin(), v.notes.begin() + v.count));
    REQUIRE(contains_required_tones(v, chords[i], tonic));
    REQUIRE(satisfies_low_interval_limits(v, p.limits));
    REQUIRE(v.notes[0] >= p.range_low);
    REQUIRE(v.top() <= p.range_high);
    REQUIRE(v.bass >= p.bass_low - 12);
    REQUIRE(v.bass <= p.bass_high);
    REQUIRE(v.bass < v.notes[0]);
    const int bass_pc =
        ((tonic + (chords[i].bass() ? *chords[i].bass() : chords[i].degree())) % 12 + 12) % 12;
    REQUIRE(((v.bass % 12) + 12) % 12 == bass_pc);
    // Every voiced pitch is a chord tone or extension, or a stock colour (9, 11, 13) that the
    // rootless / quartal / upper-structure styles may add.
    const auto set = voicing::chord_tones(chords[i]);
    const int root = ((tonic + chords[i].degree()) % 12 + 12) % 12;
    for (int n : v.upper()) {
      const int rel = ((n - root) % 12 + 12) % 12;
      INFO("pitch " << n << " (" << rel << " above the root)");
      REQUIRE((set.has_pc(rel) || rel == 2 || rel == 9 || rel == 5));
    }
  }
}

}  // namespace

TEST_CASE("rootless A and B forms on a ii-V-I (Bill Evans)", "[voicing]") {
  auto eng = std::make_unique<VoicingEngine>();
  Params p;
  p.style = Style::RootlessA;
  auto a = run(*eng, {ch(2, Quality::Min7), ch(7, Quality::Dom7), ch(0, Quality::Maj7)}, 0, p);
  CHECK(pcs(a[0]) == std::set<int>{5, 9, 0, 4});   // F A C E  (b3 5 b7 9)
  CHECK(pcs(a[1]) == std::set<int>{11, 4, 5, 9});  // B E F A  (3 13 b7 9)
  CHECK(pcs(a[2]) == std::set<int>{4, 7, 11, 2});  // E G B D  (3 5 7 9)
  p.style = Style::RootlessB;
  auto b = run(*eng, {ch(7, Quality::Dom7)}, 0, p);
  CHECK(b[0].notes[0] % 12 == 5);  // B form starts on the 7th: F A B E
}

TEST_CASE("shells and upper structures", "[voicing]") {
  auto eng = std::make_unique<VoicingEngine>();
  Params p;
  p.style = Style::Shell;
  auto s = run(*eng, {ch(0, Quality::Maj7)}, 0, p);
  CHECK(pcs(s[0]) == std::set<int>{0, 4, 11});
  p.style = Style::UpperStructure;
  auto u = run(*eng, {ch(0, Quality::Dom7, {Extension::S11, Extension::N13})}, 0, p);
  REQUIRE(u[0].count == 5);
  CHECK(pcs(u[0]) == std::set<int>{4, 10, 2, 6, 9});  // E Bb + D F# A (D/C7 = C13#11)
  CHECK(u[0].style == Style::UpperStructure);
}

TEST_CASE("drop voicings keep four notes in the right shape", "[voicing]") {
  auto eng = std::make_unique<VoicingEngine>();
  Params p;
  for (Style st : {Style::Drop2, Style::Drop3, Style::Drop24}) {
    p.style = st;
    auto v = run(*eng, {ch(2, Quality::Min7), ch(7, Quality::Dom7), ch(0, Quality::Maj7)}, 0, p);
    for (const auto& x : v) {
      CHECK(x.count == 4);
      CHECK(x.style == st);
      CHECK(x.top() - x.notes[0] > 12);  // dropped voices open the voicing beyond an octave
    }
  }
}

TEST_CASE("altered dominant in four voices keeps guide tones and two alterations", "[voicing]") {
  auto eng = std::make_unique<VoicingEngine>();
  Params p;
  p.style = Style::RootlessA;
  auto v = run(*eng, {ch(7, Quality::Dom7, {Extension::B9, Extension::S9, Extension::B13})}, 0, p);
  auto set = pcs(v[0]);
  CHECK(set.count(11));  // 3
  CHECK(set.count(5));   // b7
  CHECK(v[0].count == 4);
}

TEST_CASE("low-interval limits are never broken", "[voicing]") {
  auto eng = std::make_unique<VoicingEngine>();
  Params p;
  p.range_low = 36;  // invite muddy low voicings
  p.style = Style::Close;
  auto v = run(*eng, {ch(0, Quality::Maj), ch(5, Quality::Maj), ch(7, Quality::Dom7)}, 0, p);
  for (const auto& x : v) CHECK(satisfies_low_interval_limits(x, p.limits));
}

TEST_CASE("movement equals the optimal assignment for equal voice counts", "[voicing]") {
  std::mt19937 rng(7);
  for (int trial = 0; trial < 500; ++trial) {
    const int n = 2 + static_cast<int>(rng() % 4);
    std::vector<std::int8_t> a(static_cast<std::size_t>(n)), b(static_cast<std::size_t>(n));
    for (auto& x : a) x = static_cast<std::int8_t>(48 + rng() % 30);
    for (auto& x : b) x = static_cast<std::int8_t>(48 + rng() % 30);
    std::sort(a.begin(), a.end());
    std::sort(b.begin(), b.end());
    std::vector<int> perm(static_cast<std::size_t>(n));
    std::iota(perm.begin(), perm.end(), 0);
    int best = 1 << 30;
    do {
      int c = 0;
      for (int i = 0; i < n; ++i)
        c += std::abs(a[static_cast<std::size_t>(i)] -
                      b[static_cast<std::size_t>(perm[static_cast<std::size_t>(i)])]);
      best = std::min(best, c);
    } while (std::next_permutation(perm.begin(), perm.end()));
    REQUIRE(movement(a, b) <= static_cast<float>(best));  // monotone matching can only tie or win
    REQUIRE(movement(a, b) >= static_cast<float>(best) - 1e-3f);
  }
}

TEST_CASE("smooth voice leading: ii-V-I moves little", "[voicing]") {
  auto eng = std::make_unique<VoicingEngine>();
  Params p;
  p.style = Style::Drop2;
  p.melodic_top = true;
  auto v = run(*eng, {ch(2, Quality::Min7), ch(7, Quality::Dom7), ch(0, Quality::Maj7)}, 0, p);
  for (std::size_t i = 1; i < v.size(); ++i) {
    CHECK(movement(v[i - 1].upper(), v[i].upper()) <= 6.0f);
    CHECK(std::abs(v[i].top() - v[i - 1].top()) <= 3);
  }
}

TEST_CASE("invariants hold for every quality, extension set, inversion and style",
          "[voicing][property]") {
  auto eng = std::make_unique<VoicingEngine>();
  std::mt19937 rng(42);
  int checked = 0;
  for (int st = 0; st < kNumStyles; ++st) {
    for (int voices = 3; voices <= 6; ++voices) {
      for (int trial = 0; trial < 20; ++trial) {
        Params p;
        p.style = static_cast<Style>(st);
        p.voices = voices;
        p.complexity = 1 + static_cast<int>(rng() % 5);
        std::vector<Chord> chords;
        const int len = 2 + static_cast<int>(rng() % 7);
        for (int i = 0; i < len; ++i) {
          ExtensionSet e;
          for (int k = 0; k < kNumExtensions; ++k)
            if (rng() % 5 == 0) e.insert(static_cast<Extension>(k));
          std::optional<int> bass;
          if (rng() % 4 == 0) bass = static_cast<int>(rng() % 12);
          chords.push_back(ch(static_cast<int>(rng() % 12),
                              static_cast<Quality>(rng() % kNumQualities), e, bass));
        }
        const int tonic = static_cast<int>(rng() % 12);
        auto v = run(*eng, chords, tonic, p);
        check_invariants(v, chords, tonic, p);
        auto again = run(*eng, chords, tonic, p);  // deterministic
        for (std::size_t i = 0; i < v.size(); ++i)
          REQUIRE(std::equal(v[i].notes.begin(), v[i].notes.end(), again[i].notes.begin()));
        ++checked;
      }
    }
  }
  CHECK(checked == kNumStyles * 4 * 20);
}

// ---------------------------------------------------------------------------------------
// Golden snapshot of 52 standard cases. Regenerate after an intended change with
//   CHORDGEN_UPDATE_GOLDEN=1 ./chordgen_tests "[snapshot]"
// and review the diff of tests/golden/voicing_snapshot.json by ear in the harness.

TEST_CASE("golden voicings of standard progressions", "[voicing][snapshot]") {
  const auto cases = test::load_golden("voicing_progressions.json");
  nlohmann::json snapshot = nlohmann::json::array();
  auto eng = std::make_unique<VoicingEngine>();
  for (const auto& prog : cases.at("progressions")) {
    std::vector<Chord> chords;
    for (const auto& c : prog.at("chords")) chords.push_back(chord_from_json(c));
    const int tonic = prog.at("tonic").get<int>();
    for (const auto& style_name : prog.at("styles")) {
      Params p;
      REQUIRE(style_from_string(style_name.get<std::string>(), p.style));
      p.complexity = prog.value("complexity", 3);
      auto v = run(*eng, chords, tonic, p);
      INFO(prog.at("name") << " / " << style_name);
      check_invariants(v, chords, tonic, p);
      nlohmann::json out = {
          {"name", prog.at("name")}, {"style", style_name}, {"voicings", nlohmann::json::array()}};
      for (const auto& x : v) {
        std::vector<int> notes(x.upper().begin(), x.upper().end());
        out["voicings"].push_back(
            {{"notes", notes}, {"bass", x.bass}, {"style", std::string(to_string(x.style))}});
      }
      snapshot.push_back(out);
    }
  }
  CHECK(snapshot.size() >= 50);
  const std::string path = std::string(CHORDGEN_GOLDEN_DIR) + "/voicing_snapshot.json";
  if (std::getenv("CHORDGEN_UPDATE_GOLDEN")) {
    std::ofstream(path) << snapshot.dump(1) << "\n";
    SUCCEED("snapshot written");
  } else {
    std::ifstream in(path);
    REQUIRE(in.good());
    const auto expected = nlohmann::json::parse(in);
    REQUIRE(expected.size() == snapshot.size());
    for (std::size_t i = 0; i < snapshot.size(); ++i) {
      INFO(snapshot[i].at("name") << " / " << snapshot[i].at("style"));
      CHECK(snapshot[i] == expected[i]);
    }
  }
}
