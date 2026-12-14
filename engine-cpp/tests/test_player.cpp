#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <nlohmann/json.hpp>

#include "device/player.hpp"
#include "voicing/voicing.hpp"

using namespace chordgen;
using namespace chordgen::rhythm;
using Catch::Approx;
using chordgen::device::KeyEvent;
using chordgen::device::Keys;
using chordgen::device::Player;
using chordgen::device::PlayMode;
using chordgen::device::Program;
using chordgen::device::Transport;
using chordgen::device::TripleBuffer;

namespace {

void build(Arrangement& out, const std::string& pattern, std::vector<Chord> chords) {
  std::ifstream in(std::string(CHORDGEN_PATTERN_DIR) + "/" + pattern + ".json");
  REQUIRE(in.good());
  voicing::VoicingEngine eng;
  std::vector<voicing::Voicing> v(chords.size());
  voicing::Params vp;
  vp.style = voicing::Style::Drop2;
  eng.voice(chords, 0, vp, v);
  arrange(chords, v, pattern_from_json(nlohmann::json::parse(in)), ArrangeOptions{}, out);
}

std::vector<Chord> prog_a() {
  return {Chord::make(2, Quality::Min7), Chord::make(7, Quality::Dom7),
          Chord::make(0, Quality::Maj7), Chord::make(9, Quality::Min7)};
}
std::vector<Chord> prog_b() {
  return {Chord::make(5, Quality::Maj7), Chord::make(4, Quality::Min7),
          Chord::make(3, Quality::Dim7)};
}

void publish(TripleBuffer<Program>& tb, const std::string& pattern, std::vector<Chord> chords,
             bool restart, std::uint64_t serial) {
  auto& w = tb.write_buffer();
  build(w.arrangement, pattern, chords);
  {
    std::ifstream in(std::string(CHORDGEN_PATTERN_DIR) + "/" + pattern + ".json");
    voicing::VoicingEngine eng;
    std::vector<voicing::Voicing> v(chords.size());
    voicing::Params vp;
    vp.style = voicing::Style::Drop2;
    eng.voice(chords, 0, vp, v);
    chordgen::device::arrange_solos(chords, v, pattern_from_json(nlohmann::json::parse(in)),
                                    ArrangeOptions{}, w);
  }
  w.restart = restart;
  w.serial = serial;
  tb.publish();
}

// Feeds events to a checker that asserts the stream a synth receives is sane.
struct Synth {
  std::map<std::pair<int, int>, double> on;  // sounding -> strike time
  double last = -1e300;
  void feed(const Event& e, double begin, double end) {
    REQUIRE(e.ppq >= begin - 1e-9);
    REQUIRE(e.ppq < end + 1e-9);
    REQUIRE(e.ppq >= last - 1e-9);  // in time order
    last = e.ppq;
    const std::pair<int, int> key{e.channel, e.data1};
    if (e.type == EventType::NoteOn) {
      REQUIRE(on.count(key) == 0);  // never struck twice without an off
      on[key] = e.ppq;
    } else if (e.type == EventType::NoteOff) {
      REQUIRE(on.count(key) == 1);  // never an off for a silent note
      on.erase(key);
    }
  }
};

}  // namespace

TEST_CASE("player: 10 minutes at 174 BPM in random blocks equals one offline render", "[player]") {
  TripleBuffer<Program> tb;
  publish(tb, "strum_8ths", prog_a(), true, 1);
  Player player(tb);
  PerformParams p;
  p.swing = 0.6;
  p.humanize_ms = 8;
  p.strum_ms = 30;
  p.syncopation = 0.3;
  p.feel = Feel::LaidBack;
  const double tempo = 174.0, sr = 48000.0;
  const double total = 10.0 * 60.0 * tempo / 60.0;
  // Reference: the renderer over the whole span through a tracker, plus the start chase.
  Arrangement ref;
  build(ref, "strum_8ths", prog_a());
  PerformParams rp = p;
  rp.tempo_bpm = tempo;
  Performer offline;
  std::vector<Event> raw(400000);
  raw.resize(static_cast<std::size_t>(offline.render(ref, rp, 0.0, total, raw)));
  NoteTracker tr;
  std::vector<Event> expect;
  std::array<Event, 4> tmp{};
  for (const auto& e : raw) {
    const int k = tr.process(e, tmp);
    expect.insert(expect.end(), tmp.begin(), tmp.begin() + k);
  }
  std::vector<Event> live, buf(8192);
  std::mt19937 rng(3);
  std::uniform_int_distribution<int> block(32, 1024);
  long sample = 0;
  const auto total_samples = static_cast<long>(total / tempo * 60.0 * sr);
  Synth synth;
  while (sample < total_samples) {
    const long next = std::min(total_samples, sample + block(rng));
    Transport t{static_cast<double>(sample) * tempo / 60.0 / sr,
                static_cast<double>(next) * tempo / 60.0 / sr, true, tempo};
    const int n = player.process(t, p, buf);
    for (int i = 0; i < n; ++i) synth.feed(buf[static_cast<std::size_t>(i)], t.begin, t.end);
    live.insert(live.end(), buf.begin(), buf.begin() + n);
    sample = next;
  }
  // Playback starts at 0: the pass before it doesn't exist for the reference either, except
  // notes it rings into pass 0 with (chased by the player). Compare from the second bar.
  auto from = [](const std::vector<Event>& v) {
    std::vector<Event> out;
    for (const auto& e : v)
      if (e.ppq >= 4.0) out.push_back(e);
    return out;
  };
  const auto a = from(live), b = from(expect);
  REQUIRE(a.size() == b.size());
  REQUIRE(a.size() > 10000);
  double worst = 0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    REQUIRE(a[i].data1 == b[i].data1);
    REQUIRE(a[i].type == b[i].type);
    worst = std::max(worst, std::abs(a[i].ppq - b[i].ppq));
  }
  CHECK(worst * 60.0 / tempo * sr < 1.0);  // under a sample
}

TEST_CASE("player: a new progression takes over at the next bar line and starts its loop there",
          "[player]") {
  TripleBuffer<Program> tb;
  publish(tb, "pulse_quarters", prog_a(), true, 1);
  Player player(tb);
  PerformParams p;
  std::vector<Event> buf(4096);
  Synth synth;
  auto run = [&](double b0, double b1) {
    std::vector<Event> got;
    for (double b = b0; b < b1 - 1e-9; b += 0.125) {
      Transport t{b, b + 0.125, true, 120};
      const int n = player.process(t, p, buf);
      for (int i = 0; i < n; ++i) synth.feed(buf[static_cast<std::size_t>(i)], t.begin, t.end);
      got.insert(got.end(), buf.begin(), buf.begin() + n);
    }
    return got;
  };
  run(0.0, 5.5);  // into bar 2
  CHECK(player.serial() == 1);
  publish(tb, "pulse_quarters", prog_b(), true, 2);
  const auto before = run(5.5, 8.0);
  CHECK(player.serial() == 1);  // still the old one until the bar line
  for (const auto& e : before) CHECK(e.ppq < 8.0);
  const auto after = run(8.0, 12.0);
  CHECK(player.serial() == 2);
  CHECK(player.origin() == 8.0);
  // The new first chord (Fmaj7: F, A, C, E) sounds at the bar line.
  std::set<int> at_bar;
  for (const auto& e : after)
    if (e.type == EventType::NoteOn && e.ppq == 8.0 && e.channel == p.chord_channel)
      at_bar.insert(e.data1 % 12);
  CHECK(at_bar.count(5) == 1);
  CHECK(at_bar.count(9) == 1);
  CHECK(at_bar.count(4) == 1);
  // A jump realigns the loop to the song grid: bar 2 (PPQ 4) now plays the 2nd chord (Em7).
  synth.last = -1e300;
  std::set<int> at_jump;
  const int n = player.process({4.0, 4.125, true, 120}, p, buf);
  for (int i = 0; i < n; ++i) {
    const Event& e = buf[static_cast<std::size_t>(i)];
    synth.feed(e, 4.0, 4.125);
    if (e.type == EventType::NoteOn && e.channel == p.chord_channel) at_jump.insert(e.data1 % 12);
  }
  CHECK(player.origin() == 0.0);
  CHECK(at_jump.count(4) == 1);  // E
  CHECK(at_jump.count(7) == 1);  // G
  CHECK(at_jump.count(5) == 0);  // not F (the first chord)
}

TEST_CASE("player: a re-voice keeps the loop position", "[player]") {
  TripleBuffer<Program> tb;
  publish(tb, "pulse_quarters", prog_a(), true, 1);
  Player player(tb);
  PerformParams p;
  std::vector<Event> buf(4096);
  for (double b = 0.0; b < 6.0; b += 0.25) player.process({b, b + 0.25, true, 120}, p, buf);
  publish(tb, "pulse_quarters", prog_a(), false, 2);
  for (double b = 6.0; b < 9.0; b += 0.25) player.process({b, b + 0.25, true, 120}, p, buf);
  CHECK(player.serial() == 2);
  CHECK(player.origin() == 0.0);
}

TEST_CASE("player: starting inside a held chord sounds it at once (chase)", "[player]") {
  TripleBuffer<Program> tb;
  publish(tb, "sustain", prog_a(), true, 1);
  Player player(tb);
  PerformParams p;
  std::vector<Event> buf(4096);
  player.process({0.0, 0.01, false, 120}, p, buf);               // stopped: program adopted
  const int n = player.process({6.0, 6.25, true, 120}, p, buf);  // play from bar 2, beat 3
  int ons = 0;
  for (int i = 0; i < n; ++i)
    if (buf[static_cast<std::size_t>(i)].type == EventType::NoteOn) {
      CHECK(buf[static_cast<std::size_t>(i)].ppq == 6.0);
      ++ons;
    }
  CHECK(ons >= 4);                                                // G7 voicing and bass
  const int m = player.process({6.25, 6.5, false, 120}, p, buf);  // stop
  CHECK(m >= ons);
  CHECK(player.sounding() == 0);
}

TEST_CASE("player: random play / stop / jump / publish / knob sequences never hang a note",
          "[player][property]") {
  std::mt19937 rng(11);
  const char* patterns[] = {"pulse_quarters", "sustain", "strum_16ths",
                            "two_feel",       "arp_up",  "neo_soul_push"};
  for (int trial = 0; trial < 40; ++trial) {
    TripleBuffer<Program> tb;
    std::uint64_t serial = 1;
    publish(tb, patterns[trial % 6], prog_a(), true, serial);
    Player player(tb);
    PerformParams p;
    std::vector<Event> buf(8192);
    Synth synth;
    double pos = 0.0;
    bool playing = true;
    for (int step = 0; step < 600; ++step) {
      const int what = std::uniform_int_distribution<int>(0, 99)(rng);
      if (what < 3) {
        playing = !playing;
      } else if (what < 6) {
        pos = std::uniform_real_distribution<double>(0.0, 64.0)(rng);  // jump
        synth.last = -1e300;  // time may go backwards across a jump
      } else if (what < 9) {
        publish(tb, patterns[std::uniform_int_distribution<int>(0, 5)(rng)],
                (what % 2) ? prog_a() : prog_b(), what != 7, ++serial);
      } else if (what < 15) {  // knob moves while playing
        p.gate = std::uniform_real_distribution<double>(0.05, 1.0)(rng);
        p.legato = what == 10;
        p.swing = std::uniform_real_distribution<double>(0.5, 0.75)(rng);
        p.humanize_ms = std::uniform_real_distribution<double>(0.0, 25.0)(rng);
        p.syncopation = std::uniform_real_distribution<double>(0.0, 1.0)(rng);
        p.variation = std::uniform_real_distribution<double>(0.0, 1.0)(rng);
        p.feel = static_cast<Feel>(what % 4);
        p.sustain_pedal = what == 12;
      }
      const double len = std::uniform_real_distribution<double>(0.01, 0.4)(rng);
      const double tempo = std::uniform_real_distribution<double>(60.0, 180.0)(rng);
      Transport t{pos, pos + len, playing, tempo};
      const int n = player.process(t, p, buf);
      REQUIRE(n < static_cast<int>(buf.size()));
      for (int i = 0; i < n; ++i) synth.feed(buf[static_cast<std::size_t>(i)], t.begin, t.end);
      // Nothing sounds longer than the longest slot (a bar here) + a bar + 1.5 beats, the
      // player's limit, plus one block (a knob change can strand a note-off in the past).
      for (const auto& [key, since] : synth.on) REQUIRE(t.end - since < 4.0 + 4.0 + 1.5 + 0.4);
      if (playing) pos += len;
      if (!playing) REQUIRE(synth.on.empty());
    }
    Transport stop{pos, pos + 0.1, false, 120};
    const int n = player.process(stop, p, buf);
    for (int i = 0; i < n; ++i) synth.feed(buf[static_cast<std::size_t>(i)], stop.begin, stop.end);
    CHECK(synth.on.empty());
    CHECK(player.sounding() == 0);
  }
}

TEST_CASE("player: starting exactly where one of two same-pitch notes ends keeps the other",
          "[player]") {
  // Find positions where a note-off lands while another note of that pitch keeps sounding
  // (overlapping re-strikes of common tones), then start playback exactly there.
  int found = 0;
  for (const char* pattern : {"strum_16ths", "pulse_8ths", "anticipation", "arp_updown"}) {
    for (double gate : {1.0, 0.9}) {
      for (std::uint64_t seed = 1; seed < 6; ++seed) {
        PerformParams p;
        p.gate = gate;
        p.legato = true;
        p.syncopation = 0.5;
        p.seed = seed;
        p.tempo_bpm = 120;
        Arrangement ref;
        build(ref, pattern, prog_a());
        Performer perf;
        std::vector<Event> raw(20000);
        raw.resize(static_cast<std::size_t>(perf.render(ref, p, -32.0, 64.0, raw)));
        // Candidate spots: note-off times. Keep those where, after every event before the spot
        // and every off at it, the same pitch still has a note sounding.
        std::vector<std::pair<double, std::pair<int, int>>> spots;
        for (const auto& c : raw) {
          if (c.type != EventType::NoteOff || c.ppq <= 1.0 || c.ppq >= 60.0) continue;
          const std::pair<int, int> key{c.channel, c.data1};
          int count = 0;
          for (const auto& e : raw) {
            if (e.channel != c.channel || e.data1 != c.data1) continue;
            if (e.type == EventType::NoteOn && e.ppq < c.ppq) ++count;
            if (e.type == EventType::NoteOff && e.ppq <= c.ppq && count > 0) --count;
          }
          if (count >= 1 &&
              (spots.empty() || spots.back().first != c.ppq || spots.back().second != key))
            spots.push_back({c.ppq, key});
        }
        for (const auto& [at, key] : spots) {
          ++found;
          TripleBuffer<Program> own;  // one Player per buffer, as in the device
          publish(own, pattern, prog_a(), true, 1);
          Player player(own);
          std::vector<Event> buf(4096);
          Synth synth;
          const int n = player.process({at, at + 0.01, true, 120}, p, buf);
          for (int i = 0; i < n; ++i) synth.feed(buf[static_cast<std::size_t>(i)], at, at + 0.01);
          INFO(pattern << " seed " << seed << " gate " << gate << " at " << at << " ch "
                       << key.first << " note " << key.second);
          CHECK(synth.on.count(key) == 1);  // the other note is still sounding
        }
      }
    }
  }
  INFO("positions found: " << found);
  CHECK(found > 0);
}

namespace {

// Runs the player over [from, to) in fixed blocks, pressing/releasing keys at given times.
struct Run {
  std::vector<Event> events;
  Synth synth;
};
struct KeyAt {
  double ppq;
  KeyEvent key;
};
void run(Player& player, Run& r, double from, double to, bool playing, const PerformParams& p,
         std::vector<KeyAt> keys, Keys base = {}, double step = 0.0625) {
  // Keys act at the start of the block they fall in; 1/16 beat is exact in binary.
  std::vector<Event> buf(8192);
  std::size_t next = 0;
  const auto blocks = static_cast<int>(std::llround((to - from) / step));
  for (int i_block = 0; i_block < blocks; ++i_block) {
    const double b = from + i_block * step;
    std::vector<KeyEvent> now;
    while (next < keys.size() && keys[next].ppq < b + step - 1e-9) now.push_back(keys[next++].key);
    Keys k = base;
    k.events = now;
    const Transport t{b, b + step, playing, 120.0};
    const int n = player.process(t, p, buf, k);
    for (int i = 0; i < n; ++i) {
      r.synth.feed(buf[static_cast<std::size_t>(i)], t.begin, t.end);
      r.events.push_back(buf[static_cast<std::size_t>(i)]);
    }
  }
}

std::set<int> upper_notes(const Arrangement& a, int slot) {
  std::set<int> s;
  for (const auto n : a.slots[static_cast<std::size_t>(slot)].voicing.upper()) s.insert(n);
  for (const auto n : a.slots[static_cast<std::size_t>(slot)].alternate.upper()) s.insert(n);
  return s;
}

}  // namespace

TEST_CASE("slot keys: a held key overrides the sequence in time, release resumes it",
          "[player][slots]") {
  TripleBuffer<Program> tb;
  publish(tb, "pulse_quarters", prog_a(), true, 1);  // Dm7 G7 Cmaj7 Am7, a bar each
  Player player(tb);
  PerformParams p;
  Run r;
  // Hold C3 (slot 1, Dm7) from beat 5 to beat 12.5 (between two hits) while the sequence plays.
  run(player, r, 0.0, 16.0, true, p, {{5.0, {60, 110}}, {12.5, {60, 0}}});
  const auto& prog = tb.read_buffer();
  const auto dm7 = upper_notes(prog.arrangement, 0), g7 = upper_notes(prog.arrangement, 1),
             am7 = upper_notes(prog.arrangement, 3);
  bool struck_at_press = false;
  for (const auto& e : r.events) {
    if (e.type != EventType::NoteOn || e.channel != p.chord_channel) continue;
    if (e.ppq >= 5.0 - 1e-9 && e.ppq < 12.5 - 1e-9) {
      INFO("held: note " << int(e.data1) << " at " << e.ppq);
      CHECK(dm7.count(e.data1) == 1);  // only the held slot's chord while the key is down
      if (e.ppq < 5.0625) {
        struck_at_press = true;
        CHECK(e.data2 == 110);  // the press strikes at once, with the key's velocity
      }
    }
    if (e.ppq >= 4.0 && e.ppq < 5.0 - 1e-9) CHECK(g7.count(e.data1) == 1);
    if (e.ppq >= 12.5 && e.ppq < 16.0) CHECK(am7.count(e.data1) == 1);  // the sequence again
  }
  CHECK(struck_at_press);
  // Released at 12.5, inside the sequence's Am7 hit on beat 12: Am7 sounds straight away.
  bool resumed = false;
  for (const auto& e : r.events)
    resumed |=
        e.type == EventType::NoteOn && std::abs(e.ppq - 12.5) < 1e-9 && am7.count(e.data1) == 1;
  CHECK(resumed);
}

TEST_CASE("slot keys: while held the slot's pattern plays on the song grid", "[player][slots]") {
  TripleBuffer<Program> tb;
  publish(tb, "charleston", prog_a(), true, 1);  // a one-bar figure: its grid position shows
  Player player(tb);
  PerformParams p;
  Keys slot_mode;
  slot_mode.mode = PlayMode::Slot;
  Run r;
  // Slot mode: nothing plays until a key is held. Hold D3 (chromatic: slot 3, Cmaj7) from 2.25
  // (between two 8ths) to 10.
  run(player, r, 0.0, 12.0, true, p, {{2.25, {62, 90}}, {10.0, {62, 0}}}, slot_mode);
  for (const auto& e : r.events) CHECK(e.ppq >= 2.25 - 1e-9);
  // After the press, the hits are the solo arrangement's, on the song grid (origin 0).
  const Arrangement& solo = tb.read_buffer().solo[2];
  Performer ref;
  std::vector<Event> expect(4096);
  expect.resize(static_cast<std::size_t>(ref.render(solo, p, 3.0, 10.0, expect)));
  std::vector<double> want, got;
  for (const auto& e : expect)
    if (e.type == EventType::NoteOn) want.push_back(e.ppq);
  for (const auto& e : r.events)
    if (e.type == EventType::NoteOn && e.ppq >= 3.0 && e.ppq < 10.0) got.push_back(e.ppq);
  REQUIRE(want.size() > 6);
  CHECK(got == want);
  CHECK(player.sounding() == 0);  // released at 10, nothing left
}

TEST_CASE("slot keys: with the transport stopped a key sounds its chord while held",
          "[player][slots]") {
  TripleBuffer<Program> tb;
  publish(tb, "pulse_quarters", prog_a(), true, 1);
  Player player(tb);
  PerformParams p;
  Run r;
  run(player, r, 0.0, 2.0, false, p, {{0.5, {63, 100}}, {1.5, {63, 0}}});  // E♭3: slot 4
  const auto am7 = upper_notes(tb.read_buffer().arrangement, 3);
  int ons = 0;
  for (const auto& e : r.events)
    if (e.type == EventType::NoteOn && e.channel == p.chord_channel) {
      ++ons;
      CHECK(am7.count(e.data1) == 1);
      CHECK(e.ppq == Approx(0.5));
    }
  CHECK(ons == static_cast<int>(tb.read_buffer().arrangement.slots[3].voicing.upper().size()));
  CHECK(player.sounding() == 0);
}

TEST_CASE("slot keys: layouts, unused slots and the zone", "[player][slots]") {
  TripleBuffer<Program> tb;
  publish(tb, "sustain", prog_b(), true, 1);  // three chords
  PerformParams p;
  auto first_chord_note = [&](Keys k, std::uint8_t note) {
    publish(tb, "sustain", prog_b(), true, 1);  // fresh for this player (one reader each)
    Player player(tb);
    Run r;
    run(player, r, 0.0, 1.0, false, p, {{0.0, {note, 100}}}, k);
    return r.events.empty() ? -1 : static_cast<int>(r.events.front().data1);
  };
  Keys chromatic, white;
  white.white_keys = true;
  auto in_slot = [&](int note, int slot) {  // the strike plays the slot's solo voicing
    const auto& solo = tb.read_buffer().solo[static_cast<std::size_t>(slot)];
    return note == solo.slots[0].voicing.bass || upper_notes(solo, 0).count(note) == 1;
  };
  CHECK(in_slot(first_chord_note(chromatic, 61), 1));  // C#3: slot 2 when chromatic
  CHECK(first_chord_note(white, 61) == -1);            // ... a black key when white-keys
  CHECK(in_slot(first_chord_note(white, 62), 1));      // D3: slot 2 when white-keys
  CHECK(in_slot(first_chord_note(white, 64), 2));      // E3: slot 3
  CHECK(first_chord_note(white, 65) == -1);            // F3: slot 4, unused (3 chords)
  CHECK(first_chord_note(chromatic, 59) == -1);        // below C3: not a slot key
}

TEST_CASE("slot keys: random keys with transport changes never hang a note", "[player][slots]") {
  std::mt19937 rng(11);
  for (int trial = 0; trial < 30; ++trial) {
    TripleBuffer<Program> tb;
    publish(tb, trial % 2 ? "strum_8ths" : "neo_soul_push", prog_a(), true, 1);
    Player player(tb);
    PerformParams p;
    p.syncopation = 0.4;
    p.variation = 0.5;
    Keys k;
    k.mode = trial % 3 == 0   ? PlayMode::Slot
             : trial % 3 == 1 ? PlayMode::Progression
                              : PlayMode::Sequencer;
    k.latch = trial % 4 == 1;
    Synth synth;
    std::vector<Event> buf(8192);
    double pos = 0;
    bool playing = true;
    std::vector<int> down;
    for (int step = 0; step < 800; ++step) {
      std::vector<KeyEvent> keys;
      const int what = static_cast<int>(rng() % 40);
      if (what == 0) playing = !playing;
      if (what == 1) pos = static_cast<double>(rng() % 64) * 0.25;  // jump
      if (what == 2 || what == 3) {
        const int note = 54 + static_cast<int>(rng() % 12);
        keys.push_back({static_cast<std::uint8_t>(note), 100});
        down.push_back(note);
      }
      if ((what == 4 || what == 5) && !down.empty()) {
        keys.push_back({static_cast<std::uint8_t>(down.back()), 0});
        down.pop_back();
      }
      if (what == 6) publish(tb, "pulse_8ths", prog_b(), rng() % 2 == 0, 2);
      k.events = keys;
      const double len = 0.02 + 0.1 * static_cast<double>(rng() % 10) / 10.0;
      const Transport t{pos, pos + len, playing, 120.0};
      synth.last = -1e300;
      const int n = player.process(t, p, buf, k);
      for (int i = 0; i < n; ++i) synth.feed(buf[static_cast<std::size_t>(i)], t.begin, t.end);
      if (playing) pos += len;
    }
    // Release every key, stop: silence.
    std::vector<KeyEvent> ups;
    for (int note : down) ups.push_back({static_cast<std::uint8_t>(note), 0});
    k.mode = PlayMode::Sequencer;  // leaving progression mode (latched or not) silences it
    k.latch = false;
    k.events = ups;
    synth.last = -1e300;  // a stopped host doesn't advance: blocks may share host time
    const int n1 = player.process({pos, pos + 0.1, true, 120.0}, p, buf, k);
    for (int i = 0; i < n1; ++i) synth.feed(buf[static_cast<std::size_t>(i)], pos, pos + 0.1);
    k.events = {};
    synth.last = -1e300;
    const int n2 = player.process({pos + 0.1, pos + 0.2, false, 120.0}, p, buf, k);
    for (int i = 0; i < n2; ++i) synth.feed(buf[static_cast<std::size_t>(i)], pos, pos + 0.2);
    CHECK(player.sounding() == 0);
    CHECK(synth.on.empty());
  }
}

namespace {

// Note-ons of the sequence from its start, as an offline render sees them (relative times).
std::vector<std::pair<double, int>> sequence_ons(const Arrangement& a, const PerformParams& p,
                                                 double length, int transpose) {
  // As the harness plays a loop from its start: the chase at 0 (what the previous pass ties
  // into chord 1), then the render.
  Performer perf;
  std::vector<Event> ev(8192);
  const int c = perf.chase(a, p, 0.0, ev);
  std::vector<Event> rest(8192);
  rest.resize(static_cast<std::size_t>(perf.render(a, p, 0.0, length, rest)));
  ev.resize(static_cast<std::size_t>(c));
  for (const auto& e : rest)
    if (!(e.type == EventType::NoteOff && e.ppq <= 1e-9)) ev.push_back(e);
  NoteTracker tr;
  std::array<Event, 4> tmp{};
  std::vector<std::pair<double, int>> out;
  for (const auto& e : ev) {
    const int k = tr.process(e, tmp);
    for (int j = 0; j < k; ++j)
      if (tmp[static_cast<std::size_t>(j)].type == EventType::NoteOn)
        out.emplace_back(tmp[static_cast<std::size_t>(j)].ppq,
                         tmp[static_cast<std::size_t>(j)].data1 + transpose);
  }
  return out;
}

std::vector<std::pair<double, int>> ons_from(const std::vector<Event>& ev, double t0) {
  std::vector<std::pair<double, int>> out;
  for (const auto& e : ev)
    if (e.type == EventType::NoteOn) out.emplace_back(e.ppq - t0, e.data1);
  return out;
}

}  // namespace

TEST_CASE("progression keys: a held key plays the whole sequence from chord 1, transposed",
          "[player][progression]") {
  for (const bool playing : {false, true}) {
    for (const int key : {60, 62, 55}) {  // C3: as written; D3: up a tone; G2: down a fourth
      TripleBuffer<Program> tb;
      publish(tb, "charleston", prog_a(), true, 1);
      Player player(tb);
      PerformParams p;
      Keys k;
      k.mode = PlayMode::Progression;
      Run r;
      // Host transport is irrelevant: pressed at host beat 3.25, held for 20 beats.
      run(player, r, 0.0, 26.0, playing, p,
          {{3.25, {static_cast<std::uint8_t>(key), 100}},
           {23.25, {static_cast<std::uint8_t>(key), 0}}},
          k);
      INFO("playing " << playing << " key " << key);
      for (const auto& e : r.events) CHECK(e.ppq >= 3.25 - 1e-9);  // nothing before the press
      const auto want = sequence_ons(tb.read_buffer().arrangement, p, 20.0, key - 60);
      auto got = ons_from(r.events, 3.25);
      REQUIRE(want.size() > 20);
      REQUIRE(got.size() == want.size());
      for (std::size_t i = 0; i < want.size(); ++i) {
        CHECK(got[i].first == Approx(want[i].first).margin(1e-9));
        CHECK(got[i].second == want[i].second);
      }
      CHECK(player.sounding() == 0);  // released: silence
    }
  }
}

TEST_CASE("progression keys: another key transposes in place; latch keeps it playing",
          "[player][progression]") {
  TripleBuffer<Program> tb;
  publish(tb, "pulse_quarters", prog_a(), true, 1);
  Player player(tb);
  PerformParams p;
  Keys k;
  k.mode = PlayMode::Progression;
  Run r;
  // Hold C3 from 0; add E3 at 6.5 (legato), release C3 at 7, release E3 at 10.
  run(player, r, 0.0, 12.0, false, p,
      {{0.0, {60, 100}}, {6.5, {64, 100}}, {7.0, {60, 0}}, {10.0, {64, 0}}}, k);
  const auto want = sequence_ons(tb.read_buffer().arrangement, p, 10.0, 0);
  int at_switch = 0;  // the sounding chord is re-struck in the new key at once
  for (const auto& [t, note] : ons_from(r.events, 0.0)) at_switch += t == 6.5 ? 1 : 0;
  CHECK(at_switch >= 3);
  for (const auto& [t, note] : ons_from(r.events, 0.0)) {
    if (t < 6.5 - 1e-9) continue;
    INFO("at " << t);
    // From 6.5 the same sequence position plays, four semitones up (no restart at chord 1).
    bool found = false;
    for (const auto& [wt, wn] : want)
      found |= note == wn + 4 && (std::abs(wt - t) < 1e-9 || (t == 6.5 && wt < 6.5));
    CHECK(found);
  }
  CHECK(player.sounding() == 0);

  // Latch: release keeps it going; the same key again stops it.
  TripleBuffer<Program> tb2;
  publish(tb2, "pulse_quarters", prog_a(), true, 1);
  Player latched(tb2);
  k.latch = true;
  Run r2;
  run(latched, r2, 0.0, 12.0, false, p,
      {{0.0, {60, 100}}, {1.0, {60, 0}}, {9.0, {60, 100}}, {9.5, {60, 0}}}, k);
  int after_release = 0, after_stop = 0;
  for (const auto& e : r2.events) {
    if (e.type != EventType::NoteOn) continue;
    after_release += e.ppq > 1.0 && e.ppq < 9.0 ? 1 : 0;
    after_stop += e.ppq >= 9.0 ? 1 : 0;
  }
  CHECK(after_release > 10);
  CHECK(after_stop == 0);
  CHECK(latched.sounding() == 0);
}

TEST_CASE("progression keys: each new press starts again from chord 1", "[player][progression]") {
  TripleBuffer<Program> tb;
  publish(tb, "charleston", prog_a(), true, 1);
  Player player(tb);
  PerformParams p;
  Keys k;
  k.mode = PlayMode::Progression;
  Run r;
  run(player, r, 0.0, 20.0, false, p, {{0.0, {60, 100}}, {5.25, {60, 0}}, {8.0, {60, 100}}}, k);
  std::vector<Event> second;
  for (const auto& e : r.events)
    if (e.ppq >= 8.0) second.push_back(e);
  const auto want = sequence_ons(tb.read_buffer().arrangement, p, 12.0, 0);
  const auto got = ons_from(second, 8.0);
  REQUIRE(got.size() == want.size());
  for (std::size_t i = 0; i < want.size(); ++i) {
    CHECK(got[i].first == Approx(want[i].first).margin(1e-9));
    CHECK(got[i].second == want[i].second);
  }
}

TEST_CASE("progression keys: the pressed key is the tonic heard, whatever the Key",
          "[player][progression]") {
  // Key = E (4): the progression is voiced in E. E3 plays it as written, C3 in C (4 down),
  // F3 in F (1 up).
  for (const auto& [key, shift] : std::vector<std::pair<int, int>>{{64, 0}, {60, -4}, {65, 1}}) {
    TripleBuffer<Program> tb;
    publish(tb, "sustain", prog_a(), true, 1);
    Player player(tb);
    PerformParams p;
    Keys k;
    k.mode = PlayMode::Progression;
    k.tonic = 4;
    Run r;
    run(player, r, 0.0, 2.0, false, p, {{0.0, {static_cast<std::uint8_t>(key), 100}}}, k);
    CHECK(player.transpose() == shift);
    const auto want = sequence_ons(tb.read_buffer().arrangement, p, 2.0, shift);
    const auto got = ons_from(r.events, 0.0);
    REQUIRE(got.size() == want.size());
    for (std::size_t i = 0; i < got.size(); ++i) CHECK(got[i].second == want[i].second);
  }
}

// ---- M8: bass override, panic, the playing chord ------------------------------------------

namespace {

// Plays [from, to) in 1/16-beat blocks; returns every event (fed through the sanity checker).
std::vector<Event> run_keys(Player& player, Synth& synth, const PerformParams& p, Keys& k,
                            double from, double to, bool playing = true) {
  std::vector<Event> all, buf(4096);
  for (double b = from; b < to - 1e-9; b += 0.0625) {
    const int n = player.process({b, b + 0.0625, playing, 120.0}, p, buf, k);
    for (int i = 0; i < n; ++i) {
      synth.feed(buf[static_cast<std::size_t>(i)], b, b + 0.0625);
      all.push_back(buf[static_cast<std::size_t>(i)]);
    }
    k.events = {};
    k.panic = false;
  }
  return all;
}

}  // namespace

TEST_CASE("bass override: a held C2-B2 key becomes the bass, at once and until released",
          "[player][m8]") {
  TripleBuffer<Program> tb;
  publish(tb, "pulse_quarters", prog_a(), true, 1);  // Dm7 G7 Cmaj7 Am7, a bar each
  Player player(tb);
  PerformParams p;  // bass on channel 1, chords on 0
  Keys k;
  k.mode = PlayMode::Sequencer;
  Synth synth;
  auto bass_ons = [](const std::vector<Event>& ev) {
    std::vector<int> out;
    for (const auto& e : ev)
      if (e.type == EventType::NoteOn && e.channel == 1) out.push_back(e.data1);
    return out;
  };
  // Written: each bar's bass is its chord's root (D, G, C, A).
  const auto before = run_keys(player, synth, p, k, 0.0, 16.5);
  std::set<int> written;
  for (int n : bass_ons(before)) written.insert(n % 12);
  CHECK(written == std::set<int>{2, 7, 0, 9});
  // Hold E2 (52) in the middle of a beat: the sounding bass is re-struck on E right there,
  // then every bass note is an E near where it was written; chords are untouched.
  k.bass_note = 52;
  std::vector<Event> buf(4096);
  const int n = player.process({16.5, 16.5625, true, 120.0}, p, buf, k);
  std::vector<int> struck;
  int stopped = 0, stopped_note = -1;
  for (int i = 0; i < n; ++i) {
    const auto& e = buf[static_cast<std::size_t>(i)];
    synth.feed(e, 16.5, 16.5625);
    CHECK(e.channel == 1);  // only the bass changes, mid-note (no chase, no chord re-strike)
    CHECK(e.ppq == Approx(16.5));
    if (e.type == EventType::NoteOn) struck.push_back(e.data1);
    if (e.type == EventType::NoteOff) {
      ++stopped;
      stopped_note = e.data1;
    }
  }
  REQUIRE(struck.size() == 1);
  CHECK(stopped == 1);  // the written D (bar 5: Dm7 again) stops
  CHECK(stopped_note % 12 == 2);
  CHECK(struck[0] == stopped_note + 2);  // the nearest E: up a tone, not down a seventh
  const auto held = run_keys(player, synth, p, k, 16.5625, 32.0);
  const auto hb = bass_ons(held);
  REQUIRE(hb.size() >= 14);
  for (int note : hb) CHECK(note % 12 == 4);
  for (const auto& e : held)  // the upper voices are as written: no E-only chords
    if (e.type == EventType::NoteOn && e.channel == 0) CHECK(e.data1 > 40);
  std::set<int> chord_pcs;
  for (const auto& e : held)
    if (e.type == EventType::NoteOn && e.channel == 0) chord_pcs.insert(e.data1 % 12);
  CHECK(chord_pcs.size() >= 5);
  // The override stays near the written register (a fifth below to a fourth above).
  for (std::size_t i = 0; i < hb.size(); ++i) CHECK(hb[i] >= 28);
  // Release: back to the written bass, struck at once.
  k.bass_note = -1;
  const auto after = run_keys(player, synth, p, k, 32.0, 48.0);
  std::set<int> again;
  for (int note : bass_ons(after)) again.insert(note % 12);
  CHECK(again == std::set<int>{2, 7, 0, 9});
  CHECK(after.front().ppq == Approx(32.0));
  // B2 over the written D (bar 13: Dm7): the nearest B is a minor third below.
  run_keys(player, synth, p, k, 48.0, 48.5);
  k.bass_note = 59;
  const int m = player.process({48.5, 48.5625, true, 120.0}, p, buf, k);
  int off = -1, on = -1;
  for (int i = 0; i < m; ++i) {
    const auto& e = buf[static_cast<std::size_t>(i)];
    synth.feed(e, 48.5, 48.5625);
    (e.type == EventType::NoteOn ? on : off) = e.data1;
  }
  CHECK(off % 12 == 2);
  CHECK(on == off - 3);
}

TEST_CASE("bass override: walking and arpeggiated basses play the held note", "[player][m8]") {
  const bool walking = GENERATE(true, false);
  INFO((walking ? "walking" : "arp_as_played"));
  TripleBuffer<Program> tb;
  publish(tb, walking ? "pulse_quarters" : "arp_as_played", prog_a(), true,
          1);  // arpeggiates through the bass
  Player player(tb);
  PerformParams p;
  if (walking) p.bass_mode = BassMode::Walking;
  Keys k;
  k.mode = PlayMode::Sequencer;
  Synth synth;
  auto pcs = [](const std::vector<Event>& ev) {
    std::set<int> out;
    for (const auto& e : ev)
      if (e.type == EventType::NoteOn && e.channel == 1) out.insert(e.data1 % 12);
    return out;
  };
  CHECK(pcs(run_keys(player, synth, p, k, 0.0, 16.0)).size() >= 4);  // it moves
  k.bass_note = 55;                                                  // G2
  CHECK(pcs(run_keys(player, synth, p, k, 16.0, 32.0)) == std::set<int>{7});
}

TEST_CASE("bass override: random bass keys, slots, panics and stops never hang a note",
          "[player][m8]") {
  std::mt19937 rng(5);
  for (int trial = 0; trial < 30; ++trial) {
    TripleBuffer<Program> tb;
    publish(tb, trial % 2 ? "arp_up" : "neo_soul_push", prog_a(), true, 1);
    Player player(tb);
    PerformParams p;
    p.bass_mode = trial % 3 == 0 ? BassMode::Walking : BassMode::Root;
    if (trial % 4 == 0) p.bass_channel = 0;  // bass and chords on one channel
    p.variation = 0.5;
    Keys k;
    k.mode = trial % 3 == 0   ? PlayMode::Slot
             : trial % 3 == 1 ? PlayMode::Progression
                              : PlayMode::Sequencer;
    k.latch = trial % 2 == 0;
    Synth synth;
    std::vector<Event> buf(8192);
    double pos = 0;
    bool playing = true;
    std::vector<int> down;
    for (int step = 0; step < 800; ++step) {
      std::vector<KeyEvent> keys;
      const int what = static_cast<int>(rng() % 30);
      if (what == 0) playing = !playing;
      if (what == 1) pos = static_cast<double>(rng() % 64) * 0.25;
      if (what == 2) {
        const int note = 60 + static_cast<int>(rng() % 6);
        keys.push_back({static_cast<std::uint8_t>(note), 100});
        down.push_back(note);
      }
      if (what == 3 && !down.empty()) {
        keys.push_back({static_cast<std::uint8_t>(down.back()), 0});
        down.pop_back();
      }
      if (what == 4 || what == 5) k.bass_note = 48 + static_cast<int>(rng() % 12);
      if (what == 6) k.bass_note = -1;
      k.panic = what == 7;
      if (what == 8) publish(tb, "pulse_8ths", prog_b(), rng() % 2 == 0, 2);
      k.events = keys;
      const double len = 0.02 + 0.1 * static_cast<double>(rng() % 10) / 10.0;
      const Transport t{pos, pos + len, playing, 120.0};
      synth.last = -1e300;
      const int n = player.process(t, p, buf, k);
      for (int i = 0; i < n; ++i) synth.feed(buf[static_cast<std::size_t>(i)], t.begin, t.end);
      if (playing) pos += len;
    }
    std::vector<KeyEvent> ups;
    for (int note : down) ups.push_back({static_cast<std::uint8_t>(note), 0});
    k.mode = PlayMode::Sequencer;
    k.latch = false;
    k.bass_note = -1;
    k.panic = false;
    k.events = ups;
    synth.last = -1e300;
    const int n1 = player.process({pos, pos + 0.1, true, 120.0}, p, buf, k);
    for (int i = 0; i < n1; ++i) synth.feed(buf[static_cast<std::size_t>(i)], pos, pos + 0.1);
    k.events = {};
    synth.last = -1e300;
    const int n2 = player.process({pos + 0.1, pos + 0.2, false, 120.0}, p, buf, k);
    for (int i = 0; i < n2; ++i) synth.feed(buf[static_cast<std::size_t>(i)], pos, pos + 0.2);
    CHECK(player.sounding() == 0);
    CHECK(synth.on.empty());
  }
}

TEST_CASE("panic: every note off at once; a latched progression stops", "[player][m8]") {
  TripleBuffer<Program> tb;
  publish(tb, "sustain", prog_a(), true, 1);
  Player player(tb);
  PerformParams p;
  Keys k;
  k.mode = PlayMode::Progression;
  k.latch = true;
  Synth synth;
  std::vector<KeyEvent> press = {{60, 100}};
  k.events = press;
  run_keys(player, synth, p, k, 0.0, 2.0, false);
  std::vector<KeyEvent> up = {{60, 0}};
  k.events = up;
  run_keys(player, synth, p, k, 2.0, 3.0, false);
  REQUIRE(player.progression_playing());  // latched
  REQUIRE(player.sounding() > 0);
  k.panic = true;
  const auto ev = run_keys(player, synth, p, k, 3.0, 5.0, false);
  CHECK_FALSE(player.progression_playing());
  CHECK(player.sounding() == 0);
  CHECK(synth.on.empty());
  for (const auto& e : ev) CHECK(e.type == EventType::NoteOff);
}

TEST_CASE("the playing chord follows the sequence, a held slot and a progression key",
          "[player][m8]") {
  TripleBuffer<Program> tb;
  publish(tb, "sustain", prog_a(), true, 1);  // four chords, a bar (4 beats) each
  Player player(tb);
  PerformParams p;
  Keys k;
  k.mode = PlayMode::Sequencer;
  Synth synth;
  CHECK(player.playing_chord() == -1);
  for (double b = 0.0; b < 32.0; b += 0.5) {
    run_keys(player, synth, p, k, b, b + 0.5);
    INFO("beat " << b);
    // At the block's end: a block ending on a bar line already reports the next chord.
    CHECK(player.playing_chord() == static_cast<int>(std::floor((b + 0.5) / 4.0)) % 4);
  }
  std::vector<KeyEvent> hold = {{62, 100}};  // slot 3 (chromatic from C3)
  k.events = hold;
  run_keys(player, synth, p, k, 32.0, 33.0);
  CHECK(player.playing_chord() == 2);
  std::vector<KeyEvent> up = {{62, 0}};
  k.events = up;
  run_keys(player, synth, p, k, 33.0, 34.0);
  CHECK(player.playing_chord() == 0);  // the sequence again: bar 9 is chord 1
  run_keys(player, synth, p, k, 34.0, 35.0, false);
  CHECK(player.playing_chord() == -1);  // stopped
  k.mode = PlayMode::Progression;
  std::vector<KeyEvent> press = {{60, 100}};
  k.events = press;
  run_keys(player, synth, p, k, 35.0, 36.0, false);
  CHECK(player.playing_chord() == 0);
  run_keys(player, synth, p, k, 36.0, 41.0, false);  // 6 beats into the sequence
  CHECK(player.playing_chord() == 1);
}

// ---- M8: expression timing ----------------------------------------------------------------

TEST_CASE("a re-voice flagged for it takes over at the next chord change, not mid-chord",
          "[player][m8]") {
  for (const bool at_change : {false, true}) {
    INFO((at_change ? "at chord change" : "at bar line"));
    TripleBuffer<Program> tb;
    auto put_prog = [&](std::vector<Chord> chords, bool restart, std::uint64_t serial) {
      auto& w = tb.write_buffer();
      std::ifstream in(std::string(CHORDGEN_PATTERN_DIR) + "/sustain.json");
      const auto pattern = pattern_from_json(nlohmann::json::parse(in));
      voicing::VoicingEngine eng;
      std::vector<voicing::Voicing> v(chords.size());
      eng.voice(chords, 0, voicing::Params{}, v);
      ArrangeOptions o;
      o.bars = 8;  // four chords, two bars each
      arrange(chords, v, pattern, o, w.arrangement);
      chordgen::device::arrange_solos(chords, v, pattern, o, w);
      w.restart = restart;
      w.serial = serial;
      tb.publish(at_change && !restart ? chordgen::device::kTakeAtChange : 0);
    };
    put_prog(prog_a(), true, 1);
    Player player(tb);
    PerformParams p;
    Keys k;
    k.mode = PlayMode::Sequencer;
    Synth synth;
    run_keys(player, synth, p, k, 0.0, 1.0);
    put_prog(prog_b().size() == 3
                 ? std::vector<Chord>{prog_b()[0], prog_b()[1], prog_b()[2], prog_b()[0]}
                 : prog_b(),
             false, 2);
    const auto ev = run_keys(player, synth, p, k, 1.0, 12.0);
    int at_bar2 = 0, at_change2 = 0;
    for (const auto& e : ev) {
      if (std::abs(e.ppq - 4.0) < 1e-6) ++at_bar2;
      if (std::abs(e.ppq - 8.0) < 1e-6) ++at_change2;
    }
    CHECK(player.serial() == 2);
    if (at_change) {
      CHECK(at_bar2 == 0);  // the first chord rings through its second bar
      CHECK(at_change2 > 0);
    } else {
      CHECK(at_bar2 > 0);  // re-struck at the bar line
    }
  }
}

TEST_CASE("velocity level: a key's velocity picks the voicing it plays, everything re-struck",
          "[player][m8]") {
  TripleBuffer<Program> tb;
  auto& w = tb.write_buffer();
  build(w.arrangement, "sustain", prog_a());
  // Level 0 (soft) an octave lower, level 4 (hard) an octave higher: easy to tell apart.
  {
    std::ifstream in(std::string(CHORDGEN_PATTERN_DIR) + "/sustain.json");
    const auto pattern = pattern_from_json(nlohmann::json::parse(in));
    voicing::VoicingEngine eng;
    std::vector<voicing::Voicing> v(4);
    voicing::Params vp;
    vp.style = voicing::Style::Drop2;
    eng.voice(prog_a(), 0, vp, v);
    chordgen::device::arrange_solos(prog_a(), v, pattern, ArrangeOptions{}, w);
    for (int level = 0; level < 5; ++level) {
      auto lv = v;
      for (auto& x : lv)
        for (int i = 0; i < x.count; ++i)
          x.notes[static_cast<std::size_t>(i)] =
              static_cast<std::int8_t>(x.notes[static_cast<std::size_t>(i)] + (level == 0   ? -12
                                                                               : level == 4 ? 12
                                                                                            : 0));
      arrange(prog_a(), lv, pattern, ArrangeOptions{},
              w.level_seq[static_cast<std::size_t>(level)]);
      chordgen::device::arrange_solos(
          prog_a(), lv, pattern, ArrangeOptions{},
          std::span<Arrangement>(w.level_solo[static_cast<std::size_t>(level)]));
    }
    w.has_levels = true;
  }
  w.restart = true;
  w.serial = 1;
  tb.publish();
  Player player(tb);
  PerformParams p;
  Keys k;
  k.mode = PlayMode::Progression;
  Synth synth;
  auto top = [](const std::vector<Event>& ev) {
    int t = 0;
    for (const auto& e : ev)
      if (e.type == EventType::NoteOn && e.channel == 0) t = std::max<int>(t, e.data1);
    return t;
  };
  std::vector<KeyEvent> soft = {{60, 20}};
  k.events = soft;
  const int t_soft = top(run_keys(player, synth, p, k, 0.0, 1.0, false));
  std::vector<KeyEvent> hard = {{60, 0}, {60, 127}};
  k.events = hard;
  const int t_hard = top(run_keys(player, synth, p, k, 1.0, 2.0, false));
  std::vector<KeyEvent> mid = {{60, 0}, {60, 90}};
  k.events = mid;
  const int t_mid = top(run_keys(player, synth, p, k, 2.0, 3.0, false));
  CHECK(t_hard - t_mid == 12);
  CHECK(t_mid - t_soft == 12);
  std::vector<KeyEvent> up = {{60, 0}};
  k.events = up;
  run_keys(player, synth, p, k, 3.0, 4.0, false);
  CHECK(synth.on.empty());
  // A soft press, then the sequencer: the sequence plays as set, not at the last key's level.
  std::vector<KeyEvent> again_soft = {{60, 20}};
  k.events = again_soft;
  run_keys(player, synth, p, k, 4.0, 5.0, false);
  k.events = up;
  run_keys(player, synth, p, k, 5.0, 6.0, false);
  k.mode = PlayMode::Sequencer;
  // (other chords than t_mid measured: within a few semitones of it, not an octave down)
  CHECK(top(run_keys(player, synth, p, k, 6.0, 8.5, true)) > t_soft + 6);
  // Slot keys too (stopped and playing): the held chord in the key's level.
  for (const bool playing : {false, true}) {
    INFO((playing ? "slot, transport playing" : "slot, stopped"));
    k.mode = PlayMode::Slot;
    const double t0 = playing ? 20.0 : 10.0;
    std::vector<KeyEvent> s_soft = {{61, 20}};
    k.events = s_soft;
    const int s1 = top(run_keys(player, synth, p, k, t0, t0 + 1, playing));
    std::vector<KeyEvent> s_hard = {{61, 0}, {61, 127}};
    k.events = s_hard;
    const int s2 = top(run_keys(player, synth, p, k, t0 + 1, t0 + 2, playing));
    CHECK(s2 - s1 == 24);
    std::vector<KeyEvent> s_up = {{61, 0}};
    k.events = s_up;
    run_keys(player, synth, p, k, t0 + 2, t0 + 3, playing);
  }
}
