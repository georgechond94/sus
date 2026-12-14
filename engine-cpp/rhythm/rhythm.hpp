// Rhythm and performance engine (docs/DESIGN.md "Rhythm and performance engine").
//
// An Arrangement (built off the audio thread, immutable) places voiced chords on the timeline
// and holds the pattern. A Performer renders the MIDI events whose times fall in a window of
// host musical time (PPQ, quarter notes) with the playback transforms applied: swing,
// syncopation, strum, humanise, gate/legato, density, dynamics, variation, sustain pedal and
// bass modes.
//
// Rendering is stateless: every event is a pure function of (arrangement, params, seed, loop
// index, step), using counter-based hashes instead of a running RNG. Transport jumps and
// loops therefore re-render exactly, recordings replay identically, and nothing can drift:
// event times come straight from the host's PPQ. A NoteTracker guarantees note-offs on stop,
// jump and progression change. render() never allocates, locks or does I/O.
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

#include <nlohmann/json_fwd.hpp>

#include "core/chord.hpp"
#include "voicing/voicing.hpp"

namespace chordgen::rhythm {

enum class Voices : std::uint8_t { All, Upper, Top, Bass, NoBass };
enum class PatternKind : std::uint8_t { Hits, Sustain, Arp };
enum class ArpOrder : std::uint8_t { Up, Down, UpDown, Random, AsPlayed };
enum class StrumDir : std::uint8_t { Pattern, None, Down, Up, Alternate, Random };
enum class HarmonicRhythm : std::uint8_t { Even, LongShort, Model, Custom };
enum class Dynamics : std::uint8_t { Flat, Build, Swell, Fade };
// Groove template (ADR 0012): fixed micro-timing and velocity by position in the bar.
enum class Feel : std::uint8_t { Straight, LaidBack, OnTop, Pocket };
// Where a hit sits on the (unswung) grid: bar downbeat, beat, 8th offbeat, other 16th.
enum class Metric : std::uint8_t { Downbeat, Beat, Eighth, Sixteenth };
enum class BassMode : std::uint8_t { Root, Alternate, Walking, Pedal, Off };

struct Step {
  std::int16_t step = 0;
  float p = 1.0f;
  std::uint8_t vel = 96;
  bool accent = false;
  float len = 1.0f;  // steps
  Voices voices = Voices::All;
  bool tie = false;
  bool push = false;   // plays the next chord (anticipation)
  float nudge = 0.0f;  // fixed offset in steps
};

struct Pattern {
  std::array<char, 40> name{};
  PatternKind kind = PatternKind::Sustain;
  int steps_per_bar = 16;
  int bars = 1;
  int swing_grid = 8;  // 8ths or 16ths
  StrumDir strum = StrumDir::None;
  ArpOrder arp_order = ArpOrder::Up;
  int arp_octaves = 1;
  bool arp_bass = false;
  std::array<Step, 64> steps{};
  int n_steps = 0;
};

// Parses a presets/patterns/*.json file (schemas/pattern.schema.json). Throws on bad input.
Pattern pattern_from_json(const nlohmann::json& j);

struct PerformParams {
  double swing = 0.5;        // 0.50 .. 0.75
  int swing_grid = 0;        // 0: the pattern's default; 8 or 16
  double syncopation = 0.0;  // 0..1
  double strum_ms = 0.0;     // 0..120
  StrumDir strum_dir = StrumDir::Pattern;
  double strum_curve = 0.0;  // -1 accelerating .. +1 decelerating
  Feel feel = Feel::Straight;
  double feel_amount = 1.0;   // 0..2, scales the template
  double humanize_ms = 0.0;   // 0..25
  double humanize_vel = 0.0;  // 0..20
  int velocity = 96;          // 1..127, level of an unaccented pattern hit of velocity 96
  int accent_depth = 12;
  int top_boost = 6;  // added to the top voice
  Dynamics dynamics = Dynamics::Flat;
  double gate = 0.9;  // 0.05..1
  bool legato = false;
  double density = 1.0;    // 0..1; at 0 only downbeat hits remain
  double variation = 0.0;  // 0..1
  bool sustain_pedal = false;
  BassMode bass_mode = BassMode::Root;
  int chord_channel = 0;  // MIDI channels, 0-based
  int bass_channel = 1;
  std::uint64_t seed = 1;
  double tempo_bpm = 120.0;  // needed to turn milliseconds (strum, humanise) into beats
};

inline constexpr int kMaxSlots = 17;  // 16 chords + an optional turnaround

struct Slot {
  double start = 0.0;  // PPQ within the loop
  double length = 0.0;
  voicing::Voicing voicing{};
  voicing::Voicing alternate{};        // another inversion, used by variation
  std::array<std::int8_t, 16> walk{};  // walking bass, one note per beat
  int n_walk = 0;
  std::int8_t fifth = -1;  // the bass's fifth, for alternating bass
};

struct Arrangement {
  std::array<Slot, kMaxSlots> slots{};
  int n = 0;  // chord slots (the turnaround, if any, is slots[n])
  bool has_turnaround = false;
  double loop_length = 0.0;  // PPQ
  double bar_length = 4.0;   // PPQ
  int beats_per_bar = 4;
  int tonic = 0;
  bool loop = true;
  Pattern pattern{};
};

struct ArrangeOptions {
  HarmonicRhythm harmonic_rhythm = HarmonicRhythm::Even;
  int bars = 0;  // loop length in bars for Even / LongShort; 0 = one bar per chord
  std::array<double, 16> custom_beats{};  // Custom: beats per chord
  int meter_num = 4, meter_den = 4;
  bool loop = true;
  int tonic = 0;
  int bass_low = 28, bass_high = 52;
};

// Places chords and their voicings on the timeline (off the audio thread).
// `turnaround` (optional) is a passing chord the model generated for the last two beats,
// used by variation above 60% when looping.
void arrange(std::span<const Chord> chords, std::span<const voicing::Voicing> voicings,
             const Pattern& pattern, const ArrangeOptions& opt, Arrangement& out,
             const voicing::Voicing* turnaround = nullptr, const Chord* turnaround_chord = nullptr);

enum class EventType : std::uint8_t { NoteOn, NoteOff, Control };

struct Event {
  double ppq = 0.0;
  EventType type = EventType::NoteOn;
  std::uint8_t channel = 0;
  std::uint8_t data1 = 0;  // note or controller
  std::uint8_t data2 = 0;  // velocity or value
  std::uint8_t bass = 0;   // 1: the bass line's note (whatever its channel), e.g. for overrides
};

inline constexpr int kMaxHits = 1024;

struct Hit {
  double t = 0.0;       // PPQ from the loop start, transforms applied (except per-note ones)
  double length = 0.0;  // PPQ before gate
  float vel = 96.0f;
  Voices voices = Voices::All;
  std::int8_t slot = 0;
  bool alternate = false;
  bool accent = false;
  bool arp = false;
  bool walk = false;         // generated walking-bass hit
  std::int16_t ordinal = 0;  // hit number within its chord (arp / alternating bass)
  StrumDir dir = StrumDir::None;
  Metric metric = Metric::Downbeat;
};

struct FeelOffset {
  double ms = 0.0;   // + late, - early
  double vel = 0.0;  // added velocity
};
// The template's offset for a chord note at `m`; bass notes get 60 % of the timing.
FeelOffset feel_offset(Feel f, Metric m);

class Performer {
 public:
  // Appends the events whose times fall in [begin, end) (PPQ, host time) to `out`, sorted by
  // time; returns how many were written (stops at out.size()).
  int render(const Arrangement& arr, const PerformParams& p, double begin, double end,
             std::span<Event> out);

  // Note-ons, stamped at `at`, for every note that should already be sounding there (it
  // started before `at` and ends after it), and the sustain pedal if it is down. Send them on
  // transport start or jump, followed by render(at, ...): ties, pushes and long chords are
  // then heard wherever playback starts. No allocation.
  int chase(const Arrangement& arr, const PerformParams& p, double at, std::span<Event> out);

  // Forget cached hits. Call when an Arrangement's contents change in place (a reused buffer).
  void invalidate() { cached_arr_ = nullptr; }

  // The hits of loop repetition `loop_index` (for tests and the harness).
  std::span<const Hit> hits(const Arrangement& arr, const PerformParams& p,
                            std::int64_t loop_index);

 private:
  int build(const Arrangement& arr, const PerformParams& p, std::int64_t loop,
            std::span<Hit> out) const;
  std::array<Hit, kMaxHits> hits_{};
  std::array<Event, 4096> scratch_{};  // chase(): one beat of events at a time
  int n_hits_ = 0;
  std::int64_t cached_loop_ = -1;
  const Arrangement* cached_arr_ = nullptr;
  PerformParams cached_params_{};
};

// Keeps note-ons and note-offs balanced: drops offs for notes not sounding, re-strikes a
// sounding note with an off first (counting overlaps, so the older note's off doesn't end the
// new one), and releases everything on stop / jump / change.
class NoteTracker {
 public:
  // Returns how many events were written to `out` for this input (0, 1 or 2).
  int process(const Event& e, std::span<Event> out);
  // Note-offs (and sustain off) for everything sounding, stamped at `ppq`.
  int all_off(double ppq, std::span<Event> out);
  // Ends one note however many overlaps it has; returns 1 (the off written) or 0.
  int release(int channel, int note, double ppq, std::span<Event> out);
  int sounding() const;

 private:
  std::array<std::array<std::uint8_t, 128>, 16> on_{};
  std::array<bool, 16> pedal_{};
};

std::string_view to_string(PatternKind k) noexcept;

}  // namespace chordgen::rhythm
