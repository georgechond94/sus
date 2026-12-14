// Runs the device core headlessly on an installed data folder: generate, play 8 bars in
// 64-sample blocks at 120 BPM / 48 kHz, print the chords and the MIDI. Checks the data the
// device will load, without Live.  Usage: chordgen_device_smoke <data folder> [chords] [reps]
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <vector>

#include "device/core.hpp"
#include "device/host_clock.hpp"

using namespace chordgen;
using namespace chordgen::device;

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: %s <data folder> [chords]\n", argv[0]);
    return 2;
  }
  const std::filesystem::path dir(argv[1]);
  Resources r{
      dir / "model", dir / "markov.json", dir / "rhythm_patterns.json", dir / "patterns", {}, {}};
  using Clock = std::chrono::steady_clock;
  const auto t0 = Clock::now();
  DeviceCore core(r);
  const auto t1 = Clock::now();
  core.set_param(P::PlayMode, 2);  // sequencer: plays with the (simulated) host transport
  if (argc > 2) core.set_param(P::Chords, static_cast<float>(std::atoi(argv[2])));
  core.request(kGenerate);
  core.wait_idle();
  const auto t2 = Clock::now();
  const int reps = argc > 3 ? std::max(1, std::atoi(argv[3])) : 5;
  for (int i = 0; i < reps; ++i) {
    core.request(kGenerate);
    core.wait_idle();
  }
  const auto t3 = Clock::now();
  auto ms = [](auto d) { return std::chrono::duration<double, std::milli>(d).count(); };
  std::printf("load %.0f ms, first generation %.0f ms, next %d average %.0f ms\n", ms(t1 - t0),
              ms(t2 - t1), reps, ms(t3 - t2) / reps);
  const auto snap = core.snapshot();
  std::printf("model %s, fallback %d, seed %llu\n",
              snap.model_loaded ? snap.model_version.c_str() : "(none)", snap.fallback ? 1 : 0,
              static_cast<unsigned long long>(snap.seed));
  for (const auto& c : snap.chords)
    std::printf("  %-10s %d/16\n", c.symbol.c_str(), c.chord.duration().value_or(0));
  HostClock clock;
  std::vector<rhythm::Event> buf(4096);
  const double len = 64.0 / 48000.0 * 2.0;
  int ons = 0, offs = 0;
  for (double b = 0; b < 32.0; b += len) {
    const int n = core.process(clock.next(b, len, true, 120.0), buf);
    for (int i = 0; i < n; ++i) {
      const auto& e = buf[static_cast<std::size_t>(i)];
      if (e.type == rhythm::EventType::NoteOn) ++ons;
      if (e.type == rhythm::EventType::NoteOff) ++offs;
      if (b < 8.0 && e.type != rhythm::EventType::Control)
        std::printf("  %8.3f %s ch%d %3d %3d\n", e.ppq,
                    e.type == rhythm::EventType::NoteOn ? "on " : "off", e.channel + 1, e.data1,
                    e.data2);
    }
  }
  const int n = core.process({32.0, 32.0 + len, false, 120.0}, buf);  // stop
  for (int i = 0; i < n; ++i)
    offs += buf[static_cast<std::size_t>(i)].type == rhythm::EventType::NoteOff;
  std::printf("8 bars: %d note-ons, %d note-offs (after stop)\n", ons, offs);
  return ons > 0 && ons == offs ? 0 : 1;
}
