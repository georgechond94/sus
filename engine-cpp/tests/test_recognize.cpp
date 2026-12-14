#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "core/format.hpp"
#include "device/recognize.hpp"

using namespace chordgen;
using device::recognize;

namespace {
std::string name(std::vector<int> notes, int tonic = 0) {
  const auto c = recognize(notes, tonic);
  return c ? chord_symbol(*c, Key{tonic, Mode::Major}) : std::string("-");
}
}  // namespace

TEST_CASE("recognize: what a pianist would call the notes", "[recognize]") {
  struct Case {
    std::vector<int> notes;
    std::string expected;
  };
  const std::vector<Case> cases = {
      {{60, 64, 67}, "C"},  // triads
      {{60, 63, 67}, "Cm"},
      {{59, 62, 65}, "Bdim"},
      {{60, 64, 68}, "Caug"},
      {{60, 62, 67}, "Csus2"},
      {{60, 65, 67}, "Csus4"},
      {{64, 67, 72}, "C/E"},  // inversions keep the root
      {{55, 60, 64}, "C/G"},
      {{48, 64, 67, 70}, "C7"},  // sevenths, open or close
      {{52, 60, 67, 70}, "C7/E"},
      {{53, 57, 60, 64}, "Fmaj7"},
      {{50, 53, 57, 60}, "Dm7"},
      {{47, 50, 53, 57}, "Bm7♭5"},
      {{48, 51, 54, 57}, "Cdim7"},
      {{48, 51, 55, 59}, "Cm(maj7)"},
      {{48, 52, 55, 57}, "C6"},  // not Am7/C
      {{48, 51, 55, 57}, "Cm6"},
      {{48, 52, 55, 59}, "Cmaj7"},  // not Em(b13)/C
      {{48, 52, 58, 62}, "C9"},     // shell + colour, no fifth
      {{48, 51, 55, 62}, "Cm(add9)"},
      {{55, 59, 62, 65, 68}, "G7(♭9)"},
      {{55, 65, 69, 72}, "G9sus4"},  // F/G is the jazz G9sus4
      {{55, 59, 65, 76}, "G13"},     // 3, 7, 13 over the root
      {{50, 53, 57, 60, 64}, "Dm9"},
      {{48, 52, 55, 59, 62, 66}, "Cmaj9(♯11)"},
  };
  for (const auto& c : cases) {
    INFO("expected " << c.expected);
    CHECK(name(c.notes) == c.expected);
  }
}

TEST_CASE("recognize: degrees count from the tonic; under three pitch classes is nothing",
          "[recognize]") {
  const auto c = recognize(std::vector<int>{62, 66, 69}, 2);  // D major in D: the I chord
  REQUIRE(c);
  CHECK(c->degree() == 0);
  CHECK(c->quality() == Quality::Maj);
  const auto v = recognize(std::vector<int>{55, 59, 62, 65}, 2);  // G7 in D: degree 5
  REQUIRE(v);
  CHECK(v->degree() == 5);
  CHECK(v->quality() == Quality::Dom7);
  CHECK_FALSE(recognize(std::vector<int>{60, 64}, 0));
  CHECK_FALSE(recognize(std::vector<int>{60, 72, 84, 67}, 0));  // octaves: two pitch classes
  CHECK_FALSE(recognize(std::vector<int>{}, 0));
}
