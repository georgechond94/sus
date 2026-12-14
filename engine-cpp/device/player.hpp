// The device's audio-thread side: turns host transport windows into MIDI events from the
// newest published progression (ADR 0014). No allocation, no locks, no I/O.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <type_traits>

#include "device/expression.hpp"
#include "device/triple_buffer.hpp"
#include "rhythm/rhythm.hpp"
#include "voicing/voicing.hpp"

namespace chordgen::device {

// A progression ready to play, published by the worker thread.
struct Program {
  rhythm::Arrangement arrangement;
  // One looping arrangement per chord (that chord alone with the pattern), for slot keys.
  std::array<rhythm::Arrangement, voicing::kMaxChords> solo{};
  int n_solo = 0;
  bool restart = true;       // a new progression: starts at the swap point. false: re-voiced
                             // or re-arranged, keeps playing from the same loop position.
  std::uint64_t serial = 0;  // increases with every publish
  // Velocity levels (ADR 0022): the same chords voiced for softer and harder playing. Level
  // kNeutralLevel is `arrangement` / `solo`; the others are filled when has_levels.
  bool has_levels = false;
  std::array<rhythm::Arrangement, kVelocityLevels> level_seq{};
  std::array<std::array<rhythm::Arrangement, voicing::kMaxChords>, kVelocityLevels> level_solo{};

  const rhythm::Arrangement& seq(int level) const {
    return has_levels && level != kNeutralLevel ? level_seq[static_cast<std::size_t>(level)]
                                                : arrangement;
  }
  const rhythm::Arrangement& solo_at(int level, int k) const {
    return has_levels && level != kNeutralLevel
               ? level_solo[static_cast<std::size_t>(level)][static_cast<std::size_t>(k)]
               : solo[static_cast<std::size_t>(k)];
  }

  // Any-key mode (ADR 0023): for each root (semitones above the tonic), the chord the model
  // plays there next, alone with the pattern; filled when has_any (and per velocity level when
  // has_levels).
  bool has_any = false;
  std::array<std::optional<Chord>, 12> any_chord{};
  std::array<rhythm::Arrangement, 12> any{};
  std::array<std::array<rhythm::Arrangement, 12>, kVelocityLevels> level_any{};

  // Follow mode (ADR 0024): the top suggested next chord, for the footswitch; filled when
  // has_follow (per velocity level too).
  bool has_follow = false;
  std::optional<Chord> follow_chord;
  rhythm::Arrangement follow{};
  std::array<rhythm::Arrangement, kVelocityLevels> level_follow{};

  const rhythm::Arrangement& follow_at(int level) const {
    return has_levels && level != kNeutralLevel ? level_follow[static_cast<std::size_t>(level)]
                                                : follow;
  }

  const rhythm::Arrangement& any_at(int level, int degree) const {
    return has_levels && level != kNeutralLevel
               ? level_any[static_cast<std::size_t>(level)][static_cast<std::size_t>(degree)]
               : any[static_cast<std::size_t>(degree)];
  }
};

// A held any-key chord is copied into the player, which must not allocate.
static_assert(std::is_trivially_copyable_v<rhythm::Arrangement>);

// Publish flag (TripleBuffer::publish): take the program over at the next chord change of the
// sequence rather than the next bar line (re-voices and expression, ADR 0022).
inline constexpr int kTakeAtChange = 1;

// Fills `out.solo`: each chord alone, looping the pattern over the pattern's length (at least
// a bar), with the arrangement options of the progression. Worker thread.
void arrange_solos(std::span<const Chord> chords, std::span<const voicing::Voicing> voicings,
                   const rhythm::Pattern& pattern, const rhythm::ArrangeOptions& base,
                   Program& out);
// The same into any set of solo arrangements; returns how many were filled.
int arrange_solos(std::span<const Chord> chords, std::span<const voicing::Voicing> voicings,
                  const rhythm::Pattern& pattern, const rhythm::ArrangeOptions& base,
                  std::span<rhythm::Arrangement> out);

// Play modes (parameter "play_mode"). Any-key (ADR 0023): a key plays the model's chord on its
// root (its pitch class above the tonic), like a slot key. Follow (ADR 0024): the player's own
// notes pass through, and the footswitch plays the suggested next chord like a slot key.
// Progression: a held key plays the whole sequence from chord 1, transposed by the key's distance
// from C3, on the device's own clock (ADR 0018).
enum class PlayMode : int { Slot = 0, AnyKey = 1, Sequencer = 2, Follow = 3, Progression = 4 };

// A key from the host, at the start of the block. velocity 0 = released.
struct KeyEvent {
  std::uint8_t note = 0;
  std::uint8_t velocity = 0;
};

struct Keys {
  std::span<const KeyEvent> events{};
  PlayMode mode = PlayMode::Sequencer;
  bool white_keys = false;  // slot keys on white keys only (else chromatic), from C3 (60)
  bool latch = false;       // progression: keeps playing after release; the key again stops. Turned
                            // off (the parameter, or a sustain pedal let go): stops unless held.
  int tonic = 0;            // the Key parameter: the progression is voiced in this key
  int bass_note = -1;       // a held bass-override key (C2-B2): its pitch class is the bass
  bool panic = false;       // all notes off and key state cleared, at the block start
  // Follow mode: the footswitch (+1 went down this block, -1 came up, 0 neither) and its
  // velocity. Key events are the player's own notes, passed through.
  int suggest = 0;
  int suggest_velocity = 100;
  int audition = -1;  // the UI: chord (0-based) to sound as a block chord while >= 0
};

// The slot (0-based) a note plays, or -1 outside the zone.
int slot_of(int note, bool white_keys);

// One audio block of host time.
struct Transport {
  double begin = 0.0;  // PPQ at the block start
  double end = 0.0;    // PPQ at the block end
  bool playing = false;
  double tempo_bpm = 120.0;
};

class Player {
 public:
  explicit Player(TripleBuffer<Program>& programs) : programs_(programs) {
    for (auto& ch : on_since_) ch.fill(kNever);
    for (auto& ch : bass_map_) ch.fill(-1);
  }

  // Events in [t.begin, t.end) (host PPQ), sorted, balanced (every note-on gets its note-off).
  // - Start or jump: the loop follows the song grid (it starts at PPQ 0), and notes that
  //   should already be sounding there are struck (chase).
  // - Stop: everything is released.
  // - A newly published progression takes over at the next bar line: everything is released
  //   there, and a new progression starts its loop at that bar.
  // Slot keys (ADR 0017): a held key plays that chord alone with the pattern, in sync with the
  // song grid, struck at once with the key's velocity; releasing it resumes the sequence
  // (sequencer mode) or silence (slot mode). With the transport stopped a key sounds its
  // chord while held.
  // Returns how many events were written (at most out.size()).
  int process(const Transport& t, rhythm::PerformParams p, std::span<rhythm::Event> out,
              const Keys& keys = {});

  int sounding() const { return tracker_.sounding(); }
  // Progression mode: the semitones the playing key moves the progression by (0 when idle),
  // and whether a key is playing it.
  int transpose() const { return transpose_; }
  bool progression_playing() const { return prog_on_; }
  std::uint64_t serial() const { return has_ ? programs_.read_buffer().serial : 0; }
  // The chord (0-based slot) sounding at the end of the last block, or -1: the held slot's,
  // else where the sequence is (progression or transport). For the UI and "lock current".
  int playing_chord() const { return playing_; }
  // Any-key: how many chords have been struck (one per press), the last one and its voicing as
  // struck. The worker builds the next table from them.
  std::uint32_t any_presses() const { return any_presses_; }
  const std::optional<Chord>& any_chord() const { return any_chord_; }
  const voicing::Voicing& any_voicing() const { return any_held_.slots[0].voicing; }
  bool any_held() const { return held_any_ >= 0; }
  double origin() const { return origin_; }  // host PPQ where the current loop starts

 private:
  int process_block(const Transport& t, rhythm::PerformParams p, std::span<rhythm::Event> out,
                    const Keys& keys);
  void put(const rhythm::Event& e, std::span<rhythm::Event> out, int& n);
  // Bass override: re-strikes sounding bass notes on the new bass key's pitch class.
  void rebass(int key, double at, std::span<rhythm::Event> out, int& n);
  int chord_at(double loop_pos) const;  // slot of the current program at a loop position
  void update_playing();
  const rhythm::Arrangement& seq() const { return programs_.read_buffer().seq(level_); }
  // Where a waiting program takes over: the next bar line, or the next chord change.
  double takeover(double pos, double origin, bool solo) const;
  bool handle_keys(const Keys& keys);           // true: what should sound changed
  bool held() const;                            // a valid slot key (or an any-key chord) is down
  const rhythm::Arrangement& held_arr() const;  // what the held key plays
  bool keyed() const {                          // the sequence does not play by itself
    return mode_ == PlayMode::Slot || mode_ == PlayMode::AnyKey || mode_ == PlayMode::Follow;
  }
  // Follow mode: the player's notes out as played, and their releases in any mode.
  void pass_through(const Keys& keys, double at, const rhythm::PerformParams& p,
                    std::span<rhythm::Event> out, int& n);
  void release_thru(double at, std::span<rhythm::Event> out, int& n);
  // The UI's audition: the chord struck as a block, held until the audition ends; apart from
  // the tracker, like pass-through.
  void audition(const Keys& keys, double at, const rhythm::PerformParams& p,
                std::span<rhythm::Event> out, int& n);
  void release_audition(double at, std::span<rhythm::Event> out, int& n);
  // What should sound from `at`: the held slot's chord struck now, or the sequence chased.
  void enter(double at, const rhythm::PerformParams& p, bool sequencing,
             std::span<rhythm::Event> out, int& n);
  void strike(double at, const rhythm::PerformParams& p, std::span<rhythm::Event> out, int& n);
  int progression(const Transport& t, const rhythm::PerformParams& p, std::span<rhythm::Event> out,
                  int n, const Keys& keys);
  void reset_keys();
  void release_all(double ppq, std::span<rhythm::Event> out, int& n);
  void chase(double at, const rhythm::PerformParams& p, std::span<rhythm::Event> out, int& n);
  // `chased`: a chase just ran at `begin`, which already accounted for note-offs there.
  void render(double begin, double end, const rhythm::PerformParams& p,
              std::span<rhythm::Event> out, int& n, bool chased);
  void sweep(double at, std::span<rhythm::Event> out, int& n);
  void adopt(double at, bool playing);  // take the newest program

  static constexpr double kNever = 1e300;
  TripleBuffer<Program>& programs_;
  bool has_ = false;
  double origin_ = 0.0;
  bool was_playing_ = false;
  double last_end_ = 0.0;
  rhythm::Performer perf_;
  rhythm::Performer solo_perf_;
  int held_note_ = -1;
  int held_slot_ = -1;
  int held_vel_ = 0;
  double strike_at_ = -1e300;  // pattern note-ons this close after a strike merge into it
  PlayMode mode_ = PlayMode::Sequencer;
  // Progression mode: sequence time (beats since the press) at the block start, where the
  // current program's loop starts in it, the playing key and the transposition.
  bool prog_on_ = false;
  bool prog_down_ = false;
  int prog_note_ = -1;
  double prog_pos_ = 0.0;
  double prog_origin_ = 0.0;
  int transpose_ = 0;
  int playing_ = -1;
  int level_ = kNeutralLevel;  // velocity level of the key playing (ADR 0022)
  // Any-key: the held key's root (-1: none) and its chord as struck, kept in the player so a
  // newer table (built after this press) never changes a chord while it is held.
  int held_any_ = -1;
  std::uint32_t any_presses_ = 0;
  std::optional<Chord> any_chord_;
  rhythm::Arrangement any_held_{};
  // Follow: the channel + 1 each passed-through note sounds on (0: silent). Not in the tracker:
  // the generated notes' releases never cut the player's own.
  std::array<std::uint8_t, 128> thru_{};
  int aud_slot_ = -1;
  std::array<std::pair<std::uint8_t, std::uint8_t>, 16> aud_{};  // (channel, note) sounding
  int n_aud_ = 0;
  // Bass override: the held key (-1: none) and, per sounding bass note (channel, pitch as
  // written after transposition), the pitch actually sounding and its velocity (0: silent).
  int bass_key_ = -1;
  std::array<std::array<std::int8_t, 128>, 16> bass_map_{};
  std::array<std::array<std::uint8_t, 128>, 16> bass_vel_{};
  rhythm::NoteTracker tracker_;
  std::array<std::array<double, 128>, 16> on_since_{};  // PPQ of the sounding note's strike
  std::array<rhythm::Event, 4096> scratch_{};
  std::array<rhythm::Event, 4> tmp_{};
};

}  // namespace chordgen::device
