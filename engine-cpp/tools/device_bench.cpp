// Performance check of the device core on an installed data folder (M9), without Live:
// - load time; generation latency (lengths 4 / 8 / 16, with and without a learnt taste);
// - the any-key table and follow suggestions (worker time after a key or a chord);
// - the audio thread: the time of every 128-sample block at 48 kHz (budget 2.67 ms) in each
//   play mode, while another thread keeps generating, re-voicing and switching alternatives.
// Usage: chordgen_device_bench <data folder> [seconds of audio per mode]
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <new>
#include <random>
#include <thread>
#include <vector>

#include "device/core.hpp"
#include "device/host_clock.hpp"

using namespace chordgen;
using namespace chordgen::device;
using Clock = std::chrono::steady_clock;

// Allocations made inside process() (the audio thread must not allocate): every operator new
// in this program is counted while the flag is set on the calling thread.
// GCC inlines the replaced operator delete into its callers and then sees free() given a pointer
// from operator new: a false positive here, since that operator new is the malloc() below.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
namespace {
thread_local bool g_in_audio = false;
std::atomic<long> g_audio_allocs{0};
}  // namespace
void* operator new(std::size_t n) {
  if (g_in_audio) g_audio_allocs.fetch_add(1, std::memory_order_relaxed);
  if (void* p = std::malloc(n ? n : 1)) return p;
  throw std::bad_alloc();
}
void* operator new[](std::size_t n) {
  return operator new(n);
}
void operator delete(void* p) noexcept {
  std::free(p);
}
void operator delete[](void* p) noexcept {
  std::free(p);
}
void operator delete(void* p, std::size_t) noexcept {
  std::free(p);
}
void operator delete[](void* p, std::size_t) noexcept {
  std::free(p);
}

namespace {

double ms_since(Clock::time_point t) {
  return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}

struct Stats {
  double mean = 0, p50 = 0, p99 = 0, p999 = 0, max = 0;
};

Stats stats(std::vector<double> v) {
  Stats s;
  if (v.empty()) return s;
  std::sort(v.begin(), v.end());
  double sum = 0;
  for (double x : v) sum += x;
  auto at = [&](double q) {
    return v[std::min(v.size() - 1, static_cast<std::size_t>(q * static_cast<double>(v.size())))];
  };
  s.mean = sum / static_cast<double>(v.size());
  s.p50 = at(0.5);
  s.p99 = at(0.99);
  s.p999 = at(0.999);
  s.max = v.back();
  return s;
}

void latency(const char* what, std::vector<double> v) {
  const auto s = stats(std::move(v));
  std::printf("  %-34s mean %6.1f ms   p50 %6.1f   p99 %6.1f   max %6.1f\n", what, s.mean, s.p50,
              s.p99, s.max);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: %s <data folder> [seconds per mode]\n", argv[0]);
    return 2;
  }
  const std::filesystem::path dir(argv[1]);
  const double seconds = argc > 2 ? std::atof(argv[2]) : 30.0;
  // A learnt taste: 60 synthetic ratings, in a scratch ratings file.
  const auto scratch = std::filesystem::temp_directory_path() / "chordgen_bench_ratings.jsonl";
  std::filesystem::remove(scratch);
  Resources r{dir / "model",
              dir / "markov.json",
              dir / "rhythm_patterns.json",
              dir / "patterns",
              scratch,
              {}};

  auto t = Clock::now();
  DeviceCore core(r);
  std::printf("load: %.0f ms (model %s)\n", ms_since(t),
              core.snapshot().model_loaded ? core.snapshot().model_version.c_str() : "NONE");

  std::printf("generation (worker; the audio thread never waits for it):\n");
  for (const int n : {4, 8, 16}) {
    core.set_param(P::Chords, static_cast<float>(n));
    core.wait_idle();
    std::vector<double> v;
    for (int i = 0; i < 20; ++i) {
      t = Clock::now();
      core.request(kGenerate);
      core.wait_idle();
      v.push_back(ms_since(t));
    }
    char what[64];
    std::snprintf(what, sizeof what, "%d chords, no taste", n);
    latency(what, v);
  }
  core.set_param(P::Chords, 4);
  for (int i = 0; i < 60; ++i) {
    core.request(kGenerate);
    core.wait_idle();
    core.rate(i % 3 == 0 ? -1 : i % 5 == 0 ? 2 : 1);
  }
  {
    std::vector<double> v;
    for (int i = 0; i < 20; ++i) {
      t = Clock::now();
      core.request(kGenerate);
      core.wait_idle();
      v.push_back(ms_since(t));
    }
    latency("4 chords, taste of 60 ratings", v);
  }
  {  // any-key: the table is rebuilt when a control changes
    core.set_param(P::PlayMode, static_cast<float>(PlayMode::AnyKey));
    core.wait_idle();
    std::vector<double> v;
    for (int i = 0; i < 20; ++i) {
      t = Clock::now();
      core.set_param(P::Complexity, static_cast<float>(1 + i % 5));
      core.wait_idle();
      v.push_back(ms_since(t));
    }
    latency("any-key table (12 chords)", v);
  }

  // The audio thread, per mode, under worker churn.
  struct Mode {
    const char* name;
    PlayMode mode;
  };
  const Mode modes[] = {{"progression (key held)", PlayMode::Progression},
                        {"sequencer", PlayMode::Sequencer},
                        {"slot keys", PlayMode::Slot},
                        {"any-key", PlayMode::AnyKey},
                        {"follow", PlayMode::Follow}};
  const double sr = 48000.0, frames = 128.0, tempo = 120.0;
  const double budget_ms = frames / sr * 1000.0;
  std::printf(
      "audio thread, %.0f-sample blocks at %.0f kHz (budget %.2f ms), %.0f s each,\n"
      "with generate / re-voice / alternatives every 150 ms on another thread:\n",
      frames, sr / 1000, budget_ms, seconds);
  bool ok = true;
  std::vector<rhythm::Event> buf(4096);
  for (const auto& m : modes) {
    core.set_param(P::PlayMode, static_cast<float>(m.mode));
    core.set_param(P::Pattern, 13);  // arp down: busy
    core.wait_idle();
    std::atomic<bool> stop{false};
    std::thread churn([&] {
      std::mt19937 rng(7);
      int k = 0;
      while (!stop.load()) {
        switch (k++ % 4) {
          case 0: core.request(kGenerate); break;
          case 1: core.set_param(P::VoicingStyle, static_cast<float>(rng() % 12)); break;
          case 2: core.select_option(static_cast<int>(rng() % 4)); break;
          default: core.set_param(P::Spread, static_cast<float>(rng() % 100)); break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
      }
    });
    HostClock clock;
    std::vector<double> times;
    const double len = frames / sr * tempo / 60.0;
    const int blocks = static_cast<int>(seconds * sr / frames);
    std::mt19937 rng(11);
    int events = 0;
    for (int b = 0; b < blocks; ++b) {
      const double beat = b * len;
      // Keys a player would press: the mode's own gestures, every half beat or so.
      if (b % 12 == 0) {
        switch (m.mode) {
          case PlayMode::Progression:
            if (b == 0) core.note_in(60, 100);
            break;
          case PlayMode::Slot:
          case PlayMode::AnyKey: {
            static int held = -1;
            if (held >= 0) core.note_in(static_cast<std::uint8_t>(held), 0);
            held = 60 + static_cast<int>(rng() % 12);
            core.note_in(static_cast<std::uint8_t>(held), 100);
            break;
          }
          case PlayMode::Follow: {
            static std::vector<int> held;
            for (int n : held) core.note_in(static_cast<std::uint8_t>(n), 0);
            const int root = 48 + static_cast<int>(rng() % 12);
            held = {root, root + 4 + static_cast<int>(rng() % 2) * -1, root + 7};
            for (int n : held) core.note_in(static_cast<std::uint8_t>(n), 90);
            break;
          }
          default: break;
        }
      }
      const auto transport = clock.next(beat, len, true, tempo);
      const auto t0 = Clock::now();
      g_in_audio = true;
      events += core.process(transport, buf);
      g_in_audio = false;
      times.push_back(ms_since(t0));
    }
    stop = true;
    churn.join();
    core.process({blocks * len, blocks * len + len, false, tempo}, buf);  // stop
    const auto s = stats(times);
    const long allocs = g_audio_allocs.exchange(0);
    const bool fine = s.max < budget_ms * 0.25 && allocs == 0;
    ok = ok && fine;
    std::printf(
        "  %-24s mean %6.1f us   p99 %6.1f   p99.9 %6.1f   max %7.1f us  (%4.1f%% of "
        "budget)  %d events, %ld allocations %s\n",
        m.name, s.mean * 1000, s.p99 * 1000, s.p999 * 1000, s.max * 1000, 100 * s.max / budget_ms,
        events, allocs, fine ? "" : "<-- FAIL");
  }
  std::filesystem::remove(scratch);
  return ok ? 0 : 1;
}
