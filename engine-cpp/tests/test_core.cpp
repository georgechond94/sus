#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include "generator/taste.hpp"
#include "tests/temp_dir.hpp"

#include "core/json.hpp"
#include "device/core.hpp"
#include "device/expression.hpp"
#include "voicing/tones.hpp"

using namespace chordgen;
using namespace chordgen::device;

namespace {

Resources resources(bool with_model) {
  const std::filesystem::path golden(CHORDGEN_GOLDEN_DIR);
  Resources r;
  if (with_model) r.model_dir = golden / "tiny_export";
  r.markov_json = golden / "markov_tiny.json";
  r.rhythm_json = golden / "rhythm_tiny.json";
  r.patterns_dir = CHORDGEN_PATTERN_DIR;
  return r;
}

// Plays `beats` of transport in small blocks; returns the note-ons.
// Sequencer mode (follows the host transport), so the progression plays without keys.
std::vector<rhythm::Event> play(DeviceCore& core, double from, double beats) {
  core.set_param(P::PlayMode, 2);
  std::vector<rhythm::Event> buf(4096), ons;
  for (double b = from; b < from + beats - 1e-9; b += 0.125) {
    const int n = core.process({b, b + 0.125, true, 120.0}, buf);
    for (int i = 0; i < n; ++i)
      if (buf[static_cast<std::size_t>(i)].type == rhythm::EventType::NoteOn)
        ons.push_back(buf[static_cast<std::size_t>(i)]);
  }
  return ons;
}

}  // namespace

TEST_CASE("core: generates with the model, publishes, and the player plays it", "[core]") {
  DeviceCore core(resources(true));
  CHECK(core.snapshot().model_loaded);
  core.set_param(P::Chords, 4);
  core.request(kGenerate);
  core.wait_idle();
  const auto snap = core.snapshot();
  REQUIRE(snap.chords.size() == 4);
  CHECK_FALSE(snap.fallback);
  CHECK(snap.serial >= 1);
  int total = 0;  // natural harmonic rhythm by default: whole bars (ADR 0010)
  for (const auto& c : snap.chords) {
    REQUIRE(c.chord.duration().has_value());
    total += *c.chord.duration();
    CHECK_FALSE(c.symbol.empty());
  }
  CHECK(total % 16 == 0);
  const auto ons = play(core, 0.0, 8.0);
  CHECK(ons.size() >= 4);
}

TEST_CASE("core: without a model the Markov fallback generates, with data rhythms", "[core]") {
  DeviceCore core(resources(false));
  CHECK_FALSE(core.snapshot().model_loaded);
  core.set_param(P::Chords, 4);
  core.request(kGenerate);
  core.wait_idle();
  // Seeds are random per generation, so check every pattern the tiny table could give:
  // its 4-chord patterns in 4 bars (two, plus a jazz one) and in 2 bars (rare: count 1).
  const std::set<std::vector<int>> table = {
      {16, 16, 16, 16}, {16, 8, 8, 32}, {8, 8, 16, 32}, {8, 8, 8, 8}};
  for (int i = 0; i < 20; ++i) {
    if (i > 0) {
      core.request(kGenerate);
      core.wait_idle();
    }
    const auto snap = core.snapshot();
    REQUIRE(snap.chords.size() == 4);
    CHECK(snap.fallback);
    std::vector<int> lengths;
    for (const auto& c : snap.chords) lengths.push_back(c.chord.duration().value_or(0));
    INFO("generation " << i);
    CHECK(table.count(lengths) == 1);
  }
}

TEST_CASE("core: re-roll keeps locked chords and their edits", "[core]") {
  DeviceCore core(resources(true));
  core.set_param(P::Chords, 5);
  core.request(kGenerate);
  core.wait_idle();
  const auto first = core.snapshot();
  core.set_lock(1, true);
  core.set_lock(3, true);
  voicing::ChordOverride o;
  o.shift = 1;
  core.set_override(1, o);
  core.wait_idle();
  for (int i = 0; i < 4; ++i) {
    core.request(kReroll);
    core.wait_idle();
    const auto s = core.snapshot();
    REQUIRE(s.chords.size() == 5);
    CHECK(s.chords[1].chord == first.chords[1].chord);
    CHECK(s.chords[3].chord == first.chords[3].chord);
    CHECK(s.chords[1].locked);
    CHECK(s.chords[1].override_.shift == 1);
    CHECK(s.seed != first.seed);
  }
}

TEST_CASE("core: a voicing parameter re-voices without changing the chords or restarting",
          "[core]") {
  DeviceCore core(resources(false));
  core.request(kGenerate);
  core.wait_idle();
  const auto before = core.snapshot();
  play(core, 0.0, 6.0);
  core.set_param(P::VoicingStyle, 0);  // close
  core.wait_idle();
  const auto after = core.snapshot();
  CHECK(after.serial == before.serial + 1);
  REQUIRE(after.chords.size() == before.chords.size());
  for (std::size_t i = 0; i < after.chords.size(); ++i)
    CHECK(after.chords[i].chord == before.chords[i].chord);
  // A rhythm parameter applies live: nothing is re-published.
  core.set_param(P::Swing, 60);
  core.wait_idle();
  CHECK(core.snapshot().serial == after.serial);
}

TEST_CASE("core: save and load restore the progression, edits and parameters", "[core]") {
  std::string saved;
  Snapshot a;
  std::vector<rhythm::Event> played_a;
  {
    DeviceCore core(resources(true));
    core.set_param(P::Chords, 6);
    core.set_param(P::Key, 7);
    core.set_param(P::Pattern, 1);
    core.request(kGenerate);
    core.wait_idle();
    core.set_lock(2, true);
    voicing::ChordOverride o;
    o.bass = voicing::BassChoice::Third;
    core.set_override(4, o);
    core.wait_idle();
    a = core.snapshot();
    saved = core.save();
    played_a = play(core, 0.0, 16.0);
  }
  DeviceCore other(resources(true));
  other.load(saved);
  other.wait_idle();
  const auto b = other.snapshot();
  REQUIRE(b.chords.size() == a.chords.size());
  for (std::size_t i = 0; i < a.chords.size(); ++i) {
    CHECK(b.chords[i].chord == a.chords[i].chord);
    CHECK(b.chords[i].symbol == a.chords[i].symbol);
    CHECK(b.chords[i].locked == a.chords[i].locked);
    CHECK(b.chords[i].override_.bass == a.chords[i].override_.bass);
  }
  CHECK(b.seed == a.seed);
  CHECK(other.param(P::Key) == 7.0f);
  CHECK(other.param(P::Pattern) == 1.0f);
  // Same notes at the same times.
  const auto played_b = play(other, 0.0, 16.0);
  REQUIRE(played_a.size() > 8);
  REQUIRE(played_b.size() == played_a.size());
  for (std::size_t i = 0; i < played_a.size(); ++i) {
    CHECK(played_b[i].ppq == played_a[i].ppq);
    CHECK(played_b[i].data1 == played_a[i].data1);
  }
  CHECK_THROWS(other.load("{\"format\":\"something else\"}"));
}

TEST_CASE("core: the audio thread keeps running while the worker generates", "[core]") {
  DeviceCore core(resources(true));
  core.request(kGenerate);
  core.wait_idle();
  std::vector<rhythm::Event> buf(4096);
  double b = 0.0;
  for (int i = 0; i < 30; ++i) {
    core.request(i % 2 ? kGenerate : kReroll);
    for (int k = 0; k < 50; ++k, b += 0.05) core.process({b, b + 0.05, true, 120.0}, buf);
  }
  core.wait_idle();
  CHECK(core.snapshot().serial >= 2);
}

TEST_CASE("core: a set restored while a generation runs wins", "[core]") {
  std::string saved;
  Snapshot a;
  {
    DeviceCore src(resources(false));
    src.set_param(P::Chords, 3);
    src.request(kGenerate);
    src.wait_idle();
    a = src.snapshot();
    saved = src.save();
  }
  DeviceCore core(resources(false));
  core.set_param(P::Chords, 7);
  bool once = true;
  core.set_before_commit([&] {
    if (once) core.load(saved);  // lands between the generation and its commit
    once = false;
  });
  core.request(kGenerate);
  core.wait_idle();
  const auto s = core.snapshot();
  REQUIRE(s.chords.size() == a.chords.size());
  for (std::size_t i = 0; i < a.chords.size(); ++i) CHECK(s.chords[i].chord == a.chords[i].chord);
}

TEST_CASE("core: a lock made while a re-roll runs is kept", "[core]") {
  DeviceCore core(resources(false));
  core.set_param(P::Chords, 6);
  for (int trial = 0; trial < 5; ++trial) {
    core.set_before_commit({});
    core.request(kGenerate);
    core.wait_idle();
    const auto first = core.snapshot();
    bool once = true;
    core.set_before_commit([&] {
      if (once) core.set_lock(2, true);  // lands between the re-roll and its commit
      once = false;
    });
    core.request(kReroll);
    core.wait_idle();
    const auto s = core.snapshot();
    CHECK(s.chords[2].locked);
    CHECK(s.chords[2].chord == first.chords[2].chord);
    CHECK(s.serial > first.serial);  // the re-roll still happened, on top of the lock
    core.set_lock(2, false);
  }
}

TEST_CASE("core: restore wins over a generate queued before it", "[core]") {
  std::string saved;
  Snapshot a;
  {
    DeviceCore src(resources(false));
    src.set_param(P::Chords, 3);
    src.request(kGenerate);
    src.wait_idle();
    a = src.snapshot();
    saved = src.save();
  }
  DeviceCore core(resources(false));
  core.set_param(P::Chords, 7);
  core.set_before_commit([] {});
  for (int i = 0; i < 20; ++i) {
    core.request(kGenerate);
    core.load(saved);
    core.wait_idle();
    const auto s = core.snapshot();
    REQUIRE(s.chords.size() == a.chords.size());
    CHECK(s.chords[0].chord == a.chords[0].chord);
  }
}

TEST_CASE("core: slot keys from the host play chords, in sequencer and slot mode", "[core]") {
  DeviceCore core(resources(false));
  core.set_param(P::Chords, 4);
  core.request(kGenerate);
  core.wait_idle();
  std::vector<rhythm::Event> buf(4096);
  auto ons = [&](const Transport& t) {
    int count = 0;
    const int n = core.process(t, buf);
    for (int i = 0; i < n; ++i)
      count += buf[static_cast<std::size_t>(i)].type == rhythm::EventType::NoteOn ? 1 : 0;
    return count;
  };
  core.set_param(P::PlayMode, 2);
  // Stopped: a key sounds its chord while held; released, it stops.
  CHECK(ons({0.0, 0.1, false, 120.0}) == 0);
  core.note_in(61, 100);  // C#3: chord 2
  CHECK(ons({0.1, 0.2, false, 120.0}) >= 3);
  core.note_in(61, 0);
  ons({0.2, 0.3, false, 120.0});
  // Slot mode while playing: silent until a key is held.
  core.set_param(P::PlayMode, 0);
  int heard = 0;
  for (double b = 0; b < 8.0; b += 0.125) heard += ons({b, b + 0.125, true, 120.0});
  CHECK(heard == 0);
  core.note_in(60, 90);
  for (double b = 8.0; b < 12.0; b += 0.125) heard += ons({b, b + 0.125, true, 120.0});
  CHECK(heard >= 3);
}

TEST_CASE("core: by default a held key plays the progression, with the transport stopped",
          "[core]") {
  DeviceCore core(resources(false));
  CHECK(core.param(P::PlayMode) == 4.0f);  // progression
  core.set_param(P::Chords, 4);
  core.request(kGenerate);
  core.wait_idle();
  std::vector<rhythm::Event> buf(4096);
  int heard = 0;
  for (double b = 0; b < 4.0; b += 0.125) heard += core.process({b, b + 0.125, true, 120.0}, buf);
  CHECK(heard == 0);  // the host playing alone does nothing in this mode
  core.note_in(60, 100);
  std::set<int> bass;
  int total = 0;
  for (int block = 0; block < 2000; ++block) {  // 2000 x 1/32 beat = 62.5 beats, host stopped
    const int n = core.process({5.0, 5.0 + 1.0 / 32, false, 120.0}, buf);
    for (int i = 0; i < n; ++i) {
      const auto& e = buf[static_cast<std::size_t>(i)];
      if (e.type != rhythm::EventType::NoteOn) continue;
      ++total;
      if (e.channel == 1) bass.insert(e.data1 % 12);
    }
  }
  CHECK(total > 16);
  CHECK(bass.size() >= 2);  // the chords change: the bass moves through the progression
}

TEST_CASE("core: the chord strip shows the key being heard", "[core]") {
  DeviceCore core(resources(false));
  core.set_param(P::Key, 0);
  core.set_param(P::Chords, 4);
  core.request(kGenerate);
  core.wait_idle();
  const auto idle = core.snapshot();
  CHECK(idle.sounding_tonic == 0);
  CHECK_FALSE(idle.transposed);
  std::vector<rhythm::Event> buf(4096);
  core.note_in(62, 100);  // D3: the progression in D
  core.process({0, 0.03, false, 120.0}, buf);
  const auto playing = core.snapshot();
  CHECK(playing.sounding_tonic == 2);
  CHECK(playing.transposed);
  REQUIRE(playing.chords.size() == idle.chords.size());
  CHECK(playing.chords[0].chord == idle.chords[0].chord);  // same chords, other names
  core.note_in(62, 0);
  core.process({0, 0.03, false, 120.0}, buf);
  CHECK(core.snapshot().sounding_tonic == 0);
}

// ---- M8: key zones ------------------------------------------------------------------------

namespace {

// One block of host time with the keys sent since the last; returns its events.
std::vector<rhythm::Event> block(DeviceCore& core, double at, bool playing = false) {
  std::vector<rhythm::Event> buf(4096);
  const int n = core.process({at, at + 0.0625, playing, 120.0}, buf);
  buf.resize(static_cast<std::size_t>(n));
  return buf;
}

std::vector<Chord> chords_of(const Snapshot& s) {
  std::vector<Chord> out;
  for (const auto& c : s.chords) out.push_back(c.chord);
  return out;
}

}  // namespace

TEST_CASE("key switches: C1 re-rolls the unlocked chords", "[core][m8]") {
  DeviceCore core(resources(true));
  core.set_param(P::Chords, 4);
  core.request(kGenerate);
  core.wait_idle();
  core.set_lock(0, true);
  core.set_lock(2, true);
  const auto first = core.snapshot();
  bool changed = false;
  for (int i = 0; i < 6 && !changed; ++i) {
    core.note_in(36, 100);  // C1
    block(core, 0.0);
    core.note_in(36, 0);
    block(core, 0.0);
    core.wait_idle();
    const auto s = core.snapshot();
    REQUIRE(s.chords.size() == 4);
    CHECK(s.chords[0].chord == first.chords[0].chord);
    CHECK(s.chords[2].chord == first.chords[2].chord);
    CHECK(s.chords[0].locked);
    changed =
        s.chords[1].chord != first.chords[1].chord || s.chords[3].chord != first.chords[3].chord;
  }
  CHECK(changed);
}

TEST_CASE("key switches: D1 / E1 step through the generation's alternatives", "[core][m8]") {
  for (const bool model : {true, false}) {
    INFO((model ? "model" : "fallback"));
    DeviceCore core(resources(model));
    core.set_param(P::Chords, 4);
    core.request(kGenerate);
    core.wait_idle();
    const auto s0 = core.snapshot();
    REQUIRE(s0.options >= 2);
    CHECK(s0.option == 0);
    const std::uint64_t serial = s0.serial;
    core.note_in(38, 100);  // D1: next
    block(core, 0.0);
    core.wait_idle();
    const auto s1 = core.snapshot();
    CHECK(s1.option == 1);
    CHECK(chords_of(s1) != chords_of(s0));
    CHECK(s1.serial > serial);       // published: it plays from the next bar
    CHECK(s1.version > s0.version);  // the strip redraws
    core.note_in(40, 100);           // E1: previous
    block(core, 0.0);
    core.wait_idle();
    CHECK(core.snapshot().option == 0);
    CHECK(chords_of(core.snapshot()) == chords_of(s0));
    core.note_in(40, 100);  // wraps around to the last
    block(core, 0.0);
    core.wait_idle();
    CHECK(core.snapshot().option == s0.options - 1);
  }
}

TEST_CASE("key switches: an alternative after new locks re-rolls around them instead",
          "[core][m8]") {
  DeviceCore core(resources(true));
  core.set_param(P::Chords, 4);
  core.request(kGenerate);
  core.wait_idle();
  core.set_lock(1, true);
  const auto locked = core.snapshot();
  core.note_in(38, 100);
  block(core, 0.0);
  core.wait_idle();
  const auto s = core.snapshot();
  CHECK(s.chords[1].chord == locked.chords[1].chord);  // the new lock holds
  CHECK(s.chords[1].locked);
  CHECK(s.option == 0);  // a fresh generation (re-roll), not a stale alternative
}

TEST_CASE("key switches: F1 locks the playing chord, G1 toggles latch, A1 silences", "[core][m8]") {
  DeviceCore core(resources(false));
  core.set_param(P::Chords, 4);
  core.set_param(P::HarmonicRhythm, 0);  // even: a bar per chord
  core.set_param(P::PlayMode, 2);        // sequencer
  core.request(kGenerate);
  core.wait_idle();
  for (double b = 0; b < 5.0; b += 0.0625) block(core, b, true);  // into bar 2
  CHECK(core.snapshot().playing == 1);
  core.note_in(41, 100);  // F1
  block(core, 5.0, true);
  core.wait_idle();
  auto s = core.snapshot();
  CHECK(s.chords[1].locked);
  CHECK_FALSE(s.chords[0].locked);
  core.note_in(41, 100);  // again: unlocks
  block(core, 5.0625, true);
  core.wait_idle();
  CHECK_FALSE(core.snapshot().chords[1].locked);
  CHECK(core.param(P::Latch) == 0.0f);
  core.note_in(43, 100);  // G1
  block(core, 5.125, true);
  CHECK(core.param(P::Latch) == 1.0f);
  core.note_in(43, 100);
  block(core, 5.1875, true);
  CHECK(core.param(P::Latch) == 0.0f);
  // A1: every sounding note off at the block start.
  core.note_in(45, 100);
  const auto ev = block(core, 5.25, true);
  int offs = 0;
  for (const auto& e : ev)
    if (e.ppq == 5.25) {
      CHECK(e.type != rhythm::EventType::NoteOn);
      offs += e.type == rhythm::EventType::NoteOff ? 1 : 0;
    }
  CHECK(offs >= 3);
}

TEST_CASE("key zones: C2-B2 is the bass, C3 up plays chords; off, every key is a chord key",
          "[core][m8]") {
  DeviceCore core(resources(false));
  core.set_param(P::Chords, 4);
  core.request(kGenerate);
  core.wait_idle();
  std::set<int> bass;
  core.note_in(50, 100);  // D2: bass override, no chord yet
  for (const auto& e : block(core, 0.0)) CHECK(e.type != rhythm::EventType::NoteOn);
  core.note_in(60, 100);  // C3: the progression plays, over a D bass
  for (int i = 0; i < 64; ++i)
    for (const auto& e : block(core, 0.0))
      if (e.type == rhythm::EventType::NoteOn && e.channel == 1) bass.insert(e.data1 % 12);
  CHECK(bass == std::set<int>{2});
  core.note_in(60, 0);
  core.note_in(50, 0);
  block(core, 0.0);
  // Zones off: D2 is a chord key (the progression a seventh lower).
  core.set_param(P::KeyZones, 0);
  core.note_in(50, 100);
  int ons = 0;
  for (int i = 0; i < 16; ++i)
    for (const auto& e : block(core, 0.0)) ons += e.type == rhythm::EventType::NoteOn ? 1 : 0;
  CHECK(ons >= 3);
  CHECK(core.snapshot().sounding_tonic == 2);
  // C1 is a chord key too, not a re-roll.
  const auto before = chords_of(core.snapshot());
  core.note_in(36, 100);
  block(core, 0.0);
  core.wait_idle();
  CHECK(chords_of(core.snapshot()) == before);
}

TEST_CASE("alternatives survive save and load", "[core][m8]") {
  DeviceCore a(resources(true));
  a.set_param(P::Chords, 4);
  a.request(kGenerate);
  a.wait_idle();
  a.note_in(38, 100);
  block(a, 0.0);
  a.wait_idle();
  const auto saved = a.snapshot();
  DeviceCore b(resources(true));
  b.load(a.save());
  b.wait_idle();
  const auto s = b.snapshot();
  CHECK(s.options == saved.options);
  CHECK(s.option == 1);
  CHECK(chords_of(s) == chords_of(saved));
  b.note_in(40, 100);  // back to the first, as generated
  block(b, 0.0);
  b.wait_idle();
  CHECK(b.snapshot().option == 0);
}

// ---- M8: expression -----------------------------------------------------------------------

namespace {

// A known progression (C Am Dm7 G7, a bar each) with a fixed seed, loaded as a saved state,
// with humanised timing and pushes off: expression tests then hear exactly what they expect.
const std::vector<Chord>& known() {
  static const std::vector<Chord> k = {Chord::make(0, Quality::Maj, {}, std::nullopt, 16),
                                       Chord::make(9, Quality::Min, {}, std::nullopt, 16),
                                       Chord::make(2, Quality::Min7, {}, std::nullopt, 16),
                                       Chord::make(7, Quality::Dom7, {}, std::nullopt, 16)};
  return k;
}

void use_known(DeviceCore& core) {
  core.set_param(P::Chords, 4);
  core.set_param(P::HarmonicRhythm, 0);
  core.set_param(P::HumanizeMs, 0);
  core.set_param(P::HumanizeVel, 0);
  core.set_param(P::Syncopation, 0);  // no pushed changes: chords strike on their bar lines
  core.request(kGenerate);
  core.wait_idle();
  auto j = nlohmann::json::parse(core.save());
  for (std::size_t i = 0; i < 4; ++i) j["chords"][i]["chord"] = chord_to_json(known()[i]);
  j["options"] = nlohmann::json::array();
  j["seed"] = 1234;
  core.load(j.dump());
  core.wait_idle();
}

struct Heard {
  std::vector<rhythm::Event> ons;
  int offs = 0;
};

// Blocks of 1/16 beat over [from, to); progression mode runs on its own clock (host stopped).
Heard listen(DeviceCore& core, double from, double to, bool playing) {
  Heard h;
  std::vector<rhythm::Event> buf(4096);
  for (double b = from; b < to - 1e-9; b += 0.0625) {
    const int n = core.process({b, b + 0.0625, playing, 120.0}, buf);
    for (int i = 0; i < n; ++i) {
      const auto& e = buf[static_cast<std::size_t>(i)];
      if (e.type == rhythm::EventType::NoteOn) h.ons.push_back(e);
      if (e.type == rhythm::EventType::NoteOff) ++h.offs;
    }
  }
  return h;
}

std::set<int> pcs(const std::vector<rhythm::Event>& ons, double from, double to, int channel) {
  std::set<int> out;
  for (const auto& e : ons)
    if (e.ppq >= from - 1e-9 && e.ppq < to - 1e-9 && e.channel == channel) out.insert(e.data1 % 12);
  return out;
}

// Upper-voice span and mean pitch of each strike (note-ons at one time) on the chord channel.
std::pair<double, double> shape(const std::vector<rhythm::Event>& ons) {
  std::map<double, std::vector<int>> by_time;
  for (const auto& e : ons)
    if (e.channel == 0) by_time[e.ppq].push_back(e.data1);
  double span = 0, mean = 0;
  int n = 0, notes = 0;
  for (const auto& [t, v] : by_time) {
    if (v.size() < 3) continue;
    span += *std::max_element(v.begin(), v.end()) - *std::min_element(v.begin(), v.end());
    for (int x : v) mean += x;
    notes += static_cast<int>(v.size());
    ++n;
  }
  return {n ? span / n : 0.0, notes ? mean / notes : 0.0};
}

// A pass of the progression from a progression-mode press of C3 at `velocity`.
std::pair<double, double> pressed(DeviceCore& core, int velocity) {
  core.note_in(60, static_cast<std::uint8_t>(velocity));
  const auto h = listen(core, 0, 16, false);
  core.note_in(60, 0);
  listen(core, 0, 0.5, false);
  return shape(h.ons);
}

}  // namespace

TEST_CASE("velocity: harder playing voices wider (spread) or higher (brightness); off: same",
          "[core][m8]") {
  DeviceCore core(resources(false));
  use_known(core);
  REQUIRE(core.param(P::PlayMode) == 4.0f);
  CHECK(core.param(P::VelocityTarget) == 1.0f);  // spread by default
  const auto soft = pressed(core, 10);
  const auto mid = pressed(core, 90);
  const auto hard = pressed(core, 127);
  CHECK(mid.first - soft.first >= 4.0);  // closed when soft
  CHECK(hard.first - mid.first >= 4.0);  // opened when hard
  core.set_param(P::VelocityTarget, 2);  // brightness
  core.wait_idle();
  const auto dark = pressed(core, 10);
  const auto plain = pressed(core, 90);
  const auto bright = pressed(core, 127);
  CHECK(plain.second - dark.second >= 4.0);    // lower when soft
  CHECK(bright.second - plain.second >= 4.0);  // higher when hard
  core.set_param(P::VelocityTarget, 0);        // off: velocity is only loudness
  core.wait_idle();
  CHECK(pressed(core, 10) == pressed(core, 127));
}

TEST_CASE("mod wheel: tension climbs with the wheel, at the next chord change, chords kept",
          "[core][m8]") {
  DeviceCore core(resources(false));
  use_known(core);
  core.set_param(P::PlayMode, 2);
  const auto written = core.snapshot();
  const auto plain = listen(core, 0, 16, true);
  core.control_in(1, 127);
  core.wait_idle();
  CHECK(core.snapshot().tension == 4);
  CHECK(core.snapshot().version > written.version);
  for (std::size_t i = 0; i < written.chords.size(); ++i)  // the strip keeps what is written
    CHECK(core.snapshot().chords[i].chord == written.chords[i].chord);
  const auto rich = listen(core, 16, 34, true);
  // Nothing re-struck mid-chord: every strike of the second pass is one the first pass had
  // too (same rhythm; humanised timing moves each by a few ms).
  for (const auto& e : rich.ons) {
    if (e.ppq >= 32) continue;
    INFO("on " << e.ppq);
    CHECK(std::any_of(plain.ons.begin(), plain.ons.end(),
                      [&](const rhythm::Event& f) { return std::abs(f.ppq + 16 - e.ppq) < 0.05; }));
  }
  int changed = 0;
  for (int k = 0; k < 4; ++k) {  // each chord of the second pass vs the first
    const auto a = pcs(plain.ons, 4.0 * k, 4.0 * k + 4, 0);
    const auto b = pcs(rich.ons, 16 + 4.0 * k, 16 + 4.0 * k + 4, 0);
    changed += a != b ? 1 : 0;
  }
  CHECK(changed >= 3);
  // The depth scales the wheel live: half depth, half the tension.
  core.set_param(P::ModDepth, 50);
  core.wait_idle();
  CHECK(core.snapshot().tension == 2);
  core.set_param(P::ModDepth, 100);
  core.wait_idle();
  CHECK(core.snapshot().tension == 4);
  // Wheel back down: as written again.
  core.control_in(1, 0);
  core.wait_idle();
  CHECK(core.snapshot().tension == 0);
  const auto back = listen(core, 34, 64, true);
  for (int k = 0; k < 4; ++k)
    CHECK(pcs(back.ons, 48 + 4.0 * k, 52 + 4.0 * k, 0) == pcs(plain.ons, 4.0 * k, 4.0 * k + 4, 0));
  // Depth 0: the wheel does nothing.
  core.set_param(P::ModDepth, 0);
  core.control_in(1, 127);
  core.wait_idle();
  CHECK(core.snapshot().tension == 0);
}

TEST_CASE("bend: one gesture reharmonises the next chord once", "[core][m8]") {
  DeviceCore core(resources(false));
  use_known(core);
  core.set_param(P::PlayMode, 2);
  REQUIRE(core.param(P::BassMode) == 0.0f);  // root
  core.set_param(P::BassInversions, 0);      // the bass names the chord
  core.wait_idle();
  const std::vector<Chord>& chords = known();  // C Am Dm7 G7
  const Chord sub = bend_substitute(chords, 1, 1, true);
  REQUIRE(sub.degree() == 9);  // Am becomes A7, V7 of Dm7
  REQUIRE(sub.quality() == Quality::Dom7);
  const int root = sub.degree();
  listen(core, 0, 1, true);  // chord 1 playing
  REQUIRE(core.snapshot().playing == 0);
  core.bend_in(1.0);
  core.wait_idle();
  auto h = listen(core, 1, 4.5, true);
  core.wait_idle();  // the chord-2 program is playing: the worker queues the way back
  const auto rest = listen(core, 4.5, 24, true);
  h.ons.insert(h.ons.end(), rest.ons.begin(), rest.ons.end());
  const auto bass_of = [&](double from) { return pcs(h.ons, from, from + 4, 1); };
  CHECK(bass_of(4) == std::set<int>{root});  // chord 2 became V7 of chord 3
  const auto upper = pcs(h.ons, 4, 8, 0);
  CHECK(upper.count((root + 4) % 12) == 1);   // its third
  CHECK(upper.count((root + 10) % 12) == 1);  // and seventh
  const int written_bass = chords[1].bass().value_or(chords[1].degree());
  CHECK(bass_of(20) == std::set<int>{written_bass});  // next pass: as written
  const int sharp = (root + 4) % 12;                  // C#: in A7, not in Am
  CHECK(pcs(h.ons, 20, 24, 0).count(sharp) == 0);
  CHECK(bass_of(8) == std::set<int>{chords[2].bass().value_or(chords[2].degree())});
  // Holding the wheel up is not a new gesture (during chord 1, so a gesture would turn chord
  // 2 into A7 again); back to the centre re-arms it.
  listen(core, 24, 32.5, true);
  core.bend_in(0.9);
  core.wait_idle();
  const auto held = listen(core, 32.5, 40, true);
  CHECK(pcs(held.ons, 36, 40, 1) == std::set<int>{written_bass});
  CHECK(pcs(held.ons, 36, 40, 0).count(sharp) == 0);
  core.bend_in(0.0);
  listen(core, 40, 48.5, true);
  core.bend_in(1.0);
  core.wait_idle();
  auto again = listen(core, 48.5, 52.5, true);
  core.wait_idle();
  CHECK(pcs(again.ons, 52, 52.5, 1) == std::set<int>{root});
  CHECK(pcs(again.ons, 52, 52.5, 0).count(sharp) == 1);
  // Bend off: gestures are ignored.
  core.set_param(P::BendEnable, 0);
  core.bend_in(0.0);
  core.bend_in(1.0);
  CHECK_FALSE(core.snapshot().chords.empty());
}

TEST_CASE("sustain pedal latches the progression while down; latch off stops it", "[core][m8]") {
  DeviceCore core(resources(false));
  core.set_param(P::Chords, 4);
  core.request(kGenerate);
  core.wait_idle();
  core.note_in(60, 100);
  CHECK_FALSE(listen(core, 0, 1, false).ons.empty());
  core.control_in(64, 127);
  core.note_in(60, 0);
  const auto held = listen(core, 1, 13.5, false);
  CHECK(held.ons.size() >= 6);  // still playing after the key came up
  core.control_in(64, 0);       // mid-chord: what sounds stops at once
  const auto after = listen(core, 13.5, 18, false);
  CHECK(after.ons.empty());
  CHECK(after.offs >= 3);
  // The latch parameter: on, the progression keeps going; switched off, it stops.
  core.set_param(P::Latch, 1);
  core.note_in(60, 100);
  listen(core, 16, 17, false);
  core.note_in(60, 0);
  CHECK(listen(core, 17, 28, false).ons.size() >= 6);
  core.set_param(P::Latch, 0);
  const auto stopped = listen(core, 28, 32, false);
  CHECK(stopped.ons.empty());
}

namespace {
// Whether every note-on in [from, to) on the chord channel (0) is a tone of `c` (tonic C).
bool all_tones_of(const std::vector<rhythm::Event>& ons, double from, double to, const Chord& c) {
  const auto set = voicing::chord_tones(c);
  for (const auto& e : ons)
    if (e.ppq >= from - 1e-9 && e.ppq < to - 1e-9 && e.channel == 0 &&
        !set.has_pc(e.data1 - c.degree()))
      return false;
  return true;
}

void any_key(DeviceCore& core) {
  use_known(core);
  core.set_param(P::Surprise, 0);  // greedy: the table depends only on what was played
  core.set_param(P::BassInversions, 0);
  core.set_param(P::PlayMode, 1);
  core.wait_idle();
}
}  // namespace

TEST_CASE("any-key: each key plays the table's chord on its pitch class, in root position",
          "[core][m8][anykey]") {
  for (const bool model : {true, false}) {
    INFO((model ? "model" : "fallback"));
    DeviceCore core(resources(model));
    any_key(core);
    REQUIRE(core.snapshot().any_table.size() == 12);
    for (const int note : {60, 62, 67, 70, 73, 84, 96}) {  // any octave: its pitch class
      const auto table = core.snapshot().any_table;
      const int degree = note % 12;
      const Chord& c = table[static_cast<std::size_t>(degree)].chord;
      INFO("note " << note << " plays " << table[static_cast<std::size_t>(degree)].symbol);
      CHECK(c.degree() == degree);
      core.note_in(static_cast<std::uint8_t>(note), 100);
      const auto h = listen(core, 0, 1, false);
      core.note_in(static_cast<std::uint8_t>(note), 0);
      listen(core, 0, 0.25, false);
      CHECK(pcs(h.ons, 0, 1, 1) == std::set<int>{degree});  // the root in the bass
      CHECK(pcs(h.ons, 0, 1, 0).size() >= 3);
      CHECK(all_tones_of(h.ons, 0, 1, c));
      core.wait_idle();
      CHECK(core.snapshot().any_chord == table[static_cast<std::size_t>(degree)].symbol);
    }
  }
}

TEST_CASE("any-key: the next table follows the chords played", "[core][m8][anykey]") {
  // Same start, a different chord struck: the model's next chords differ somewhere.
  auto after = [](int note) {
    DeviceCore core(resources(true));
    any_key(core);
    core.note_in(static_cast<std::uint8_t>(note), 100);
    listen(core, 0, 0.5, false);
    core.note_in(static_cast<std::uint8_t>(note), 0);
    listen(core, 0, 0.25, false);
    core.wait_idle();
    std::vector<Chord> t;
    for (const auto& v : core.snapshot().any_table) t.push_back(v.chord);
    return t;
  };
  const auto a = after(62), b = after(67), again = after(62);
  CHECK(a == again);  // deterministic for the same history
  CHECK(a != b);
}

TEST_CASE("any-key: a held chord stays as struck while the table changes; release: silence",
          "[core][m8][anykey]") {
  DeviceCore core(resources(false));
  any_key(core);
  const auto before = core.snapshot().any_table;
  core.note_in(64, 100);  // E
  auto h = listen(core, 0, 2, true);
  core.set_param(P::Mode, 1);  // minor: a new table, built and taken while E is held
  core.wait_idle();
  const auto now = core.snapshot().any_table;
  REQUIRE(now.size() == 12);
  INFO("held " << before[4].symbol << ", table now " << now[4].symbol);
  REQUIRE(now[4].chord != before[4].chord);
  const auto h2 = listen(core, 2, 8, true);
  h.ons.insert(h.ons.end(), h2.ons.begin(), h2.ons.end());
  CHECK(pcs(h.ons, 4, 8, 0).size() >= 3);  // the pattern keeps playing it
  CHECK(all_tones_of(h.ons, 0, 8, before[4].chord));
  core.note_in(64, 0);
  CHECK(listen(core, 8, 12, true).ons.empty());  // nothing plays without a key
  // The next press plays the new table.
  core.note_in(64, 100);
  const auto h3 = listen(core, 12, 13, true);
  CHECK(all_tones_of(h3.ons, 12, 13, now[4].chord));
  CHECK_FALSE(all_tones_of(h3.ons, 12, 13, before[4].chord));
}

namespace {
// Upper voices of the first strike at or after `from` on the chord channel, ascending.
std::vector<std::int8_t> first_strike(const std::vector<rhythm::Event>& ons, double from) {
  std::map<double, std::vector<std::int8_t>> by_time;
  for (const auto& e : ons)
    if (e.channel == 0 && e.ppq >= from - 1e-9)
      by_time[e.ppq].push_back(static_cast<std::int8_t>(e.data1));
  if (by_time.empty()) return {};
  auto v = by_time.begin()->second;
  std::sort(v.begin(), v.end());
  return v;
}

// Presses `note` (transport stopped) and returns everything struck while it is held.
Heard tap(DeviceCore& core, int note, int velocity = 100) {
  core.note_in(static_cast<std::uint8_t>(note), static_cast<std::uint8_t>(velocity));
  const auto h = listen(core, 0, 1, false);
  core.note_in(static_cast<std::uint8_t>(note), 0);
  listen(core, 0, 0.25, false);
  core.wait_idle();
  return h;
}
}  // namespace

TEST_CASE("any-key: roots count from the Key parameter", "[core][m8][anykey]") {
  DeviceCore core(resources(false));
  any_key(core);
  core.set_param(P::Key, 2);  // D major: D is degree 0, A degree 7
  core.wait_idle();
  const auto table = core.snapshot().any_table;
  for (const int note : {62, 69, 61}) {
    const int degree = ((note - 2) % 12 + 12) % 12;
    const Chord& c = table[static_cast<std::size_t>(degree)].chord;
    const auto h = tap(core, note);
    INFO("note " << note << " degree " << degree);
    CHECK(pcs(h.ons, 0, 1, 1) == std::set<int>{note % 12});
    const auto set = voicing::chord_tones(c);
    for (const auto& e : h.ons)
      if (e.channel == 0) CHECK(set.has_pc(e.data1 - 2 - c.degree()));
  }
}

TEST_CASE("any-key: the next chords are voiced on from the last one struck", "[core][m8][anykey]") {
  // With the tiny table the chords on E, A, B-flat and D are the same after C as from nothing,
  // so only the voicing differs: led from C's, it moves less in total.
  float led = 0, cold = 0;
  for (const int note : {64, 69, 70, 62}) {
    DeviceCore a(resources(false)), b(resources(false));
    any_key(a);
    any_key(b);
    const auto c = first_strike(tap(a, 60).ons, 0);
    const auto table_a = a.snapshot().any_table, table_b = b.snapshot().any_table;
    REQUIRE(table_a[static_cast<std::size_t>(note % 12)].chord ==
            table_b[static_cast<std::size_t>(note % 12)].chord);
    const auto va = first_strike(tap(a, note).ons, 0), vb = first_strike(tap(b, note).ons, 0);
    REQUIRE(!c.empty());
    led += voicing::movement(c, va);
    cold += voicing::movement(c, vb);
  }
  INFO("movement from C: led " << led << ", unled " << cold);
  CHECK(led < cold);
}

TEST_CASE("any-key: the mod wheel adds tension and velocity shapes the voicing",
          "[core][m8][anykey]") {
  DeviceCore core(resources(false));
  any_key(core);
  const Chord plain = core.snapshot().any_table[0].chord;  // C
  core.control_in(1, 127);
  core.wait_idle();
  const auto h = tap(core, 60);
  const auto set = voicing::chord_tones(upgrade(plain, 4));
  std::set<int> heard = pcs(h.ons, 0, 1, 0);
  for (const int pc : heard) CHECK(set.has_pc(pc));
  CHECK(heard.count(11) == 1);  // the major 7th of Cmaj13(#11): not in the written triad
  CHECK(core.snapshot().any_table[0].chord == plain);  // the table keeps it as written
  core.control_in(1, 0);
  core.wait_idle();
  // Velocity (spread, the default target): a hard press voices C wider than a soft one.
  const auto soft = first_strike(tap(core, 60, 20).ons, 0);
  const auto hard = first_strike(tap(core, 60, 127).ons, 0);
  REQUIRE(soft.size() >= 3);
  REQUIRE(hard.size() >= 3);
  CHECK(hard.back() - hard.front() > soft.back() - soft.front());
}

TEST_CASE("any-key: entering the mode builds the table; its controls rebuild it",
          "[core][m8][anykey]") {
  DeviceCore core(resources(false));
  use_known(core);  // progression mode: no table yet
  CHECK(core.snapshot().any_table.empty());
  core.set_param(P::PlayMode, 1);  // nothing else changes
  core.wait_idle();
  const auto major = core.snapshot().any_table;
  REQUIRE(major.size() == 12);
  CHECK(pcs(tap(core, 64).ons, 0, 1, 0).size() >= 3);
  // The mode alone (no press, no voicing change) gives a new table.
  core.set_param(P::Mode, 1);
  core.wait_idle();
  CHECK(core.snapshot().any_table[4].chord != major[4].chord);
}

namespace {
// Every event over [from, to) in blocks of 1/16 beat.
std::vector<rhythm::Event> events(DeviceCore& core, double from, double to, bool playing) {
  std::vector<rhythm::Event> all, buf(4096);
  for (double b = from; b < to - 1e-9; b += 0.0625) {
    const int n = core.process({b, b + 0.0625, playing, 120.0}, buf);
    all.insert(all.end(), buf.begin(), buf.begin() + n);
  }
  return all;
}

int count(const std::vector<rhythm::Event>& ev, rhythm::EventType type, int note) {
  return static_cast<int>(std::count_if(
      ev.begin(), ev.end(), [&](const auto& e) { return e.type == type && e.data1 == note; }));
}

std::vector<std::string> names(const std::vector<ChordView>& v) {
  std::vector<std::string> out;
  for (const auto& c : v) out.push_back(c.symbol);
  return out;
}

void follow(DeviceCore& core) {
  use_known(core);
  core.set_param(P::BassInversions, 0);
  core.set_param(P::PlayMode, 3);
  core.wait_idle();
}

void hold(DeviceCore& core, std::initializer_list<int> notes, int velocity = 90) {
  for (const int n : notes)
    core.note_in(static_cast<std::uint8_t>(n), static_cast<std::uint8_t>(velocity));
}
}  // namespace

TEST_CASE("follow: the player's notes pass through as played; the sequence stays silent",
          "[core][m8][follow]") {
  for (const bool playing : {false, true}) {
    INFO((playing ? "transport playing" : "stopped"));
    DeviceCore core(resources(false));
    follow(core);
    hold(core, {48, 60, 64, 67}, 77);  // C2 is the player's bass, not a bass override
    const auto on = events(core, 0, 4, playing);
    for (const int n : {48, 60, 64, 67}) CHECK(count(on, rhythm::EventType::NoteOn, n) == 1);
    for (const auto& e : on) {
      CHECK(e.type == rhythm::EventType::NoteOn);  // nothing else: no sequence, no offs
      CHECK(e.data2 == 77);
      CHECK(e.channel == 0);
    }
    hold(core, {60}, 0);
    const auto off = events(core, 4, 5, playing);
    CHECK(off.size() == 1);
    CHECK(count(off, rhythm::EventType::NoteOff, 60) == 1);
    // Panic releases what is still held; nothing is left sounding.
    core.note_in(45, 100);  // A1
    const auto panic = events(core, 5, 6, playing);
    for (const int n : {48, 64, 67}) CHECK(count(panic, rhythm::EventType::NoteOff, n) == 1);
  }
}

TEST_CASE("follow: the chord played is recognised and the likeliest next chords suggested",
          "[core][m8][follow]") {
  DeviceCore core(resources(false));
  follow(core);
  CHECK(core.snapshot().follow_chord.empty());
  hold(core, {60, 64, 67});
  events(core, 0, 0.5, false);
  core.wait_idle();
  auto s = core.snapshot();
  CHECK(s.follow_chord == "C");
  // After C the table goes to F or G; then the starting chords, C itself left out.
  CHECK(names(s.suggestions) == std::vector<std::string>{"F", "G", "Am"});
  // Adding the 7th refines the same chord (no new history).
  hold(core, {71});
  events(core, 0.5, 1, false);
  core.wait_idle();
  CHECK(core.snapshot().follow_chord == "Cmaj7");
  // A new root: C (as last heard) joins the history; after F: G, then C, then Am.
  hold(core, {60, 64, 67, 71}, 0);
  hold(core, {53, 57, 60});
  events(core, 1, 1.5, false);
  core.wait_idle();
  s = core.snapshot();
  CHECK(s.follow_chord == "F");
  CHECK(names(s.suggestions) == std::vector<std::string>{"G", "C", "Am"});
  // The bass zone counts: E2 under C G is C/E.
  hold(core, {53, 57, 60}, 0);
  hold(core, {52, 60, 67});
  events(core, 1.5, 2, false);
  core.wait_idle();
  CHECK(core.snapshot().follow_chord == "C/E");
}

TEST_CASE("follow: the footswitch plays the top suggestion without touching the player's notes",
          "[core][m8][follow]") {
  for (const bool pedal : {false, true}) {
    INFO((pedal ? "CC67" : "B1"));
    DeviceCore core(resources(false));
    follow(core);
    hold(core, {48, 64, 67});  // C (C2 bass)
    events(core, 0, 0.5, true);
    core.wait_idle();
    REQUIRE(core.snapshot().suggestions.front().symbol == "F");
    if (pedal)
      core.control_in(kFootswitchCC, 127);
    else
      core.note_in(kFootswitchKey, 100);
    const auto down = events(core, 0.5, 2, true);  // released mid-bar, the chord sounding
    std::set<int> struck;
    for (const auto& e : down)
      if (e.type == rhythm::EventType::NoteOn && e.channel == 0) struck.insert(e.data1 % 12);
    CHECK(struck == std::set<int>{0, 5, 9});  // F A C
    for (const int n : {48, 64, 67}) CHECK(count(down, rhythm::EventType::NoteOff, n) == 0);
    if (pedal)
      core.control_in(kFootswitchCC, 0);
    else
      core.note_in(kFootswitchKey, 0);
    const auto up = events(core, 2, 8, true);
    for (const auto& e : up) CHECK(e.type == rhythm::EventType::NoteOff);  // F's notes end
    CHECK_FALSE(up.empty());
    for (const int n : {48, 64, 67}) CHECK(count(up, rhythm::EventType::NoteOff, n) == 0);
    core.wait_idle();
    // The footswitch's chord is now what is heard, after C.
    const auto s = core.snapshot();
    CHECK(s.follow_chord == "F");
    CHECK(names(s.suggestions) == std::vector<std::string>{"G", "C", "Am"});
  }
}

TEST_CASE("follow: notes held when leaving follow mode still get their note-offs",
          "[core][m8][follow]") {
  DeviceCore core(resources(false));
  follow(core);
  hold(core, {60, 64, 67});
  events(core, 0, 0.5, false);
  core.set_param(P::PlayMode, 0);  // slot
  events(core, 0.5, 1, false);
  hold(core, {60, 64, 67}, 0);
  const auto ev = events(core, 1, 1.5, false);
  for (const int n : {60, 64, 67}) CHECK(count(ev, rhythm::EventType::NoteOff, n) == 1);
}

TEST_CASE("follow: with the model, four suggestions, none the chord already sounding",
          "[core][m8][follow]") {
  DeviceCore core(resources(true));
  follow(core);
  hold(core, {50, 53, 57, 60});  // Dm7
  events(core, 0, 0.5, false);
  core.wait_idle();
  const auto s = core.snapshot();
  CHECK(s.follow_chord == "Dm7");
  CHECK(s.suggestions.size() == 4);
  for (const auto& c : s.suggestions) {
    CHECK_FALSE(c.symbol.empty());
    CHECK_FALSE(c.chord.bass().has_value());
    CHECK_FALSE((c.chord.degree() == 2 && c.chord.quality() == Quality::Min7 &&
                 c.chord.extensions().empty()));
  }
}

TEST_CASE("follow: refinements replace the current chord; new roots build the history",
          "[core][m8][follow]") {
  DeviceCore core(resources(false));
  follow(core);
  auto play = [&](std::initializer_list<int> notes, double at) {
    hold(core, notes);
    events(core, at, at + 0.25, false);
    core.wait_idle();
    hold(core, notes, 0);
    events(core, at + 0.25, at + 0.5, false);
  };
  play({60, 64, 67}, 0);      // C
  play({60, 64, 67, 71}, 1);  // Cmaj7: the same root
  play({53, 57, 60}, 2);      // F
  play({55, 59, 62}, 3);      // G
  const auto s = core.snapshot();
  CHECK(names(s.heard) == std::vector<std::string>{"Cmaj7", "F"});
  CHECK(s.follow_chord == "G");
}

TEST_CASE("follow: entering the mode forgets notes released elsewhere", "[core][m8][follow]") {
  DeviceCore core(resources(false));
  follow(core);
  hold(core, {60, 64, 67});
  events(core, 0, 0.5, false);
  core.set_param(P::PlayMode, 0);
  events(core, 0.5, 1, false);
  hold(core, {60, 64, 67}, 0);  // released in slot mode: the worker never sees it
  events(core, 1, 1.5, false);
  core.set_param(P::PlayMode, 3);
  hold(core, {62, 65, 69});  // D F A
  events(core, 1.5, 2, false);
  core.wait_idle();
  CHECK(core.snapshot().follow_chord == "Dm");
}

TEST_CASE("follow: the footswitch chord is voiced on from the hands, at the key's velocity",
          "[core][m8][follow]") {
  // Register: the same suggestion (F, after C) sits higher after a high C than a low one.
  auto fs_chord = [](std::initializer_list<int> c_notes, int velocity) {
    DeviceCore core(resources(false));
    follow(core);
    hold(core, c_notes);
    events(core, 0, 0.5, false);
    core.wait_idle();
    hold(core, c_notes, 0);
    events(core, 0.5, 0.75, false);
    core.note_in(kFootswitchKey, static_cast<std::uint8_t>(velocity));
    const auto ev = events(core, 0.75, 1, false);
    std::vector<int> up;
    for (const auto& e : ev)
      if (e.type == rhythm::EventType::NoteOn && e.channel == 0) up.push_back(e.data1);
    std::sort(up.begin(), up.end());
    return up;
  };
  const auto high = fs_chord({72, 76, 79}, 100), low = fs_chord({48, 52, 55}, 100);
  REQUIRE(high.size() >= 3);
  REQUIRE(low.size() >= 3);
  const auto mean = [](const std::vector<int>& v) {
    double m = 0;
    for (int x : v) m += x;
    return m / static_cast<double>(v.size());
  };
  CHECK(mean(high) > mean(low));
  // Velocity: a hard press opens the voicing (spread, the default target).
  const auto soft = fs_chord({60, 64, 67}, 20), hard = fs_chord({60, 64, 67}, 127);
  REQUIRE(soft.size() >= 3);
  REQUIRE(hard.size() >= 3);
  CHECK(hard.back() - hard.front() > soft.back() - soft.front());
}

namespace {
std::filesystem::path temp_file(const std::string& name) {
  const auto p = chordgen::test::temp_dir() / name;
  std::filesystem::remove(p);
  return p;
}
}  // namespace

TEST_CASE("ui: each chord carries its Roman numeral in the key", "[core][ui]") {
  DeviceCore core(resources(false));
  use_known(core);
  std::vector<std::string> romans;
  for (const auto& c : core.snapshot().chords) romans.push_back(c.roman);
  CHECK(romans == std::vector<std::string>{"I", "vi", "ii7", "V7"});
  core.set_param(P::Key, 7);  // the same degrees in G
  CHECK(core.snapshot().chords[3].roman == "V7");
  CHECK(core.snapshot().chords[3].symbol == "D7");
  // Any-key cards carry theirs too: the chord on each root, named in the key.
  core.set_param(P::Key, 0);
  core.set_param(P::PlayMode, static_cast<float>(PlayMode::AnyKey));
  core.wait_idle();
  const auto table = core.snapshot().any_table;
  REQUIRE(table.size() == 12);
  for (const auto& c : table) CHECK_FALSE(c.roman.empty());
  CHECK((table[0].roman.rfind("I", 0) == 0 || table[0].roman.rfind("i", 0) == 0));
  CHECK(table[7].roman.find("V") != std::string::npos);
}

TEST_CASE("ui: undo keeps the last 50 progressions", "[core][ui]") {
  DeviceCore core(resources(false));
  for (int i = 0; i < 55; ++i) core.request(kGenerate), core.wait_idle();
  int undone = 0;
  while (core.snapshot().can_undo && undone < 100) {
    core.request(kUndo);
    core.wait_idle();
    ++undone;
  }
  CHECK(undone == 50);
}

TEST_CASE("ui: undo and redo step through generations; a new one clears redo", "[core][ui]") {
  DeviceCore core(resources(false));
  CHECK_FALSE(core.snapshot().can_undo);
  core.request(kGenerate);
  core.wait_idle();
  const auto a = chords_of(core.snapshot());
  CHECK_FALSE(core.snapshot().can_undo);  // nothing before the first
  std::vector<Chord> b;
  for (int i = 0; i < 20 && (b.empty() || b == a); ++i) {  // a different progression
    core.request(kGenerate);
    core.wait_idle();
    b = chords_of(core.snapshot());
  }
  REQUIRE(b != a);
  const auto serial = core.snapshot().serial;
  core.request(kUndo);
  core.wait_idle();
  auto s = core.snapshot();
  CHECK(s.can_redo);
  CHECK(s.serial > serial);  // published (as a new progression)
  core.request(kRedo);
  core.wait_idle();
  CHECK(chords_of(core.snapshot()) == b);
  // Back to the very first, then a new generation: redo is gone.
  for (int i = 0; i < 25; ++i) core.request(kUndo), core.wait_idle();
  CHECK(chords_of(core.snapshot()) == a);
  CHECK_FALSE(core.snapshot().can_undo);
  core.request(kGenerate);
  core.wait_idle();
  CHECK_FALSE(core.snapshot().can_redo);
  CHECK(core.snapshot().can_undo);
  // Loading a set starts a fresh history.
  core.load(core.save());
  core.wait_idle();
  CHECK_FALSE(core.snapshot().can_undo);
}

TEST_CASE("ui: an alternative is chosen directly, and the choice can be undone", "[core][ui]") {
  DeviceCore core(resources(true));
  core.set_param(P::Chords, 4);
  core.request(kGenerate);
  core.wait_idle();
  auto s = core.snapshot();
  REQUIRE(s.options >= 3);
  const auto first = chords_of(s);
  std::vector<std::vector<Chord>> seen;  // every alternative, chosen in either direction
  for (const int target : {1, s.options - 1, 0, 2, 1}) {
    core.select_option(target);
    core.wait_idle();
    CHECK(core.snapshot().option == target);
  }
  core.select_option(2);
  core.wait_idle();
  s = core.snapshot();
  CHECK(s.option == 2);
  CHECK(chords_of(s) != first);
  const auto serial = s.serial;
  core.select_option(2);  // already showing: nothing happens
  core.wait_idle();
  CHECK(core.snapshot().serial == serial);
  // Undo steps back through the choices: 1 (chosen before 2), then 0 ... to the first.
  core.request(kUndo);
  core.wait_idle();
  CHECK(core.snapshot().option == 1);
  for (const int back : {2, 0, s.options - 1, 1, 0}) {
    core.request(kUndo);
    core.wait_idle();
    CHECK(core.snapshot().option == back);
  }
  CHECK(chords_of(core.snapshot()) == first);
  CHECK_FALSE(core.snapshot().can_undo);
}

TEST_CASE("ui: auditioning a chord strikes it while held, over whatever plays", "[core][ui]") {
  for (const bool playing : {false, true}) {
    INFO((playing ? "playing" : "stopped"));
    DeviceCore core(resources(false));
    use_known(core);
    core.set_param(P::PlayMode, 2);  // sequencer
    core.set_param(P::BassInversions, 0);
    core.wait_idle();
    events(core, 0, 1, playing);
    core.audition(1, true);  // Am
    const auto down = events(core, 1, 1.0625, playing);
    std::set<int> struck, bass;
    for (const auto& e : down)
      if (e.type == rhythm::EventType::NoteOn)
        (e.channel == 1 ? bass : struck).insert(e.data1 % 12);
    CHECK(bass == std::set<int>{9});
    for (const int pc : struck) CHECK((pc == 9 || pc == 0 || pc == 4));
    CHECK(struck.size() >= 2);
    core.audition(2, false);  // another chord's release does not end it
    CHECK(events(core, 1.0625, 1.125, playing).size() ==
          (playing ? events(core, 1.125, 1.125, playing).size() : 0));
    core.audition(1, false);
    const auto up = events(core, 1.125, 1.1875, false);
    int offs = 0;
    for (const auto& e : up) offs += e.type == rhythm::EventType::NoteOff ? 1 : 0;
    CHECK(offs >= static_cast<int>(struck.size()) + 1);
  }
}

TEST_CASE("ui: thumbs and Keep log the progression with its settings", "[core][ui]") {
  const auto path = temp_file("ratings.jsonl");
  {
    auto res = resources(false);
    res.ratings_jsonl = path;
    DeviceCore core(res);
    CHECK_FALSE(core.rate(1));  // nothing generated yet
    use_known(core);
    CHECK(core.snapshot().ratings == 0);
    CHECK(core.rate(1));
    CHECK(core.rate(-1));
    CHECK(core.rate(2));
    CHECK(core.snapshot().ratings == 3);
  }
  std::ifstream in(path);
  std::string line;
  std::vector<nlohmann::json> lines;
  while (std::getline(in, line)) lines.push_back(nlohmann::json::parse(line));
  REQUIRE(lines.size() == 3);
  CHECK(lines[0]["label"] == "up");
  CHECK(lines[1]["label"] == "down");
  CHECK(lines[2]["label"] == "keep");
  CHECK(lines[2]["rating"] == 2);
  CHECK(lines[0]["symbols"] == nlohmann::json({"C", "Am", "Dm7", "G7"}));
  CHECK(lines[0]["chords"].size() == 4);
  CHECK(lines[0]["seed"] == 1234);
  CHECK(lines[0]["params"]["chords"] == 4);
  CHECK(lines[0]["params"].size() == static_cast<std::size_t>(kNumParams));
  CHECK(lines[0].contains("model"));
  // A new device counts what is already there.
  auto res = resources(false);
  res.ratings_jsonl = path;
  CHECK(DeviceCore(res).snapshot().ratings == 3);
  CHECK_FALSE(DeviceCore(resources(false)).rate(1));  // no file configured
  in.close();                                         // Windows can't delete an open file
  std::filesystem::remove(path);
}

TEST_CASE("ui: the progression as clip notes and as a MIDI file", "[core][ui]") {
  DeviceCore core(resources(false));
  use_known(core);  // C Am Dm7 G7, a bar each
  core.set_param(P::BassInversions, 0);
  core.wait_idle();
  double length = 0;
  const auto notes = core.clip_notes(length);
  CHECK(length == 16.0);
  REQUIRE_FALSE(notes.empty());
  const std::array<int, 4> roots = {0, 9, 2, 7};
  const std::array<std::set<int>, 4> tones = {
      std::set<int>{0, 4, 7}, {9, 0, 4}, {2, 5, 9, 0}, {7, 11, 2, 5}};
  std::array<int, 4> per_bar{};
  for (const auto& n : notes) {
    REQUIRE(n.start >= 0);
    REQUIRE(n.start < 16);
    CHECK(n.duration > 0);
    CHECK(n.start + n.duration <= 16 + 1e-9);
    const auto bar = static_cast<std::size_t>(n.start / 4);
    CHECK(n.start + n.duration <= 4.0 * static_cast<double>(bar + 1) + 1e-9);  // ends in its bar
    ++per_bar[bar];
    if (n.channel == 1)
      CHECK(n.pitch % 12 == roots[bar]);
    else
      CHECK(tones[bar].count(n.pitch % 12) == 1);
  }
  for (const int k : per_bar) CHECK(k >= 4);
  // The file: a format-0 header, 480 ticks a beat, the tempo, every note on and off.
  // Gate 100%: each chord ends exactly where the next starts; the file must end the old note
  // before striking the new one.
  core.set_param(P::Gate, 100);
  core.wait_idle();
  const auto notes_full = core.clip_notes(length);
  for (const auto& n : notes_full) {
    INFO("ch " << n.channel << " pitch " << n.pitch << " start " << n.start);
    CHECK(n.duration > 0.05);  // none cut short by the next chord
  }
  const auto path = temp_file("clip.mid");
  core.write_midi(path, 90.0);
  std::ifstream f(path, std::ios::binary);
  const std::vector<unsigned char> b((std::istreambuf_iterator<char>(f)),
                                     std::istreambuf_iterator<char>());
  REQUIRE(b.size() > 22);
  CHECK(std::string(b.begin(), b.begin() + 4) == "MThd");
  CHECK(b[9] == 0);                    // format 0
  CHECK((b[12] << 8 | b[13]) == 480);  // ticks per beat
  CHECK(std::string(b.begin() + 14, b.begin() + 18) == "MTrk");
  std::size_t len = 0;
  for (std::size_t k = 18; k < 22; ++k) len = len << 8 | b[k];
  CHECK(b.size() == 22 + len);
  // Walk the track: count note-ons and offs; the tempo is 60e6 / 90 us a beat.
  std::size_t i = 22;
  auto varlen = [&] {
    long v = 0;
    while (b[i] & 0x80) v = (v << 7) | (b[i++] & 0x7F);
    return (v << 7) | b[i++];
  };
  int ons = 0, offs = 0;
  long tick = 0, tempo = 0;
  std::set<std::pair<int, int>> sounding;
  bool restruck = false;
  bool end = false;
  while (i < b.size() && !end) {
    tick += varlen();
    const unsigned char st = b[i++];
    if (st == 0xFF) {
      const unsigned char type = b[i++];
      const auto l = static_cast<std::size_t>(varlen());
      if (type == 0x51) tempo = b[i] << 16 | b[i + 1] << 8 | b[i + 2];
      end = type == 0x2F;
      i += l;
    } else {
      const std::pair<int, int> key{st & 0x0F, b[i]};
      if ((st & 0xF0) == 0x90) {
        ++ons;
        restruck = restruck || !sounding.insert(key).second;  // struck while still sounding
      } else {
        ++offs;
        CHECK(sounding.erase(key) == 1);
      }
      i += 2;
    }
  }
  CHECK(end);
  CHECK(tempo == 666667);
  CHECK_FALSE(restruck);
  CHECK(sounding.empty());
  CHECK(ons == static_cast<int>(notes_full.size()));
  CHECK(offs == ons);
  CHECK(tick == 16 * 480);  // the clip is the whole loop
  f.close();                // Windows can't delete an open file
  std::filesystem::remove(path);
}

TEST_CASE("taste: ratings build the user's profile; a reset archives it", "[core][ui][taste]") {
  const auto path = temp_file("taste_ratings.jsonl");
  const auto dir = path.parent_path();
  auto res = resources(false);
  res.ratings_jsonl = path;
  {
    DeviceCore core(res);
    CHECK(core.snapshot().taste == 0.0);
    core.request(kGenerate);
    core.wait_idle();
    for (int i = 0; i < 5; ++i) CHECK(core.rate(1));
    CHECK(core.rate(2));
    const auto s = core.snapshot();
    CHECK(s.ratings == 6);
    CHECK(s.taste == Catch::Approx(7.0 / 27.0));  // evidence / (evidence + prior)
  }
  {  // Each line carries what the options it came from looked like.
    std::ifstream in(path);
    std::string line;
    REQUIRE(std::getline(in, line));
    const auto j = nlohmann::json::parse(line);
    CHECK(j["taste_reference"].size() == static_cast<std::size_t>(gen::kTasteFeatures));
  }
  {  // A broken line is skipped; the profile loads on the next start.
    std::ofstream(path, std::ios::app) << "not json\n";
    DeviceCore core(res);
    CHECK(core.snapshot().ratings == 6);
    const auto archived = core.reset_taste();
    REQUIRE_FALSE(archived.empty());
    CHECK(std::filesystem::exists(archived));  // kept, not deleted
    CHECK_FALSE(std::filesystem::exists(path));
    CHECK(archived.parent_path() == dir);
    CHECK(core.snapshot().ratings == 0);
    CHECK(core.snapshot().taste == 0.0);
    CHECK(core.reset_taste().empty());  // nothing left to archive
    std::filesystem::remove(archived);
  }
}

TEST_CASE("taste: the fallback's options are ordered by the user's taste", "[core][taste]") {
  const auto path = temp_file("taste_fallback.jsonl");
  auto res = resources(false);
  res.ratings_jsonl = path;
  DeviceCore core(res);
  core.set_param(P::Chords, 4);
  // Like the most minor option and dislike the least, many times: a taste for minor.
  auto minor = [](const std::vector<Chord>& p) { return gen::taste_features(p, Mode::Major)[7]; };
  for (int round = 0; round < 15; ++round) {
    core.request(kGenerate);
    core.wait_idle();
    const int n = core.snapshot().options;
    int most = 0, least = 0;
    double hi = -1, lo = 2;
    for (int o = 0; o < n; ++o) {
      core.select_option(o);
      core.wait_idle();
      const double m = minor(chords_of(core.snapshot()));
      if (m > hi) hi = m, most = o;
      if (m < lo) lo = m, least = o;
    }
    core.select_option(most);
    core.wait_idle();
    core.rate(1);
    core.select_option(least);
    core.wait_idle();
    core.rate(-1);
  }
  // Now each generation shows its most-to-taste option first.
  std::vector<gen::TasteRating> rs;
  {
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
      const auto j = nlohmann::json::parse(line);
      gen::TasteRating r;
      for (const auto& c : j["chords"]) r.chords.push_back(chord_from_json(c));
      r.rating = j["rating"];
      r.reference = j["taste_reference"].get<std::vector<double>>();
      rs.push_back(r);
    }
  }
  const auto taste = gen::Taste::fit(rs);
  REQUIRE(taste.weights()[7] > 0);
  for (int round = 0; round < 8; ++round) {
    core.request(kGenerate);
    core.wait_idle();
    const int n = core.snapshot().options;
    std::vector<gen::TasteVec> pool;
    for (int o = 0; o < n; ++o) {
      core.select_option(o);
      core.wait_idle();
      pool.push_back(gen::taste_features(chords_of(core.snapshot()), Mode::Major));
    }
    const auto t = taste.terms(pool);
    for (int o = 1; o < n; ++o) CHECK(t[0] >= t[static_cast<std::size_t>(o)] - 1e-12);
  }
  std::filesystem::remove(path);
}

TEST_CASE("favourites: Keep saves, recall brings back (undoable), remove forgets",
          "[core][ui][fav]") {
  const auto ratings = temp_file("fav_ratings.jsonl");
  const auto favs = temp_file("favourites.jsonl");
  auto res = resources(false);
  res.ratings_jsonl = ratings;
  res.favourites_jsonl = favs;
  std::vector<Chord> first, second;
  {
    DeviceCore core(res);
    CHECK(core.snapshot().favourites.empty());
    use_known(core);  // C Am Dm7 G7
    first = chords_of(core.snapshot());
    CHECK(core.rate(1));  // a Like is not a favourite
    CHECK(core.snapshot().favourites.empty());
    CHECK(core.rate(2));
    CHECK(core.rate(2));  // the same progression once
    CHECK(core.snapshot().favourites == std::vector<std::string>{"C Am Dm7 G7"});
    for (int i = 0; i < 20 && (second.empty() || second == first); ++i) {
      core.request(kGenerate);
      core.wait_idle();
      second = chords_of(core.snapshot());
    }
    REQUIRE(second != first);
    CHECK(core.rate(2));
    REQUIRE(core.snapshot().favourites.size() == 2);  // newest first
    CHECK(core.snapshot().favourites[1] == "C Am Dm7 G7");
    // Recall the older one; it replaces the progression (locks and all) and can be undone.
    core.set_lock(0, true);
    core.recall_favourite(1);
    core.wait_idle();
    CHECK(chords_of(core.snapshot()) == first);
    CHECK_FALSE(core.snapshot().chords[0].locked);
    CHECK(core.snapshot().options == 1);
    core.request(kUndo);
    core.wait_idle();
    CHECK(chords_of(core.snapshot()) == second);
    for (const int out : {2, 7, -1}) {  // out of range: nothing
      core.recall_favourite(out);
      core.wait_idle();
      CHECK(chords_of(core.snapshot()) == second);
    }
    // Named in the key the device is in now.
    core.set_param(P::Key, 7);
    CHECK(core.snapshot().favourites[1] == "G Em Am7 D7");
  }
  {
    DeviceCore core(res);  // kept across restarts, and across a taste reset
    REQUIRE(core.snapshot().favourites.size() == 2);
    const auto archived = core.reset_taste();
    CHECK(core.snapshot().favourites.size() == 2);
    CHECK(core.remove_favourite(0));  // the newest
    CHECK(core.snapshot().favourites == std::vector<std::string>{"C Am Dm7 G7"});
    CHECK_FALSE(core.remove_favourite(5));
    std::filesystem::remove(archived);
  }
  CHECK(DeviceCore(res).snapshot().favourites == std::vector<std::string>{"C Am Dm7 G7"});
  {
    std::ofstream(favs, std::ios::app) << "broken\n";  // a broken line is skipped
    CHECK(DeviceCore(res).snapshot().favourites.size() == 1);
  }
  std::filesystem::remove(favs);
  std::filesystem::remove(ratings);
}
