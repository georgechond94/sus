#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "core/format.hpp"
#include "device/expression.hpp"

using namespace chordgen;
using namespace chordgen::device;
using Q = Quality;
using E = Extension;

namespace {

std::string sym(const Chord& c) {
  return chord_symbol(c, Key{0, Mode::Major});
}

std::vector<std::string> ladder(const Chord& c) {
  std::vector<std::string> out;
  for (int level = 0; level < kTensionLevels; ++level) out.push_back(sym(upgrade(c, level)));
  return out;
}

}  // namespace

TEST_CASE("mod wheel: each quality climbs triad, 7th, 9th, 13th, altered", "[expression]") {
  CHECK(ladder(Chord::make(0, Q::Maj)) ==
        std::vector<std::string>{"C", "Cmaj7", "Cmaj9", "Cmaj13", "Cmaj13(♯11)"});
  CHECK(ladder(Chord::make(7, Q::Maj)) ==  // V is a dominant: G7, not Gmaj7
        std::vector<std::string>{"G", "G7", "G9", "G13", "G7(♭9,♭13)"});
  CHECK(ladder(Chord::make(2, Q::Min)) ==
        std::vector<std::string>{"Dm", "Dm7", "Dm9", "Dm11", "Dm13(11)"});
  CHECK(ladder(Chord::make(11, Q::Dim)) ==
        std::vector<std::string>{"Bdim", "Bm7♭5", "Bm9♭5", "Bm11♭5", "Bm11♭5(♭13)"});
  CHECK(ladder(Chord::make(7, Q::Sus4)) ==
        std::vector<std::string>{"Gsus4", "G7sus4", "G9sus4", "G13sus4", "G7sus4(♭9,♭13)"});
}

TEST_CASE("mod wheel: what is written is never taken away", "[expression]") {
  // A written 13th stays a 13th at the 9th level; a written ♭9 is not joined by a natural 9.
  CHECK(sym(upgrade(Chord::make(0, Q::Maj7, {E::N13}), 2)) == "Cmaj13");
  CHECK(sym(upgrade(Chord::make(7, Q::Dom7, {E::B9}), 2)) == "G7(♭9)");
  CHECK(sym(upgrade(Chord::make(7, Q::Dom7, {E::B9}), 3)) == "G13(♭9)");
  // Slash bass and length survive.
  const Chord slash = Chord::make(0, Q::Maj, {}, 4, 8);
  const Chord up = upgrade(slash, 2);
  CHECK(up.bass() == 4);
  CHECK(up.duration() == 8);
  CHECK(up.quality() == Q::Maj7);
  // Colours with no ladder stay as written.
  for (const Q q : {Q::Sus2, Q::Aug, Q::Power})
    for (int level = 0; level < kTensionLevels; ++level)
      CHECK(upgrade(Chord::make(0, q), level) == Chord::make(0, q));
  // Every quality and level gives a valid chord whose level 0 is the chord itself.
  for (int q = 0; q < kNumQualities; ++q)
    for (int level = 0; level < kTensionLevels; ++level) {
      const Chord c = Chord::make(5, static_cast<Q>(q), {}, std::nullopt, 4);
      if (level == 0) CHECK(upgrade(c, 0) == c);
      CHECK(upgrade(c, level).degree() == 5);
    }
}

TEST_CASE("mod wheel: value and depth to level", "[expression]") {
  CHECK(tension_level(0, 100) == 0);
  CHECK(tension_level(127, 100) == 4);
  CHECK(tension_level(64, 100) == 2);
  CHECK(tension_level(90, 100) == 3);  // 2.83: rounded, not floored
  CHECK(tension_level(127, 50) == 2);
  CHECK(tension_level(127, 0) == 0);
  int last = 0;
  for (int v = 0; v < 128; ++v) {  // monotonic, every level reachable
    const int l = tension_level(v, 100);
    CHECK(l >= last);
    CHECK(l - last <= 1);
    last = l;
  }
}

TEST_CASE("bend: tritone subs of dominants, secondary dominants of the next chord",
          "[expression]") {
  const std::vector<Chord> prog = {
      Chord::make(0, Q::Maj, {}, std::nullopt, 16), Chord::make(9, Q::Min, {}, std::nullopt, 16),
      Chord::make(2, Q::Min7, {}, std::nullopt, 16), Chord::make(7, Q::Dom7, {}, std::nullopt, 16)};
  // Down: only dominants change, to the 7th a tritone away.
  CHECK(sym(bend_substitute(prog, 3, -1, true)) == "D♭7");
  CHECK(bend_substitute(prog, 0, -1, true) == prog[0]);
  CHECK(sym(bend_substitute(std::vector<Chord>{Chord::make(7, Q::Maj)}, 0, -1, true)) == "D♭7");
  // Up: the chord becomes V7 of the chord after it, for as long as it lasted.
  CHECK(sym(bend_substitute(prog, 0, 1, true)) == "E7");  // V7/Am
  CHECK(sym(bend_substitute(prog, 1, 1, true)) == "A7");  // V7/Dm
  CHECK(bend_substitute(prog, 1, 1, true).duration() == 16);
  CHECK_FALSE(bend_substitute(prog, 2, 1, true) == prog[2]);  // V7/G = D7
  CHECK(sym(bend_substitute(prog, 2, 1, true)) == "D7");
  CHECK(bend_substitute(prog, 3, 1, true) == prog[3]);   // G7 already is V7/C
  CHECK(bend_substitute(prog, 3, 1, false) == prog[3]);  // no loop: nothing follows
  // No bend: as written; diminished targets are not tonicised.
  for (std::size_t k = 0; k < prog.size(); ++k) CHECK(bend_substitute(prog, k, 0, true) == prog[k]);
  const std::vector<Chord> to_dim = {Chord::make(0, Q::Maj), Chord::make(11, Q::Dim)};
  CHECK(bend_substitute(to_dim, 0, 1, true) == to_dim[0]);
}

TEST_CASE("velocity levels", "[expression]") {
  CHECK(velocity_level(1) == 0);
  CHECK(velocity_level(64) == 1);
  CHECK(velocity_level(90) == kNeutralLevel);
  CHECK(velocity_level(110) == 3);
  CHECK(velocity_level(127) == 4);
  int last = 0;
  for (int v = 1; v < 128; ++v) {
    CHECK(velocity_level(v) >= last);
    last = velocity_level(v);
  }
}
