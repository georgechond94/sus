#include <array>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include "device/rhythm_table.hpp"

using namespace chordgen;

namespace {
device::RhythmTable tiny() {
  return device::RhythmTable::load(std::string(CHORDGEN_GOLDEN_DIR) + "/rhythm_tiny.json");
}
}  // namespace

TEST_CASE("rhythm table samples by frequency and fills the chosen bars", "[rhythm-table]") {
  const auto t = tiny();
  const std::array<int, 1> four = {4};
  int even = 0;
  for (std::uint64_t s = 0; s < 2000; ++s) {
    const auto p = t.sample(4, four, s);
    REQUIRE(p.has_value());
    int total = 0;
    for (int d : *p) total += d;
    CHECK(total == 64);
    even += *p == std::vector<int>{16, 16, 16, 16} ? 1 : 0;
  }
  CHECK(even > 1700);  // 90 %
  CHECK(even < 1900);
}

TEST_CASE("rhythm table prefers the style's own patterns, else all styles", "[rhythm-table]") {
  const auto t = tiny();
  const std::array<int, 1> four = {4};
  for (std::uint64_t s = 0; s < 50; ++s) {
    CHECK(*t.sample(4, four, s, "jazz") == std::vector<int>{8, 8, 16, 32});
    CHECK(t.sample(4, four, s, "pop").has_value());
  }
  const std::array<int, 2> both = {2, 4};
  CHECK(t.sample(4, both, 1).has_value());
  const std::array<int, 1> eight = {8};
  CHECK_FALSE(t.sample(4, eight, 1).has_value());
  CHECK_FALSE(t.sample(5, four, 1).has_value());
  CHECK(t.sample(4, four, 7) == t.sample(4, four, 7));  // deterministic per seed
}
