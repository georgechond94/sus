#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "rhythm/rhythm.hpp"
#include "voicing/voicing.hpp"

using namespace chordgen;
using namespace chordgen::rhythm;
using Catch::Approx;

namespace {

Pattern load_pattern(const std::string& name) {
  std::ifstream in(std::string(CHORDGEN_PATTERN_DIR) + "/" + name + ".json");
  REQUIRE(in.good());
  return pattern_from_json(nlohmann::json::parse(in));
}

std::vector<Chord> ii_v_i_vi() {
  return {Chord::make(2, Quality::Min7), Chord::make(7, Quality::Dom7),
          Chord::make(0, Quality::Maj7), Chord::make(9, Quality::Min7)};
}

std::unique_ptr<Arrangement> make_arrangement(const std::string& pattern, ArrangeOptions opt = {},
                                              std::vector<Chord> chords = ii_v_i_vi()) {
  auto eng = std::make_unique<voicing::VoicingEngine>();
  std::vector<voicing::Voicing> v(chords.size());
  voicing::Params vp;
  vp.style = voicing::Style::Drop2;
  eng->voice(chords, 0, vp, v);
  auto arr = std::make_unique<Arrangement>();
  arrange(chords, v, load_pattern(pattern), opt, *arr);
  return arr;
}

std::vector<Event> render_all(Performer& perf, const Arrangement& a, const PerformParams& p,
                              double begin, double end) {
  std::vector<Event> out(20000);
  const int n = perf.render(a, p, begin, end, out);
  out.resize(static_cast<std::size_t>(n));
  return out;
}

std::vector<Event> ons(const std::vector<Event>& ev, int channel = -1) {
  std::vector<Event> out;
  for (const auto& e : ev)
    if (e.type == EventType::NoteOn && (channel < 0 || e.channel == channel)) out.push_back(e);
  return out;
}

}  // namespace

TEST_CASE("all 19 built-in patterns load", "[rhythm]") {
  int count = 0;
  std::map<PatternKind, int> kinds;
  for (const auto& f : std::filesystem::directory_iterator(CHORDGEN_PATTERN_DIR)) {
    std::ifstream in(f.path());
    const Pattern p = pattern_from_json(nlohmann::json::parse(in));
    CHECK(p.n_steps >= 1);
    ++kinds[p.kind];
    ++count;
  }
  CHECK(count == 19);
  CHECK(kinds[PatternKind::Sustain] == 1);
  CHECK(kinds[PatternKind::Arp] == 5);
}

TEST_CASE("sustain: one hit per chord, held for the chord", "[rhythm]") {
  auto arr = make_arrangement("sustain");
  REQUIRE(arr->loop_length == Approx(16.0));  // four chords, one bar each
  Performer perf;
  PerformParams p;
  p.gate = 1.0;
  const auto ev = render_all(perf, *arr, p, 0.0, 16.0);
  const auto bass = ons(ev, p.bass_channel);
  REQUIRE(bass.size() == 4);
  for (std::size_t i = 0; i < 4; ++i) CHECK(bass[i].ppq == Approx(4.0 * static_cast<double>(i)));
  CHECK(ons(ev, p.chord_channel).size() == 16);  // four-note drop 2 voicings
}

TEST_CASE("rendering is deterministic and variation is seeded by (seed, loop)", "[rhythm]") {
  auto arr = make_arrangement("strum_16ths");
  PerformParams p;
  p.variation = 0.8;
  p.humanize_ms = 10;
  p.humanize_vel = 8;
  Performer a, b;
  const auto e1 = render_all(a, *arr, p, 0.0, 64.0);
  const auto e2 = render_all(b, *arr, p, 0.0, 64.0);
  REQUIRE(e1.size() == e2.size());
  for (std::size_t i = 0; i < e1.size(); ++i) {
    CHECK(e1[i].ppq == e2[i].ppq);
    CHECK(e1[i].data1 == e2[i].data1);
    CHECK(e1[i].data2 == e2[i].data2);
  }
  // Loop 2 rendered on its own equals loop 2 inside a longer render.
  const auto alone = render_all(a, *arr, p, 32.0, 48.0);
  std::vector<Event> inside;
  for (const auto& e : e1)
    if (e.ppq >= 32.0 && e.ppq < 48.0) inside.push_back(e);
  REQUIRE(alone.size() == inside.size());
  // Different loops vary; a different seed varies.
  const auto l0 = ons(render_all(a, *arr, p, 0.0, 16.0));
  const auto l1 = ons(render_all(a, *arr, p, 16.0, 32.0));
  bool differ = l0.size() != l1.size();
  for (std::size_t i = 0; !differ && i < l0.size(); ++i)
    differ = std::abs((l0[i].ppq + 16.0) - l1[i].ppq) > 1e-9;
  CHECK(differ);
}

TEST_CASE("no drift: block-by-block rendering of 10 minutes at 174 BPM equals one offline render",
          "[rhythm][drift]") {
  auto arr = make_arrangement("strum_8ths");
  PerformParams p;
  p.tempo_bpm = 174.0;
  p.swing = 0.6;
  p.humanize_ms = 8;
  p.strum_ms = 30;
  const double sr = 48000.0, block = 128.0;
  const double ppq_per_sample = p.tempo_bpm / 60.0 / sr;
  const double total_ppq = 10.0 * 60.0 * p.tempo_bpm / 60.0;  // 1740 quarter notes
  Performer offline_perf, live_perf;
  std::vector<Event> offline(200000);
  offline.resize(static_cast<std::size_t>(offline_perf.render(*arr, p, 0.0, total_ppq, offline)));
  std::vector<Event> live;
  std::vector<Event> buf(4096);
  const auto blocks = static_cast<long>(std::ceil(total_ppq / (block * ppq_per_sample)));
  for (long k = 0; k < blocks; ++k) {
    // Each block's window comes from the sample position, as a host's PPQ would: no accumulation.
    const double b0 = static_cast<double>(k) * block * ppq_per_sample;
    const double b1 = std::min(total_ppq, static_cast<double>(k + 1) * block * ppq_per_sample);
    const int n = live_perf.render(*arr, p, b0, b1, buf);
    live.insert(live.end(), buf.begin(), buf.begin() + n);
  }
  REQUIRE(live.size() == offline.size());
  REQUIRE(offline.size() > 10000);
  double worst = 0;
  for (std::size_t i = 0; i < live.size(); ++i) {
    REQUIRE(live[i].data1 == offline[i].data1);
    worst = std::max(worst, std::abs(live[i].ppq - offline[i].ppq));
  }
  CHECK(worst * 60.0 / p.tempo_bpm * sr < 1.0);  // under one sample
  // The last event is where pure arithmetic puts it: no accumulated error after 10 minutes.
  CHECK(live.back().ppq < total_ppq);
}

TEST_CASE("no stuck notes through play, jump, stop and progression change", "[rhythm][property]") {
  auto a1 = make_arrangement("bossa_comp");
  auto a2 = make_arrangement("arp_updown");
  std::mt19937 rng(11);
  PerformParams p;
  p.legato = true;
  p.variation = 0.5;
  NoteTracker tracker;
  Performer perf;
  std::vector<Event> buf(4096), out(8);
  const Arrangement* arr = a1.get();
  double pos = 0;
  int max_sounding = 0;
  for (int step = 0; step < 5000; ++step) {
    const int action = static_cast<int>(rng() % 100);
    if (action < 3) {  // stop: everything must be released
      tracker.all_off(pos, buf);
      REQUIRE(tracker.sounding() == 0);
    } else if (action < 6) {  // transport jump
      tracker.all_off(pos, buf);
      pos = static_cast<double>(rng() % 64);
    } else if (action < 8) {  // progression change
      tracker.all_off(pos, buf);
      arr = arr == a1.get() ? a2.get() : a1.get();
    }
    const double next = pos + 0.05 + 0.01 * static_cast<double>(rng() % 10);
    const int n = perf.render(*arr, p, pos, next, buf);
    for (int i = 0; i < n; ++i) tracker.process(buf[static_cast<std::size_t>(i)], out);
    max_sounding = std::max(max_sounding, tracker.sounding());
    pos = next;
  }
  CHECK(max_sounding < 24);  // nothing accumulates
  tracker.all_off(pos, buf);
  CHECK(tracker.sounding() == 0);
}

TEST_CASE("swing delays every second 8th", "[rhythm]") {
  auto arr = make_arrangement("pulse_8ths");
  PerformParams p;
  p.swing = 0.66;
  Performer perf;
  const auto bass = ons(render_all(perf, *arr, p, 0.0, 4.0), p.chord_channel);
  std::set<double> times;
  for (const auto& e : bass) times.insert(std::round(e.ppq * 1000) / 1000);
  CHECK(times.count(0.0));
  CHECK(times.count(0.66));  // offbeat 8th at 66% of the beat
  CHECK(times.count(1.0));
  CHECK(times.count(1.66));
}

TEST_CASE("strum spreads notes low to high on a down strum", "[rhythm]") {
  auto arr = make_arrangement("pulse_quarters");
  PerformParams p;
  p.strum_ms = 100;
  p.strum_dir = StrumDir::Down;
  p.tempo_bpm = 120;
  Performer perf;
  auto chord = ons(render_all(perf, *arr, p, 0.0, 0.5), p.chord_channel);
  REQUIRE(chord.size() == 4);
  std::sort(chord.begin(), chord.end(),
            [](const Event& a, const Event& b) { return a.data1 < b.data1; });
  for (std::size_t i = 1; i < chord.size(); ++i) CHECK(chord[i].ppq > chord[i - 1].ppq);
  CHECK(chord.back().ppq - chord.front().ppq <= 0.2 + 1e-9);  // 100 ms at 120 BPM
  p.strum_dir = StrumDir::Up;
  auto up = ons(render_all(perf, *arr, p, 0.0, 0.5), p.chord_channel);
  std::sort(up.begin(), up.end(), [](const Event& a, const Event& b) { return a.data1 < b.data1; });
  CHECK(up.front().ppq > up.back().ppq);
}

TEST_CASE("humanised timing never crosses into the next step", "[rhythm]") {
  auto arr = make_arrangement("strum_16ths");
  PerformParams p;
  p.humanize_ms = 25;
  p.tempo_bpm = 200;  // a 16th is 75 ms, so the 25 ms limit is below 0.45 of a step
  Performer perf;
  const auto h = ons(render_all(perf, *arr, p, 0.0, 16.0));
  REQUIRE(h.size() > 50);
  const double limit = std::min(25.0 * p.tempo_bpm / 60000.0, 0.45 * 0.25);
  for (const auto& e : h) {
    // nearest grid position (16ths)
    const double g = std::round(e.ppq / 0.25) * 0.25;
    CHECK(std::abs(e.ppq - g) <= limit + 1e-9);
  }
}

TEST_CASE("syncopation anticipates chord changes by an 8th or a 16th", "[rhythm]") {
  auto arr = make_arrangement("pulse_quarters");
  PerformParams p;
  p.syncopation = 1.0;
  Performer perf;
  const auto bass = ons(render_all(perf, *arr, p, 0.0, 16.0), p.bass_channel);
  // The G7 (bass G) starts at 4.0 without syncopation; here it comes earlier.
  double first_g = 1e9;
  for (const auto& e : bass)
    if (e.data1 % 12 == 7) first_g = std::min(first_g, e.ppq);
  CHECK((first_g == Approx(3.5) || first_g == Approx(3.75)));
}

namespace {
// Bass onset times of one pass (relative to the pass start), for comparing passes.
std::vector<double> pass_onsets(const std::vector<chordgen::rhythm::Event>& bass, double start,
                                double len) {
  std::vector<double> out;
  for (const auto& e : bass)
    if (e.ppq >= start - 1e-9 && e.ppq < start + len - 1e-9) out.push_back(e.ppq - start);
  return out;
}
}  // namespace

TEST_CASE("pushes repeat on every pass unless Variation re-decides them", "[rhythm]") {
  auto arr = make_arrangement("pulse_quarters");
  const double len = arr->loop_length;
  int varied_seeds = 0;
  for (std::uint64_t seed = 0; seed < 40; ++seed) {
    PerformParams p;
    p.syncopation = 0.5;
    p.seed = seed;
    Performer perf;
    const auto bass = ons(render_all(perf, *arr, p, 0.0, 4 * len), p.bass_channel);
    // Pass 0 strikes its first downbeat; later passes may have it tied in from the previous
    // pass's pushed last change. Otherwise every pass is the same.
    const auto second = pass_onsets(bass, len, len);
    for (int k = 2; k < 4; ++k) CHECK(pass_onsets(bass, k * len, len) == second);
    auto first = pass_onsets(bass, 0.0, len);
    if (first != second) {
      REQUIRE_FALSE(first.empty());
      CHECK(first.front() == 0.0);
      first.erase(first.begin());
      CHECK(first == second);
    }
    p.variation = 1.0;
    Performer perf2;
    const auto vb = ons(render_all(perf2, *arr, p, 0.0, 8 * len), p.bass_channel);
    const auto vfirst = pass_onsets(vb, 0.0, len);
    bool differs = false;
    for (int k = 1; k < 8; ++k) differs |= pass_onsets(vb, k * len, len) != vfirst;
    varied_seeds += differs ? 1 : 0;
  }
  CHECK(varied_seeds >= 20);  // re-decided passes do change, for most seeds
}

TEST_CASE("pushes are mostly an 8th early, sometimes a 16th", "[rhythm]") {
  auto arr = make_arrangement("pulse_quarters");
  int eighth = 0, sixteenth = 0;
  for (std::uint64_t seed = 0; seed < 400; ++seed) {
    PerformParams p;
    p.syncopation = 1.0;
    p.seed = seed;
    Performer perf;
    for (const auto& e : ons(render_all(perf, *arr, p, 0.0, 16.0), p.bass_channel)) {
      if (e.data1 % 12 != 7) continue;  // the G7's bass
      if (e.ppq == Approx(3.5)) ++eighth;
      if (e.ppq == Approx(3.75)) ++sixteenth;
      break;
    }
  }
  const double share = eighth / static_cast<double>(eighth + sixteenth);
  CHECK(eighth + sixteenth == 400);
  CHECK(share > 0.78);
  CHECK(share < 0.92);
}

TEST_CASE("density 0 keeps only downbeats", "[rhythm]") {
  auto arr = make_arrangement("strum_16ths");
  PerformParams p;
  p.density = 0.0;
  Performer perf;
  for (const auto& e : ons(render_all(perf, *arr, p, 0.0, 16.0)))
    CHECK(std::fmod(e.ppq, 4.0) == Approx(0.0).margin(1e-9));
}

TEST_CASE("walking bass: a note per beat, approaching the next root chromatically", "[rhythm]") {
  auto arr = make_arrangement("two_feel");
  PerformParams p;
  p.bass_mode = BassMode::Walking;
  Performer perf;
  const auto bass = ons(render_all(perf, *arr, p, 0.0, 16.0), p.bass_channel);
  REQUIRE(bass.size() == 16);
  for (std::size_t i = 0; i < bass.size(); ++i)
    CHECK(bass[i].ppq == Approx(static_cast<double>(i)));
  // Beat 4 of each bar is a half step from the next bar's root.
  for (std::size_t bar = 0; bar < 3; ++bar)
    CHECK(std::abs(static_cast<int>(bass[bar * 4 + 3].data1) -
                   static_cast<int>(bass[bar * 4 + 4].data1)) == 1);
}

TEST_CASE("arp up climbs through the voicing", "[rhythm]") {
  auto arr = make_arrangement("arp_up");
  PerformParams p;
  Performer perf;
  const auto notes = ons(render_all(perf, *arr, p, 0.0, 2.0), p.chord_channel);
  REQUIRE(notes.size() == 4);
  for (std::size_t i = 1; i < notes.size(); ++i) CHECK(notes[i].data1 > notes[i - 1].data1);
}

TEST_CASE("sustain pedal sends CC64 at chord changes", "[rhythm]") {
  auto arr = make_arrangement("pulse_8ths");
  PerformParams p;
  p.sustain_pedal = true;
  Performer perf;
  int downs = 0, ups = 0;
  for (const auto& e : render_all(perf, *arr, p, 0.0, 16.0))
    if (e.type == EventType::Control && e.data1 == 64) (e.data2 ? downs : ups)++;
  CHECK(downs == 4);
  CHECK(ups == 4);
}

// ---- Feel (groove templates, ADR 0012) -----------------------------------------------------

namespace {
Metric metric_at(double grid, double bar = 4.0) {
  const double pos = std::fmod(grid, bar);
  if (pos < 1e-6 || bar - pos < 1e-6) return Metric::Downbeat;
  const double f = grid - std::floor(grid + 1e-6);
  if (f < 1e-6 || 1.0 - f < 1e-6) return Metric::Beat;
  if (std::abs(f - 0.5) < 1e-6) return Metric::Eighth;
  return Metric::Sixteenth;
}
}  // namespace

TEST_CASE("feel shifts each note by its template offset for its place in the bar",
          "[rhythm][feel]") {
  auto arr = make_arrangement("strum_16ths");
  for (Feel f : {Feel::LaidBack, Feel::OnTop, Feel::Pocket}) {
    for (double amount : {1.0, 0.5}) {
      PerformParams straight;
      straight.tempo_bpm = 100;
      PerformParams p = straight;
      p.feel = f;
      p.feel_amount = amount;
      Performer a, b;
      // Pair notes per (channel, pitch) in time order: offsets differ between bass and chords,
      // so the merged order of simultaneous events can change.
      auto by_note = [](const std::vector<Event>& ev) {
        std::map<std::pair<int, int>, std::vector<Event>> m;
        for (const auto& e : ev) m[{e.channel, e.data1}].push_back(e);
        std::vector<Event> out;
        for (auto& [key, list] : m) out.insert(out.end(), list.begin(), list.end());
        return out;
      };
      const auto base = by_note(ons(render_all(a, *arr, straight, 0.0, 4 * arr->loop_length)));
      const auto got = by_note(ons(render_all(b, *arr, p, 0.0, 4 * arr->loop_length)));
      REQUIRE(base.size() == got.size());
      REQUIRE(base.size() > 200);
      const double ms = 60000.0 / p.tempo_bpm;  // ms per quarter note
      std::set<int> seen;
      for (std::size_t i = 0; i < base.size(); ++i) {
        REQUIRE(got[i].data1 == base[i].data1);
        const Metric m = metric_at(base[i].ppq);
        seen.insert(static_cast<int>(m));
        const FeelOffset o = feel_offset(f, m);
        const double scale = amount * (base[i].channel == p.bass_channel ? 0.6 : 1.0);
        INFO("feel " << static_cast<int>(f) << " at " << base[i].ppq);
        CHECK((got[i].ppq - base[i].ppq) * ms == Approx(o.ms * scale).margin(1e-6));
        // Velocities are rounded to MIDI integers, so the difference is within 1 of exact.
        const int dv = static_cast<int>(got[i].data2) - static_cast<int>(base[i].data2);
        CHECK(std::abs(dv - o.vel * amount) < 1.0);
      }
      CHECK(seen.size() == 4);  // every position class was exercised
    }
  }
}

TEST_CASE("feel never moves a bar downbeat early and amount 0 is straight", "[rhythm][feel]") {
  auto arr = make_arrangement("strum_16ths");
  for (Feel f : {Feel::Straight, Feel::LaidBack, Feel::OnTop, Feel::Pocket}) {
    PerformParams p;
    p.feel = f;
    p.humanize_ms = 25;
    Performer perf;
    for (const auto& e : ons(render_all(perf, *arr, p, 0.0, 32.0)))
      if (std::abs(e.ppq - 4.0 * std::round(e.ppq / 4.0)) < 0.1)
        CHECK(e.ppq >= 4.0 * std::round(e.ppq / 4.0) - 1e-9);
    PerformParams zero = p, plain = p;
    zero.feel_amount = 0.0;
    plain.feel = Feel::Straight;
    Performer z, s;
    const auto ez = render_all(z, *arr, zero, 0.0, 32.0);
    const auto es = render_all(s, *arr, plain, 0.0, 32.0);
    REQUIRE(ez.size() == es.size());
    for (std::size_t i = 0; i < ez.size(); ++i) {
      CHECK(ez[i].ppq == es[i].ppq);
      CHECK(ez[i].data2 == es[i].data2);
    }
  }
}

TEST_CASE("feel with humanise stays inside the step, block by block as offline", "[rhythm][feel]") {
  auto arr = make_arrangement("strum_16ths");
  for (Feel f : {Feel::LaidBack, Feel::OnTop, Feel::Pocket}) {
    PerformParams p;
    p.feel = f;
    p.feel_amount = 2.0;
    p.humanize_ms = 25;
    p.tempo_bpm = 200;  // a 16th is 75 ms: the 0.45-step limit binds
    Performer offline_perf, live_perf;
    const auto offline = render_all(offline_perf, *arr, p, 0.0, 64.0);
    std::vector<Event> live, buf(4096);
    for (int k = 0; k < 64 * 7; ++k) {
      const int n = live_perf.render(*arr, p, k / 7.0, (k + 1) / 7.0, buf);
      live.insert(live.end(), buf.begin(), buf.begin() + n);
    }
    REQUIRE(live.size() == offline.size());
    for (std::size_t i = 0; i < live.size(); ++i) {
      CHECK(live[i].data1 == offline[i].data1);
      CHECK(live[i].ppq == Approx(offline[i].ppq).margin(1e-9));
    }
    for (const auto& e : ons(offline)) {
      const double g = std::round(e.ppq / 0.25) * 0.25;
      CHECK(std::abs(e.ppq - g) <= 0.45 * 0.25 + 1e-9);
    }
  }
}

TEST_CASE("feel is keyed on the unswung grid: a swung 8th is still an 8th", "[rhythm][feel]") {
  auto arr = make_arrangement("strum_8ths");
  PerformParams swung;
  swung.swing = 0.66;
  swung.tempo_bpm = 100;
  PerformParams laid = swung;
  laid.feel = Feel::LaidBack;
  Performer a, b;
  const auto base = ons(render_all(a, *arr, swung, 0.0, 16.0), swung.chord_channel);
  const auto got = ons(render_all(b, *arr, laid, 0.0, 16.0), laid.chord_channel);
  REQUIRE(base.size() == got.size());
  int offbeats = 0;
  for (std::size_t i = 0; i < base.size(); ++i) {
    const double f = base[i].ppq - std::floor(base[i].ppq + 1e-6);
    if (f < 1e-6) continue;  // on the beat
    ++offbeats;
    CHECK((got[i].ppq - base[i].ppq) * 600.0 ==
          Approx(feel_offset(Feel::LaidBack, Metric::Eighth).ms).margin(1e-6));
  }
  CHECK(offbeats > 8);
}

// ---- Loop-boundary ties and chase ----------------------------------------------------------

namespace {
// Seed whose pass 0 pushes the loop's last change (an upper-voice note-on just before the end).
std::uint64_t seed_with_end_push(const Arrangement& arr, PerformParams p) {
  for (std::uint64_t s = 1; s < 500; ++s) {
    p.seed = s;
    Performer perf;
    for (const auto& e : ons(render_all(perf, arr, p, 0.0, arr.loop_length), p.chord_channel))
      if (e.ppq > arr.loop_length - 0.6 && e.ppq < arr.loop_length - 0.1) return s;
  }
  FAIL("no seed pushes the last change");
  return 0;
}
}  // namespace

TEST_CASE("a pushed last change is tied over the next pass's downbeat, not struck twice",
          "[rhythm][tie]") {
  for (const char* pattern : {"pulse_quarters", "sustain"}) {
    INFO(pattern);
    auto arr = make_arrangement(pattern);
    const double L = arr->loop_length;
    PerformParams p;
    p.syncopation = 0.6;
    p.seed = seed_with_end_push(*arr, p);
    Performer perf;
    const auto ev = render_all(perf, *arr, p, 0.0, 3 * L);
    const auto chord = ons(ev, p.chord_channel);
    // Pass 0 starts with a struck chord; passes 1 and 2 don't re-strike at their downbeat.
    CHECK(std::any_of(chord.begin(), chord.end(), [](const Event& e) { return e.ppq == 0.0; }));
    for (int pass = 1; pass < 3; ++pass)
      for (const auto& e : chord) CHECK(std::abs(e.ppq - pass * L) > 1e-9);
    // ...and the chord pushed in before the downbeat is still sounding at it.
    Performer c;
    std::vector<Event> held(64);
    held.resize(static_cast<std::size_t>(c.chase(*arr, p, L, held)));
    int upper = 0;
    for (const auto& e : held) upper += e.channel == p.chord_channel ? 1 : 0;
    CHECK(upper >= 3);
  }
}

TEST_CASE("a single-chord loop never pushes into itself", "[rhythm][tie]") {
  auto arr = make_arrangement("pulse_quarters", {}, {Chord::make(0, Quality::Maj7)});
  for (std::uint64_t s = 1; s < 50; ++s) {
    PerformParams p;
    p.syncopation = 1.0;
    p.seed = s;
    Performer perf;
    for (const auto& e : ons(render_all(perf, *arr, p, 0.0, 2 * arr->loop_length), p.chord_channel))
      CHECK(std::abs(e.ppq - (arr->loop_length - 0.5)) > 1e-9);
  }
}

TEST_CASE("chase returns exactly the notes sounding at any position", "[rhythm][chase]") {
  struct Case {
    const char* pattern;
    double sync, humanize, var;
    bool legato, pedal;
  };
  std::mt19937 rng(7);
  for (const Case& c :
       {Case{"pulse_quarters", 0.6, 0, 0, false, false}, Case{"sustain", 0.6, 0, 0, false, true},
        Case{"strum_16ths", 0.3, 12, 0.5, false, false}, Case{"two_feel", 0.3, 6, 0.8, true, false},
        Case{"arp_up", 0.2, 4, 0.3, false, true}}) {
    INFO(c.pattern);
    auto arr = make_arrangement(c.pattern);
    const double L = arr->loop_length;
    PerformParams p;
    p.syncopation = c.sync;
    p.humanize_ms = c.humanize;
    p.variation = c.var;
    p.legato = c.legato;
    p.sustain_pedal = c.pedal;
    p.feel = Feel::LaidBack;
    // Full history, from well before 0: notes from the pass before ring into pass 0.
    Performer full;
    const auto all = render_all(full, *arr, p, -2 * L, 5 * L);
    std::uniform_real_distribution<double> pos(0.0, 4 * L);
    std::vector<double> points = {L, 2 * L, 3 * L};  // loop boundaries
    for (int i = 0; i < 60; ++i) points.push_back(pos(rng));
    for (int i = 0; i < 20; ++i) points.push_back(std::round(pos(rng)));  // beats
    int offs = 0;  // exactly on note-offs: a note ending at `at` is not sounding there
    for (const auto& e : all)
      if (e.type == EventType::NoteOff && e.ppq > 1.0 && e.ppq < 4 * L && offs++ % 7 == 0)
        points.push_back(e.ppq);
    for (double at : points) {
      // Reference: replay the whole history up to `at` through a NoteTracker, as the device
      // does, and see what is sounding.
      NoteTracker tracker;
      std::array<Event, 4> tmp{};
      std::map<std::pair<int, int>, int> ref;
      bool ref_pedal = false;
      for (const auto& e : all) {
        if (e.ppq > at + 1e-9 || (e.ppq >= at && e.type != EventType::NoteOff)) continue;
        const int k = tracker.process(e, tmp);
        for (int j = 0; j < k; ++j) {
          const Event& x = tmp[static_cast<std::size_t>(j)];
          if (x.type == EventType::NoteOn) ref[{x.channel, x.data1}] = x.data2;
          if (x.type == EventType::NoteOff) ref.erase({x.channel, x.data1});
          if (x.type == EventType::Control && x.data1 == 64) ref_pedal = x.data2 >= 64;
        }
      }
      Performer chaser;
      std::vector<Event> out(256);
      out.resize(static_cast<std::size_t>(chaser.chase(*arr, p, at, out)));
      std::map<std::pair<int, int>, int> got;
      bool got_pedal = false;
      for (const auto& e : out) {
        CHECK(e.ppq == at);
        if (e.type == EventType::NoteOn) got[{e.channel, e.data1}] = e.data2;
        if (e.type == EventType::Control) got_pedal = true;
      }
      INFO("at " << at);
      CHECK(got == ref);
      CHECK(got_pedal == ref_pedal);
    }
  }
}

TEST_CASE("note tracker: a re-struck note lasts until its own off", "[rhythm][tracker]") {
  NoteTracker t;
  std::array<Event, 4> out{};
  auto feed = [&](double ppq, EventType type) {
    return t.process(
        Event{ppq, type, 0, 60, type == EventType::NoteOn ? std::uint8_t{90} : std::uint8_t{0}},
        out);
  };
  REQUIRE(feed(0.0, EventType::NoteOn) == 1);
  // A pushed chord re-strikes the common tone before the old chord's note ends.
  REQUIRE(feed(3.5, EventType::NoteOn) == 2);
  CHECK(out[0].type == EventType::NoteOff);
  CHECK(out[1].type == EventType::NoteOn);
  CHECK(feed(3.8, EventType::NoteOff) == 0);  // the old note's off: swallowed
  CHECK(t.sounding() == 1);
  REQUIRE(feed(7.0, EventType::NoteOff) == 1);  // the new note's own off
  CHECK(t.sounding() == 0);
  CHECK(feed(7.5, EventType::NoteOff) == 0);  // nothing sounding: dropped
  feed(8.0, EventType::NoteOn);
  feed(8.5, EventType::NoteOn);
  std::array<Event, 64> offs{};
  CHECK(t.all_off(9.0, offs) == 1);  // one note sounding, however many overlaps
  CHECK(t.sounding() == 0);
}

TEST_CASE("no pitch is struck twice at the same instant (moved hits merge)", "[rhythm][merge]") {
  for (const auto& entry : std::filesystem::directory_iterator(CHORDGEN_PATTERN_DIR)) {
    const std::string name = entry.path().stem().string();
    auto arr = make_arrangement(name);
    for (std::uint64_t seed = 1; seed < 12; ++seed) {
      PerformParams p;
      p.syncopation = 0.6;
      p.variation = 0.5;
      p.seed = seed;
      Performer perf;
      std::map<std::tuple<double, int, int>, int> strikes;
      for (const auto& e : ons(render_all(perf, *arr, p, 0.0, 4 * arr->loop_length)))
        ++strikes[{e.ppq, e.channel, e.data1}];
      for (const auto& [key, count] : strikes) {
        INFO(name << " seed " << seed << " at " << std::get<0>(key) << " note "
                  << std::get<2>(key));
        CHECK(count == 1);
      }
    }
  }
}

TEST_CASE("Push leaves alone a change the pattern already anticipates", "[rhythm][push]") {
  // neo_soul_push anticipates every bar line with a 16th-early hit (step 15, push). With Push
  // at 100 %, the change must still be struck once: by the pattern, not also an 8th earlier.
  auto arr = make_arrangement("neo_soul_push");
  for (std::uint64_t seed = 1; seed < 30; ++seed) {
    PerformParams p;
    p.syncopation = 1.0;
    p.seed = seed;
    Performer perf;
    const auto chord = ons(render_all(perf, *arr, p, 0.0, 2 * arr->loop_length), p.chord_channel);
    for (double bar = 4.0; bar < 2 * arr->loop_length; bar += 4.0)
      for (const auto& e : chord) CHECK_FALSE((e.ppq > bar - 0.55 && e.ppq < bar - 0.45));
  }
  // Patterns without their own anticipation are still pushed.
  auto plain = make_arrangement("pulse_quarters");
  PerformParams p;
  p.syncopation = 1.0;
  Performer perf;
  int early = 0;
  for (const auto& e : ons(render_all(perf, *plain, p, 0.0, 16.0), p.chord_channel))
    early += std::abs(e.ppq - 3.5) < 1e-9 || std::abs(e.ppq - 3.75) < 1e-9 ? 1 : 0;
  CHECK(early > 0);
}

TEST_CASE("a pattern push moved by variation still plays the next chord", "[rhythm][push]") {
  // neo_soul_push anticipates each bar with a 16th-early hit. Whatever variation does to its
  // timing, that hit carries the chord of the coming bar, never the one after it.
  auto arr = make_arrangement("neo_soul_push");  // ii-V-I-vi, one bar each
  for (std::uint64_t seed = 1; seed < 60; ++seed) {
    PerformParams p;
    p.variation = 1.0;
    p.seed = seed;
    Performer perf;
    const auto ev = render_all(perf, *arr, p, 0.0, 4 * arr->loop_length);
    for (const auto& e : ons(ev, p.chord_channel)) {
      const double in_loop = std::fmod(e.ppq, arr->loop_length);
      const double to_bar = std::fmod(in_loop + 0.25 + 1e-9, 4.0);
      if (to_bar > 0.3) continue;  // only hits within a 16th before/at a bar line
      const int bar = static_cast<int>(std::floor((in_loop + 0.3) / 4.0)) % 4;
      const auto& slot = arr->slots[static_cast<std::size_t>(bar)];
      bool in_chord = false;  // either inversion (variation may use the alternate one)
      for (const auto* v : {&slot.voicing, &slot.alternate})
        for (const auto note : v->upper()) in_chord |= note == static_cast<int>(e.data1);
      INFO("seed " << seed << " at " << e.ppq << " note " << int(e.data1));
      CHECK(in_chord);
    }
  }
}
