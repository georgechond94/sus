#include <cmath>
#include <random>

#include <catch2/catch_test_macros.hpp>

#include "device/host_clock.hpp"

using chordgen::device::HostClock;
using chordgen::device::Transport;

TEST_CASE("host clock: contiguous blocks that track a jittery host without drift", "[clock]") {
  HostClock clock;
  std::mt19937 rng(7);
  std::uniform_real_distribution<double> jitter(-0.004, 0.004);  // host rounding (~2 ms)
  const double len = 64.0 / 48000.0 * 2.0;                       // 64 samples at 120 BPM
  double prev_end = 0.0, truth = 0.0, worst = 0.0;
  for (int i = 0; i < 200000; ++i) {  // ~9 minutes
    const Transport t = clock.next(truth + jitter(rng), len, true, 120.0);
    if (i > 0) REQUIRE(t.begin == prev_end);  // no gaps or overlaps: never a jump
    REQUIRE(t.end > t.begin);
    prev_end = t.end;
    truth += len;
    worst = std::max(worst, std::abs(t.end - truth));
  }
  CHECK(worst < 0.02);  // follows the host: no accumulated drift
}

TEST_CASE("host clock: a tempo the block length misjudges is still followed", "[clock]") {
  HostClock clock;
  double truth = 0.0;
  Transport t{};
  for (int i = 0; i < 20000; ++i) {
    t = clock.next(truth, 0.01, true, 120.0);  // reports 0.01/block, host moves 0.0101
    truth += 0.0101;
  }
  CHECK(std::abs(t.end - truth) < 0.02);
}

TEST_CASE("host clock: start, stop and relocation pass the host position through", "[clock]") {
  HostClock clock;
  Transport t = clock.next(8.0, 0.1, true, 120.0);
  CHECK(t.begin == 8.0);
  t = clock.next(8.1, 0.1, true, 120.0);
  CHECK(t.begin == 8.0 + 0.1);
  t = clock.next(32.0, 0.1, true, 120.0);  // relocation
  CHECK(t.begin == 32.0);
  t = clock.next(32.1, 0.1, false, 120.0);  // stop
  CHECK_FALSE(t.playing);
  t = clock.next(32.1, 0.1, true, 120.0);  // start again at the same place: a (re)start
  CHECK(t.begin == 32.1);
}
