// Voicing engine (docs/DESIGN.md "Voicing engine"): candidate voicings per chord in every style,
// then the cheapest path through the whole progression (Viterbi), so voice leading is planned
// across all chords. Deterministic. Real-time safe: a VoicingEngine owns fixed-capacity
// buffers, so voice() never allocates, locks or does I/O.
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

#include "core/chord.hpp"

namespace chordgen::voicing {

enum class Style : std::uint8_t {
  Close,
  Open,
  Drop2,
  Drop3,
  Drop24,
  Shell,
  RootlessA,
  RootlessB,
  Quartal,
  Spread,
  UpperStructure,
  Auto,
};
inline constexpr int kNumStyles = 12;
std::string_view to_string(Style s) noexcept;
bool style_from_string(std::string_view s, Style& out) noexcept;

// Lowest pitch at which each interval (1..7 semitones) may appear between adjacent voices.
// Spec defaults: m2 >= E3, M2 >= Eb3, m3 >= C3, M3 >= Bb2, 4th/tritone >= A2, 5th >= Bb1.
struct LowIntervalLimits {
  std::array<int, 8> lowest = {0, 52, 51, 48, 46, 45, 45, 34};
};

struct Params {
  Style style = Style::Auto;
  int voices = 4;            // upper voices, 3..6 (fixed-size styles ignore it)
  double density = 1.0;      // 0: required tones only; 1: fill up to `voices` with colour tones
  int register_center = 64;  // preferred mean pitch of the upper voices (E4)
  int range_low = 48, range_high = 79;  // upper voices (C3..G5)
  int bass_low = 28, bass_high = 52;    // bass voice (E1..E3)
  double spread = 0.5;                  // 0 tight .. 1 wide
  double span_weight = 0.05;     // how hard the span is pulled to its target (10 + 20 * spread)
  double register_weight = 0.1;  // how hard the mean pitch is pulled to register_center
  // Styles offered besides the chosen one (bit i = Style i), with no style bonus: e.g. open
  // shapes so a wide span target can be met whatever the style (velocity levels, ADR 0022).
  std::uint16_t extra_styles = 0;
  bool melodic_top = false;  // top voice moves stepwise (leap weight 3.0 instead of 0.8)
  // Voice leading: weight on movement between chords (0 = ignore it, 1 = default, 2 = tightest).
  double smoothness = 1.0;
  // False: upper voices always in root position (root lowest) where the style has a root.
  bool inversions = true;
  // 0: the bass is always the written bass (root, or the slash bass). Above 0 the engine may
  // put the 3rd, 5th or 7th of chords without a written slash bass in the bass when that
  // makes a smoother bass line; 1 = whenever it is smoother.
  double bass_inversions = 0.0;
  int complexity = 3;  // 1..5: which styles Auto prefers
  LowIntervalLimits limits{};
};

// Per-chord choices that override the planner (saved with the progression, like locks).
enum class BassChoice : std::int8_t { Auto = -1, Root = 0, Third = 1, Fifth = 2, Seventh = 3 };
struct ChordOverride {
  BassChoice bass = BassChoice::Auto;
  // Upper voices moved this many inversions up (+) or down (-) from what the planner chose;
  // the chords around it are then re-planned to lead smoothly into and out of it.
  std::int8_t shift = 0;
  bool active() const { return bass != BassChoice::Auto || shift != 0; }
};

inline constexpr int kMaxNotes = 8;
inline constexpr int kMaxChords = 16;
inline constexpr int kMaxCandidates = 192;

struct Voicing {
  std::array<std::int8_t, kMaxNotes> notes{};  // MIDI notes of the upper voices, ascending
  std::int8_t count = 0;
  std::int8_t bass = -1;  // MIDI bass note (written bass, or a chosen inversion)
  Style style = Style::Close;

  std::span<const std::int8_t> upper() const {
    return {notes.data(), static_cast<std::size_t>(count)};
  }
  int top() const { return count ? notes[static_cast<std::size_t>(count - 1)] : -1; }
};

class VoicingEngine {
 public:
  // Voices `chords` (key-relative) in the key with tonic `tonic`. Writes chords.size() voicings
  // to `out` (at most kMaxChords). `previous` (optional) is the voicing sounding before the
  // first chord, so re-voicing mid-loop keeps continuity. Returns the number written.
  // `overrides` (optional, one per chord) pins a chord's bass tone or shifts its inversion.
  int voice(std::span<const Chord> chords, int tonic, const Params& p, std::span<Voicing> out,
            const Voicing* previous = nullptr, std::span<const ChordOverride> overrides = {});

  // Candidates generated for one chord (for tests and the harness); valid until the next call.
  std::span<const Voicing> candidates(const Chord& chord, int tonic, const Params& p);

 private:
  int generate(const Chord& chord, int tonic, const Params& p, std::span<Voicing> out) const;
  void plan_bass(std::span<const Chord> chords, int tonic, const Params& p, const Voicing* previous,
                 std::span<const ChordOverride> overrides, std::span<int> bass) const;
  void viterbi(int n, const Params& p, const Voicing* previous, std::span<Voicing> out);

  std::array<std::array<Voicing, kMaxCandidates>, kMaxChords> cand_{};
  std::array<int, kMaxChords> n_cand_{};
  std::array<std::array<float, kMaxCandidates>, kMaxChords> cost_{};
  std::array<std::array<std::int16_t, kMaxCandidates>, kMaxChords> back_{};
};

// Hard rules every output must satisfy (used by tests and debug assertions).
bool satisfies_low_interval_limits(const Voicing& v, const LowIntervalLimits& lim);
bool contains_required_tones(const Voicing& v, const Chord& c, int tonic);

// Total semitone movement between two voicings. Equal voice counts: the optimal one-to-one
// assignment (in 1-D, pairing the sorted notes equals the Hungarian result). Unequal counts:
// the cheapest monotone matching in which a voice may split or merge.
float movement(std::span<const std::int8_t> a, std::span<const std::int8_t> b);

}  // namespace chordgen::voicing
