// Inversion controls: voice-leading smoothness, root-position mode, bass-line inversions and
// per-chord overrides (bass tone, inversion shift).
#include <memory>
#include <random>
#include <set>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "voicing/tones.hpp"
#include "voicing/voicing.hpp"

using namespace chordgen;
using namespace chordgen::voicing;

namespace {

Chord ch(int degree, Quality q, std::optional<int> bass = std::nullopt) {
  return Chord::make(degree, q, {}, bass);
}

int mod12(int x) {
  return ((x % 12) + 12) % 12;
}

std::vector<Voicing> run(VoicingEngine& eng, const std::vector<Chord>& chords, const Params& p,
                         const std::vector<ChordOverride>& ov = {}) {
  std::vector<Voicing> out(chords.size());
  REQUIRE(eng.voice(chords, 0, p, out, nullptr, ov) == static_cast<int>(chords.size()));
  return out;
}

float upper_motion(const std::vector<Voicing>& v) {
  float t = 0;
  for (std::size_t i = 1; i < v.size(); ++i) t += movement(v[i - 1].upper(), v[i].upper());
  return t;
}

int bass_motion(const std::vector<Voicing>& v) {
  int t = 0;
  for (std::size_t i = 1; i < v.size(); ++i) t += std::abs(v[i].bass - v[i - 1].bass);
  return t;
}

const std::vector<Chord> kPop = {ch(0, Quality::Maj), ch(7, Quality::Maj), ch(9, Quality::Min),
                                 ch(5, Quality::Maj)};  // I V vi IV

std::vector<Chord> random_progression(std::mt19937& rng, int n) {
  const Quality qs[] = {Quality::Maj, Quality::Min, Quality::Dom7, Quality::Min7, Quality::Maj7};
  std::vector<Chord> out;
  for (int i = 0; i < n; ++i) out.push_back(ch(static_cast<int>(rng() % 12), qs[rng() % 5]));
  return out;
}

}  // namespace

TEST_CASE("default voicing already uses inversions, not stacked root positions", "[inversions]") {
  auto eng = std::make_unique<VoicingEngine>();
  Params p;
  p.style = Style::Close;
  const auto v = run(*eng, kPop, p);
  int inverted = 0;
  for (std::size_t i = 0; i < v.size(); ++i)
    inverted += mod12(v[i].notes[0] - kPop[i].degree()) != 0 ? 1 : 0;
  CHECK(inverted >= 2);
  CHECK(upper_motion(v) <= 10.0f);
}

TEST_CASE("root-position mode keeps the root lowest and moves more", "[inversions]") {
  auto eng = std::make_unique<VoicingEngine>();
  Params p;
  p.style = Style::Close;
  const float smooth = upper_motion(run(*eng, kPop, p));
  p.inversions = false;
  const auto v = run(*eng, kPop, p);
  for (std::size_t i = 0; i < v.size(); ++i) CHECK(mod12(v[i].notes[0] - kPop[i].degree()) == 0);
  CHECK(upper_motion(v) > smooth);
}

TEST_CASE("smoothness trades voice leading against register", "[inversions]") {
  auto eng = std::make_unique<VoicingEngine>();
  std::mt19937 rng(11);
  float tight = 0, loose = 0;
  for (int t = 0; t < 40; ++t) {
    const auto prog = random_progression(rng, 8);
    Params p;
    p.smoothness = 2.0;
    tight += upper_motion(run(*eng, prog, p));
    p.smoothness = 0.0;
    loose += upper_motion(run(*eng, prog, p));
  }
  CHECK(tight < loose);
}

TEST_CASE("bass inversions make a smoother line from chord tones only", "[inversions]") {
  auto eng = std::make_unique<VoicingEngine>();
  std::mt19937 rng(3);
  int before = 0, after = 0, inverted = 0;
  for (int t = 0; t < 60; ++t) {
    const auto prog = random_progression(rng, 8);
    Params p;
    const auto plain = run(*eng, prog, p);
    p.bass_inversions = 1.0;
    const auto inv = run(*eng, prog, p);
    before += bass_motion(plain);
    after += bass_motion(inv);
    for (std::size_t i = 0; i < prog.size(); ++i) {
      const auto set = chord_tones(prog[i]);
      const int rel = mod12(inv[i].bass - prog[i].degree());
      CHECK(set.has_pc(rel));  // root, 3rd, 5th or 7th: never a foreign note
      CHECK(inv[i].bass < inv[i].notes[0]);
      inverted += rel != 0 ? 1 : 0;
      // Voice-leading rules for inverted basses: a 7th resolves down by step, a 5th moves by
      // step or holds (pedal); neither opens the progression.
      const bool seventh = rel == 10 || rel == 11, fifth = rel == 7 || rel == 6 || rel == 8;
      if (i == 0) CHECK_FALSE((seventh || fifth));
      if (i + 1 < prog.size() && seventh) {
        const int d = inv[i + 1].bass - inv[i].bass;
        CHECK((d == -1 || d == -2));
      }
      if (i + 1 < prog.size() && fifth) CHECK(std::abs(inv[i + 1].bass - inv[i].bass) <= 2);
    }
  }
  CHECK(after < before);
  CHECK(inverted > 0);
}

TEST_CASE("bass inversions keep written slash basses and default to the root", "[inversions]") {
  auto eng = std::make_unique<VoicingEngine>();
  Params p;
  const std::vector<Chord> prog = {ch(0, Quality::Maj), ch(0, Quality::Maj, 4),
                                   ch(9, Quality::Min)};
  auto v = run(*eng, prog, p);
  CHECK(mod12(v[0].bass) == 0);
  CHECK(mod12(v[1].bass) == 4);  // C/E stays C/E
  p.bass_inversions = 1.0;
  v = run(*eng, prog, p);
  CHECK(mod12(v[1].bass) == 4);
}

TEST_CASE("the classic stepwise line appears: C  G/B  Am  F/A  ...", "[inversions]") {
  auto eng = std::make_unique<VoicingEngine>();
  Params p;
  p.bass_inversions = 0.5;
  const std::vector<Chord> prog = {ch(0, Quality::Maj), ch(7, Quality::Maj), ch(9, Quality::Min),
                                   ch(7, Quality::Maj)};
  const auto v = run(*eng, prog, p);
  CHECK(mod12(v[1].bass) == 11);  // G/B between C and Am
}

TEST_CASE("per-chord bass override pins the inversion", "[inversions]") {
  auto eng = std::make_unique<VoicingEngine>();
  Params p;
  std::vector<ChordOverride> ov(4);
  ov[2].bass = BassChoice::Third;  // Am/C
  ov[3].bass = BassChoice::Fifth;  // F/C
  const auto v = run(*eng, kPop, p, ov);
  CHECK(mod12(v[0].bass) == 0);
  CHECK(mod12(v[1].bass) == 7);
  CHECK(mod12(v[2].bass) == 0);
  CHECK(mod12(v[3].bass) == 0);
  // A choice the chord does not have (a 7th on a triad) falls back to the root.
  ov[3].bass = BassChoice::Seventh;
  CHECK(mod12(run(*eng, kPop, p, ov)[3].bass) == 5);
}

TEST_CASE("per-chord inversion shift moves that chord and re-plans its neighbours",
          "[inversions]") {
  auto eng = std::make_unique<VoicingEngine>();
  Params p;
  p.style = Style::Close;
  const auto base = run(*eng, kPop, p);
  for (int s : {-2, -1, 1, 2}) {
    std::vector<ChordOverride> ov(4);
    ov[2].shift = static_cast<std::int8_t>(s);
    const auto v = run(*eng, kPop, p, ov);
    INFO("shift " << s);
    // Same pitch classes, different inversion, moved in the asked direction.
    std::set<int> a, b;
    for (int x : base[2].upper()) a.insert(mod12(x));
    for (int x : v[2].upper()) b.insert(mod12(x));
    CHECK(a == b);
    CHECK(v[2].notes[0] != base[2].notes[0]);
    CHECK((s > 0 ? v[2].top() > base[2].top() : v[2].notes[0] < base[2].notes[0]));
    for (const auto& x : v) CHECK(x.bass < x.notes[0]);
  }
}
