#include "device/player.hpp"

#include <algorithm>
#include <cmath>

namespace chordgen::device {

using rhythm::Event;
using rhythm::EventType;

namespace {

constexpr double kEps = 1e-9;
constexpr int kSlotBase = 60;            // C3 in Live
constexpr int kFootswitch = -2;          // held_note_ while the follow footswitch is down
constexpr double kStrikeMerge = 0.0625;  // a 64th note: pattern hits this close merge

// Notes older than this can never receive a note-off from the renderer (its lookback), e.g.
// after a gate or tempo change moved the off into the past: they are released here instead.
double max_age(const rhythm::Arrangement& a) {
  double longest = 0;
  for (int k = 0; k < a.n; ++k)
    longest = std::max(longest, a.slots[static_cast<std::size_t>(k)].length);
  return longest + a.bar_length + 1.5;
}

}  // namespace

int arrange_solos(std::span<const Chord> chords, std::span<const voicing::Voicing> voicings,
                  const rhythm::Pattern& pattern, const rhythm::ArrangeOptions& base,
                  std::span<rhythm::Arrangement> out) {
  rhythm::ArrangeOptions o = base;
  o.harmonic_rhythm = rhythm::HarmonicRhythm::Even;
  o.bars = std::max(1, pattern.bars);
  o.loop = true;
  const auto n = std::min({chords.size(), voicings.size(), out.size()});
  for (std::size_t k = 0; k < n; ++k) {
    const Chord c = chords[k].with_duration(std::nullopt);
    rhythm::arrange(std::span<const Chord>(&c, 1), voicings.subspan(k, 1), pattern, o, out[k]);
  }
  return static_cast<int>(n);
}

void arrange_solos(std::span<const Chord> chords, std::span<const voicing::Voicing> voicings,
                   const rhythm::Pattern& pattern, const rhythm::ArrangeOptions& base,
                   Program& out) {
  out.n_solo =
      arrange_solos(chords, voicings, pattern, base, std::span<rhythm::Arrangement>(out.solo));
}

int slot_of(int note, bool white_keys) {
  const int d = note - kSlotBase;
  if (d < 0) return -1;
  int slot = d;
  if (white_keys) {
    static constexpr std::array<int, 12> kWhite = {0, -1, 1, -1, 2, 3, -1, 4, -1, 5, -1, 6};
    const int w = kWhite[static_cast<std::size_t>(d % 12)];
    if (w < 0) return -1;
    slot = d / 12 * 7 + w;
  }
  return slot < 16 ? slot : -1;
}

// The note with pitch class `key` nearest to `note` (a fifth below to a fourth above).
int nearest_pc(int note, int key) {
  const int pc = ((key % 12) + 12) % 12;
  int c = note - ((note - pc) % 12 + 12) % 12;  // at or below
  if (note - c > 6) c += 12;
  while (c > 127) c -= 12;
  while (c < 0) c += 12;
  return c;
}

void Player::put(const Event& in, std::span<Event> out, int& n) {
  Event e = in;
  if (transpose_ != 0 && e.type != EventType::Control) {
    const int note = e.data1 + transpose_;
    if (note < 0 || note > 127) return;  // on and off alike: stays balanced
    e.data1 = static_cast<std::uint8_t>(note);
  }
  if (e.bass && e.type != EventType::Control) {  // bass override: remember what sounds
    auto& m = bass_map_[e.channel & 15][e.data1 & 127];
    auto& v = bass_vel_[e.channel & 15][e.data1 & 127];
    if (e.type == EventType::NoteOn) {
      m = static_cast<std::int8_t>(bass_key_ >= 0 ? nearest_pc(e.data1, bass_key_) : e.data1);
      v = std::max<std::uint8_t>(e.data2, 1);
      e.data1 = static_cast<std::uint8_t>(m);
    } else {
      if (m >= 0) e.data1 = static_cast<std::uint8_t>(m);
      m = -1;
      v = 0;
    }
    e.bass = 0;
  }
  const int k = tracker_.process(e, tmp_);
  for (int j = 0; j < k; ++j) {
    const Event& x = tmp_[static_cast<std::size_t>(j)];
    if (x.type == EventType::NoteOn) on_since_[x.channel & 15][x.data1 & 127] = x.ppq;
    if (n < static_cast<int>(out.size())) out[static_cast<std::size_t>(n++)] = x;
  }
}

void Player::release_all(double ppq, std::span<Event> out, int& n) {
  const int k = tracker_.all_off(ppq, std::span<Event>(scratch_));
  for (int j = 0; j < k && n < static_cast<int>(out.size()); ++j)
    out[static_cast<std::size_t>(n++)] = scratch_[static_cast<std::size_t>(j)];
  for (auto& ch : bass_map_) ch.fill(-1);
  for (auto& ch : bass_vel_) ch.fill(0);
}

void Player::rebass(int key, double at, std::span<Event> out, int& n) {
  bass_key_ = key;
  for (int ch = 0; ch < 16; ++ch)
    for (int note = 0; note < 128; ++note) {
      auto& m = bass_map_[static_cast<std::size_t>(ch)][static_cast<std::size_t>(note)];
      const auto v = bass_vel_[static_cast<std::size_t>(ch)][static_cast<std::size_t>(note)];
      if (v == 0 || m < 0) continue;
      const int to = key >= 0 ? nearest_pc(note, key) : note;
      if (to == m) continue;
      const auto c8 = static_cast<std::uint8_t>(ch);
      put({at, EventType::NoteOff, c8, static_cast<std::uint8_t>(m), 0}, out, n);
      put({at, EventType::NoteOn, c8, static_cast<std::uint8_t>(to), v}, out, n);
      m = static_cast<std::int8_t>(to);
    }
}

int Player::chord_at(double pos) const {
  if (!has_) return -1;
  const auto& a = programs_.read_buffer().arrangement;
  if (a.n == 0 || a.loop_length <= 0) return -1;
  if (a.loop) {
    pos = std::fmod(pos, a.loop_length);
    if (pos < 0) pos += a.loop_length;
  } else if (pos < 0 || pos >= a.loop_length) {
    return -1;
  }
  for (int k = 0; k < a.n; ++k) {
    const auto& s = a.slots[static_cast<std::size_t>(k)];
    if (pos >= s.start - kEps && pos < s.start + s.length - kEps) return k;
  }
  return -1;
}

double Player::takeover(double pos, double origin, bool solo) const {
  const auto& a = programs_.read_buffer().arrangement;
  const double bar = a.bar_length > 0 ? a.bar_length : 4.0;
  const double x = pos - origin;
  const double next_bar = origin + std::ceil(x / bar - kEps) * bar;
  if (solo || (programs_.fresh_flags() & kTakeAtChange) == 0 || a.n == 0 || a.loop_length <= 0)
    return std::max(pos, next_bar);
  // The next chord change: the earliest slot start at or after `pos` (the turnaround's too).
  double best = 1e300;
  const int count = a.n + (a.has_turnaround ? 1 : 0);
  for (int k = 0; k < count; ++k) {
    const double s = a.slots[static_cast<std::size_t>(k)].start;
    const double at = a.loop ? s + std::ceil((x - s) / a.loop_length - kEps) * a.loop_length
                             : (s >= x - kEps ? s : 1e300);
    best = std::min(best, at);
  }
  return best < 1e299 ? std::max(pos, origin + best) : std::max(pos, next_bar);
}

void Player::update_playing() {
  if (mode_ == PlayMode::Progression)
    playing_ = prog_on_ ? chord_at(prog_pos_ - prog_origin_) : -1;
  else if (held())
    playing_ = held_slot_;
  else if (was_playing_ && !keyed())
    playing_ = chord_at(last_end_ - origin_);
  else
    playing_ = -1;
}

void Player::chase(double at, const rhythm::PerformParams& p, std::span<Event> out, int& n) {
  if (!has_) return;
  const auto& arr = seq();
  const int k = perf_.chase(arr, p, at - origin_, std::span<Event>(scratch_));
  for (int j = 0; j < k; ++j) {
    Event e = scratch_[static_cast<std::size_t>(j)];
    e.ppq = at;
    put(e, out, n);
  }
}

void Player::render(double begin, double end, const rhythm::PerformParams& p, std::span<Event> out,
                    int& n, bool chased) {
  if (end <= begin || !has_) return;
  const Program& prog = programs_.read_buffer();
  const bool solo = held();
  if (!solo && keyed()) return;
  // A held slot plays on the song grid (origin 0); the sequence on its own loop origin.
  const double origin = solo ? 0.0 : origin_;
  rhythm::Performer& perf = solo ? solo_perf_ : perf_;
  const auto& arr = solo ? held_arr() : prog.seq(level_);
  const int k = perf.render(arr, p, begin - origin, end - origin, std::span<Event>(scratch_));
  for (int j = 0; j < k; ++j) {
    Event e = scratch_[static_cast<std::size_t>(j)];
    if (chased && e.type == EventType::NoteOff && e.ppq <= begin - origin + kEps) continue;
    e.ppq += origin;
    // The pattern's own hit at a key press is the strike already sounding.
    if (e.type == EventType::NoteOn && e.ppq < strike_at_ + kStrikeMerge &&
        e.ppq >= strike_at_ - kEps)
      continue;
    // Rounding when shifting by the origin must not move an event out of its window.
    e.ppq = std::clamp(e.ppq, begin, std::nextafter(end, begin));
    put(e, out, n);
  }
}

void Player::pass_through(const Keys& keys, double at, const rhythm::PerformParams& p,
                          std::span<Event> out, int& n) {
  const bool follow = keys.mode == PlayMode::Follow;
  for (const KeyEvent& k : keys.events) {
    auto& ch = thru_[k.note & 127];
    if (ch != 0) {  // a new strike or a release ends the note sounding
      if (n < static_cast<int>(out.size()))
        out[static_cast<std::size_t>(n++)] = {at, EventType::NoteOff,
                                              static_cast<std::uint8_t>(ch - 1), k.note, 0};
      ch = 0;
    }
    if (follow && k.velocity > 0 && n < static_cast<int>(out.size())) {
      ch = static_cast<std::uint8_t>((p.chord_channel & 15) + 1);
      out[static_cast<std::size_t>(n++)] = {at, EventType::NoteOn,
                                            static_cast<std::uint8_t>(ch - 1), k.note, k.velocity};
    }
  }
}

void Player::release_thru(double at, std::span<Event> out, int& n) {
  for (int note = 0; note < 128; ++note) {
    auto& ch = thru_[static_cast<std::size_t>(note)];
    if (ch == 0) continue;
    if (n < static_cast<int>(out.size()))
      out[static_cast<std::size_t>(n++)] = {at, EventType::NoteOff,
                                            static_cast<std::uint8_t>(ch - 1),
                                            static_cast<std::uint8_t>(note), 0};
    ch = 0;
  }
}

void Player::release_audition(double at, std::span<Event> out, int& n) {
  for (int i = 0; i < n_aud_; ++i)
    if (n < static_cast<int>(out.size()))
      out[static_cast<std::size_t>(n++)] = {at, EventType::NoteOff,
                                            aud_[static_cast<std::size_t>(i)].first,
                                            aud_[static_cast<std::size_t>(i)].second, 0};
  n_aud_ = 0;
}

void Player::audition(const Keys& keys, double at, const rhythm::PerformParams& p,
                      std::span<Event> out, int& n) {
  if (keys.audition == aud_slot_) return;
  release_audition(at, out, n);
  aud_slot_ = keys.audition;
  if (aud_slot_ < 0 || !has_ || aud_slot_ >= programs_.read_buffer().n_solo) return;
  const auto& v =
      programs_.read_buffer().solo[static_cast<std::size_t>(aud_slot_)].slots[0].voicing;
  auto strike_one = [&](int channel, int note) {
    if (n_aud_ >= static_cast<int>(aud_.size()) || n >= static_cast<int>(out.size())) return;
    const auto ch = static_cast<std::uint8_t>(channel & 15);
    const auto nt = static_cast<std::uint8_t>(note);
    aud_[static_cast<std::size_t>(n_aud_++)] = {ch, nt};
    out[static_cast<std::size_t>(n++)] = {at, EventType::NoteOn, ch, nt, 100};
  };
  if (p.bass_mode != rhythm::BassMode::Off && v.bass >= 0) strike_one(p.bass_channel, v.bass);
  for (const auto note : v.upper()) strike_one(p.chord_channel, note);
}

void Player::reset_keys() {
  held_note_ = held_slot_ = held_any_ = -1;
  prog_on_ = prog_down_ = false;
  prog_note_ = -1;
  transpose_ = 0;
  level_ = kNeutralLevel;
  strike_at_ = -1e300;
  for (auto& ch : on_since_) ch.fill(kNever);
}

int Player::progression(const Transport& t, const rhythm::PerformParams& p, std::span<Event> out,
                        int n, const Keys& keys) {
  const int first = n;
  const double len = t.end - t.begin;  // the block in beats, whatever the host transport does
  // Keys: start, transpose in place, stop (release, or the latched key pressed again).
  bool restart = false, retarget = false, stop = false;
  for (const KeyEvent& k : keys.events) {
    if (k.velocity > 0) {
      if (prog_on_ && k.note == prog_note_ && !prog_down_) {  // latched: the same key stops
        prog_on_ = false;
        prog_note_ = -1;
        stop = true;
        restart = retarget = false;
        continue;
      }
      if (!prog_on_) {
        prog_on_ = true;
        restart = true;
      } else {
        retarget = true;
      }
      prog_note_ = k.note;
      prog_down_ = true;
      level_ = velocity_level(k.velocity);  // released and chased below: safe to switch
    } else if (k.note == prog_note_ && prog_down_) {
      prog_down_ = false;
      if (!keys.latch) {
        prog_on_ = false;
        prog_note_ = -1;
        stop = true;
        restart = retarget = false;
      }
    }
  }
  if (prog_on_ && !prog_down_ && !keys.latch) {  // latch let go (parameter or pedal)
    prog_on_ = false;
    prog_note_ = -1;
    stop = true;
    restart = retarget = false;
  }
  if (programs_.fresh() && !prog_on_) adopt(0.0, false);
  if (!has_) return n;
  // Work in sequence time; converted to host time at the end. A restart resets the sequence
  // clock first, so its releases are stamped at the block start like everything after them
  // (not at the old position, which would put them after the new strike).
  if (restart) prog_pos_ = prog_origin_ = 0.0;
  if (stop || restart || retarget) release_all(prog_pos_, out, n);
  if (restart) {
    if (programs_.fresh()) adopt(0.0, false);  // the newest progression, from its start
    perf_.invalidate();
    for (auto& ch : on_since_) ch.fill(kNever);
  }
  if (!prog_on_) {
    transpose_ = 0;
  } else if (len > 0) {
    if (restart || retarget) {
      // The pressed key is the tonic heard; the Key's tonic in the C3 octave plays as written.
      transpose_ = prog_note_ - (kSlotBase + keys.tonic);
      // From the press: what sounds at this point of the sequence (on a restart, what the
      // previous pass ties into chord 1, e.g. a pushed first chord).
      origin_ = prog_origin_;
      chase(prog_pos_, p, out, n);
    }
    sweep(prog_pos_, out, n);
    double from = prog_pos_;
    const double end = prog_pos_ + len;
    bool chased = restart || retarget;
    if (programs_.fresh()) {
      // A new progression takes over at the next bar of the sequence (a re-voice at the next
      // chord change).
      const double at = takeover(from, prog_origin_, false);
      if (at < end) {
        origin_ = prog_origin_;
        render(from, at, p, out, n, chased);
        release_all(at, out, n);
        adopt(at, true);
        prog_origin_ = origin_;
        chase(at, p, out, n);
        from = at;
        chased = true;
      }
    }
    origin_ = prog_origin_;
    render(from, end, p, out, n, chased);
  }
  // Sequence time -> host time.
  const double shift = t.begin - prog_pos_;
  for (int i = first; i < n; ++i) {
    Event& e = out[static_cast<std::size_t>(i)];
    e.ppq = std::clamp(e.ppq + shift, t.begin, len > 0 ? std::nextafter(t.end, t.begin) : t.begin);
  }
  if (prog_on_) prog_pos_ += std::max(0.0, len);
  return n;
}

bool Player::held() const {
  return held_any_ >= 0 || (held_slot_ >= 0 && has_ && held_slot_ < programs_.read_buffer().n_solo);
}

const rhythm::Arrangement& Player::held_arr() const {
  return held_any_ >= 0 ? any_held_ : programs_.read_buffer().solo_at(level_, held_slot_);
}

bool Player::handle_keys(const Keys& keys) {
  bool changed = false;
  if (keys.mode != mode_) {
    mode_ = keys.mode;
    changed = true;
  }
  if (mode_ == PlayMode::Follow) {
    // The footswitch plays the top suggestion while down; the notes only pass through.
    if (keys.suggest > 0 && has_ && programs_.read_buffer().has_follow) {
      const Program& prog = programs_.read_buffer();
      held_note_ = kFootswitch;
      held_slot_ = -1;
      held_any_ = 0;
      held_vel_ = keys.suggest_velocity;
      level_ = velocity_level(keys.suggest_velocity);
      any_held_ = prog.follow_at(level_);
      any_chord_ = prog.follow_chord;
      ++any_presses_;
      changed = true;
    } else if (keys.suggest < 0 && held_note_ == kFootswitch) {
      held_note_ = held_slot_ = held_any_ = -1;
      level_ = kNeutralLevel;
      changed = true;
    }
    return changed;
  }
  for (const KeyEvent& k : keys.events) {
    if (k.velocity > 0 && mode_ == PlayMode::AnyKey) {
      // Any-key: every key reaching the player plays the chord on its pitch class. Nothing
      // sounds before the first table arrives.
      if (!has_ || !programs_.read_buffer().has_any) continue;
      const int degree = ((k.note - keys.tonic) % 12 + 12) % 12;
      const Program& prog = programs_.read_buffer();
      held_note_ = k.note;
      held_slot_ = -1;
      held_any_ = degree;
      held_vel_ = k.velocity;
      level_ = velocity_level(k.velocity);
      any_held_ = prog.any_at(level_, degree);  // fixed-size copy: no allocation
      any_chord_ = prog.any_chord[static_cast<std::size_t>(degree)];
      ++any_presses_;
      changed = true;
      continue;
    }
    if (k.velocity > 0) {
      const int slot = slot_of(k.note, keys.white_keys);
      if (slot < 0) continue;
      held_note_ = k.note;
      held_slot_ = slot;
      held_vel_ = k.velocity;
      level_ = velocity_level(k.velocity);  // everything is re-struck: safe to switch here
      changed = true;
    } else if (k.note == held_note_) {
      held_note_ = held_slot_ = held_any_ = -1;
      level_ = kNeutralLevel;  // the sequence plays as set
      changed = true;
    }
  }
  return changed;
}

void Player::strike(double at, const rhythm::PerformParams& p, std::span<Event> out, int& n) {
  const auto& v = held_arr().slots[0].voicing;
  const auto vel = static_cast<std::uint8_t>(std::clamp(held_vel_, 1, 127));
  if (p.bass_mode != rhythm::BassMode::Off && v.bass >= 0)
    put({at, EventType::NoteOn, static_cast<std::uint8_t>(p.bass_channel & 15),
         static_cast<std::uint8_t>(v.bass), vel, 1},
        out, n);
  for (const auto note : v.upper())
    put({at, EventType::NoteOn, static_cast<std::uint8_t>(p.chord_channel & 15),
         static_cast<std::uint8_t>(note), vel},
        out, n);
  strike_at_ = at;
}

void Player::enter(double at, const rhythm::PerformParams& p, bool sequencing, std::span<Event> out,
                   int& n) {
  strike_at_ = -1e300;
  if (held())
    strike(at, p, out, n);
  else if (sequencing)
    chase(at, p, out, n);
}

void Player::sweep(double at, std::span<Event> out, int& n) {
  if (!has_) return;
  const double age = max_age(programs_.read_buffer().arrangement);
  for (int ch = 0; ch < 16; ++ch)
    for (int note = 0; note < 128; ++note) {
      double& since = on_since_[static_cast<std::size_t>(ch)][static_cast<std::size_t>(note)];
      if (since == kNever || since + age > at) continue;
      since = kNever;
      if (tracker_.release(ch, note, at, tmp_) == 1 && n < static_cast<int>(out.size()))
        out[static_cast<std::size_t>(n++)] = tmp_[0];
      for (int w = 0; w < 128; ++w) {  // a swept bass note no longer sounds
        auto& m = bass_map_[static_cast<std::size_t>(ch)][static_cast<std::size_t>(w)];
        if (m == note) {
          m = -1;
          bass_vel_[static_cast<std::size_t>(ch)][static_cast<std::size_t>(w)] = 0;
        }
      }
    }
}

void Player::adopt(double at, bool playing) {
  const bool first = !has_;
  programs_.take();
  has_ = true;
  perf_.invalidate();  // the read buffer may be a reused one
  solo_perf_.invalidate();
  if (programs_.read_buffer().restart || first) origin_ = playing ? at : 0.0;
}

int Player::process(const Transport& t, rhythm::PerformParams p, std::span<Event> out,
                    const Keys& keys) {
  // Events are produced in time order by construction (no sort afterwards: reordering
  // simultaneous events after the tracker has seen them could unbalance notes).
  int n = process_block(t, p, out, keys);
  update_playing();
  return n;
}

int Player::process_block(const Transport& t, rhythm::PerformParams p, std::span<Event> out,
                          const Keys& keys) {
  int n = 0;
  p.tempo_bpm = t.tempo_bpm > 0 ? t.tempo_bpm : p.tempo_bpm;
  if (keys.panic) {  // all notes off; keys forgotten (a latched progression stops)
    release_all(t.begin, out, n);
    release_thru(t.begin, out, n);
    release_audition(t.begin, out, n);
    reset_keys();
  }
  pass_through(keys, t.begin, p, out, n);
  audition(keys, t.begin, p, out, n);
  if (keys.bass_note != bass_key_) rebass(keys.bass_note, t.begin, out, n);
  if (!has_ && programs_.fresh()) adopt(t.begin, t.playing);
  const bool to_prog = keys.mode == PlayMode::Progression;
  if (to_prog != (mode_ == PlayMode::Progression)) {
    // Into or out of progression mode: start from silence with no key state.
    release_all(t.begin, out, n);
    reset_keys();
    mode_ = keys.mode;
    was_playing_ = false;
  }
  if (to_prog) return progression(t, p, out, n, keys);
  // Any-key: a press must find the newest table, and nothing sounds from the program itself
  // (a held chord is the player's copy), so a new program is taken at once.
  const bool tables = [](PlayMode m) {
    return m == PlayMode::AnyKey || m == PlayMode::Follow;
  }(keys.mode);
  if (tables && keys.mode == mode_ && programs_.fresh()) adopt(t.begin, t.playing);
  const bool keys_changed = handle_keys(keys);
  const bool sequencing = !keyed();
  if (!t.playing) {
    // Stopped: only a held key sounds (its chord, while held).
    const bool stopping = was_playing_;
    if (programs_.fresh()) adopt(t.begin, false);
    if (stopping || keys_changed) {
      release_all(t.begin, out, n);
      if (held()) strike(t.begin, p, out, n);
    }
    for (auto& ch : on_since_) ch.fill(kNever);
    was_playing_ = false;
    return n;
  }
  if (t.end <= t.begin) return n;
  const bool jump = !was_playing_ || std::abs(t.begin - last_end_) > 1e-6;
  was_playing_ = true;
  last_end_ = t.end;
  if (!has_) return n;
  sweep(t.begin, out, n);
  double from = t.begin;
  bool chased = false;
  if (jump) {
    // Start or jump: the loop follows the song grid (origin 0), so bar 1 plays chord 1 and
    // any position plays what belongs there.
    release_all(t.begin, out, n);
    if (programs_.fresh()) adopt(t.begin, false);
    origin_ = 0.0;
    perf_.invalidate();
    solo_perf_.invalidate();
    enter(t.begin, p, sequencing, out, n);
    chased = true;
  } else if (keys_changed) {
    // A slot key pressed or released (or the play mode changed): what sounds changes now.
    release_all(t.begin, out, n);
    solo_perf_.invalidate();
    enter(t.begin, p, sequencing, out, n);
    chased = true;
  }
  if (programs_.fresh() && (mode_ == PlayMode::AnyKey || mode_ == PlayMode::Follow)) {
    // Any-key: nothing sounds from the program itself (a held chord is the player's copy), and
    // the next press must find the newest table: take it now.
    adopt(t.begin, true);
  }
  if (programs_.fresh()) {
    // Take over at the next bar line of the current loop (now, if the block starts on one); a
    // re-voice at the next chord change. A held slot (one chord) at the next bar.
    const double at = takeover(t.begin, origin_, held());
    if (at < t.end) {
      render(from, at, p, out, n, chased);
      release_all(at, out, n);
      adopt(at, true);
      solo_perf_.invalidate();
      enter(at, p, sequencing, out, n);
      from = at;
      chased = true;
    }
  }
  render(from, t.end, p, out, n, chased);
  return n;
}

}  // namespace chordgen::device
