// Every user control, with a stable ID (docs/DESIGN.md "Parameters": IDs never change after the
// first release). The Max device exposes each one as a live.* parameter with the same name;
// a JUCE build would use the same table for its AudioProcessorValueTreeState.
#pragma once

#include <array>
#include <string_view>

namespace chordgen::device {

enum class P : int {
  // Generation
  Key,
  Mode,
  Style,
  Complexity,
  Surprise,
  Chords,
  Loop,
  Strength,
  // Voicing
  VoicingStyle,
  Voices,
  VoicingDensity,
  Register,
  Spread,
  MelodicTop,
  BassMode,
  BassChannel,
  Smoothness,
  RootPosition,
  BassInversions,
  // Rhythm
  Pattern,
  HarmonicRhythm,
  Bars,
  Pace,
  Swing,
  SwingGrid,
  Syncopation,
  StrumMs,
  StrumDir,
  StrumCurve,
  Feel,
  FeelAmount,
  HumanizeMs,
  HumanizeVel,
  Velocity,
  Accent,
  Dynamics,
  Gate,
  Legato,
  Density,
  Variation,
  Pedal,
  // Performance
  PlayMode,
  SlotLayout,
  Latch,
  VelocityTarget,
  ModDepth,
  BendEnable,
  KeyZones,
  Count
};
inline constexpr int kNumParams = static_cast<int>(P::Count);

enum class Kind { Continuous, Int, Toggle, Enum };

struct ParamSpec {
  std::string_view id;  // stable: never rename after release
  std::string_view label;
  Kind kind;
  float min, max, def;
  std::string_view options;  // '|'-separated labels for Enum
};

// Ordered like the enum.
inline constexpr std::array<ParamSpec, kNumParams> kParams = {{
    {"key", "Key", Kind::Enum, 0, 11, 0, "C|D♭|D|E♭|E|F|F♯|G|A♭|A|B♭|B"},
    {"mode", "Mode", Kind::Enum, 0, 3, 0, "major|minor|dorian|mixolydian"},
    {"style", "Style", Kind::Enum, 0, 11, 0,
     "auto|pop|rock|folk|jazz|blues|soul/r&b|gospel|latin|electronic|cinematic|other"},
    {"cplx", "Complexity", Kind::Continuous, 1, 5, 2.5f, ""},
    {"surprise", "Surprise", Kind::Continuous, 0, 100, 0, ""},
    {"chords", "Chords", Kind::Int, 1, 16, 4, ""},
    {"loop", "Loop", Kind::Toggle, 0, 1, 1, ""},
    {"strength", "Style strength", Kind::Continuous, 1, 3, 1, ""},

    {"voicing", "Voicing", Kind::Enum, 0, 11, 11,
     "close|open|drop 2|drop 3|drop 2+4|shell|rootless A|rootless B|quartal|spread|upper "
     "structure|auto"},
    {"voices", "Voices", Kind::Int, 3, 6, 4, ""},
    {"vdensity", "Voicing density", Kind::Continuous, 0, 100, 100, ""},
    {"register", "Register", Kind::Int, 48, 76, 64, ""},
    {"spread", "Spread", Kind::Continuous, 0, 100, 50, ""},
    {"melodic_top", "Melodic top", Kind::Toggle, 0, 1, 0, ""},
    {"bass_mode", "Bass", Kind::Enum, 0, 4, 0, "root|alternate|walking|pedal|off"},
    {"bass_channel", "Bass channel", Kind::Int, 1, 16, 2, ""},
    {"smoothness", "Voice leading", Kind::Continuous, 0, 200, 100, ""},
    {"root_pos", "Root position", Kind::Toggle, 0, 1, 0, ""},
    {"bass_inv", "Bass inversions", Kind::Continuous, 0, 100, 50, ""},

    {"pattern", "Pattern", Kind::Enum, 0, 18, 0,
     "sustain|pulse quarters|pulse 8ths|charleston|two-feel|anticipation|neo-soul push|house "
     "stabs|reggae skank|bossa comp|gospel shout|broken chord|arp up|arp down|arp up-down|arp "
     "random|arp as played|strum 8ths|strum 16ths"},
    {"harm_rhythm", "Harmonic rhythm", Kind::Enum, 0, 3, 2, "even|long-short|natural|custom"},
    {"bars", "Bars", Kind::Int, 0, 16, 0, ""},
    {"pace", "Pace", Kind::Enum, 0, 2, 1, "slow|medium|fast"},
    {"swing", "Swing", Kind::Continuous, 50, 75, 50, ""},
    {"swing_grid", "Swing grid", Kind::Enum, 0, 2, 0, "pattern|8ths|16ths"},
    {"syncopation", "Push", Kind::Continuous, 0, 100, 17, ""},
    {"strum", "Strum", Kind::Continuous, 0, 120, 0, ""},
    {"strum_dir", "Strum direction", Kind::Enum, 0, 5, 0, "pattern|none|down|up|alternate|random"},
    {"strum_curve", "Strum curve", Kind::Continuous, -1, 1, 0, ""},
    {"feel", "Feel", Kind::Enum, 0, 3, 1, "straight|laid back|on top|pocket"},
    {"feel_amount", "Feel amount", Kind::Continuous, 0, 200, 100, ""},
    {"humanize", "Humanise", Kind::Continuous, 0, 25, 0, ""},
    {"humanize_vel", "Humanise velocity", Kind::Continuous, 0, 20, 0, ""},
    {"velocity", "Velocity", Kind::Int, 1, 127, 96, ""},
    {"accent", "Accent", Kind::Int, 0, 40, 12, ""},
    {"dynamics", "Dynamics", Kind::Enum, 0, 3, 0, "flat|build|swell|fade"},
    {"gate", "Gate", Kind::Continuous, 5, 100, 90, ""},
    {"legato", "Legato", Kind::Toggle, 0, 1, 0, ""},
    {"density", "Density", Kind::Continuous, 0, 100, 100, ""},
    {"variation", "Variation", Kind::Continuous, 0, 100, 0, ""},
    {"pedal", "Sustain pedal", Kind::Toggle, 0, 1, 0, ""},

    {"play_mode", "Play mode", Kind::Enum, 0, 4, 4, "slot|any-key|sequencer|follow|progression"},
    {"slot_layout", "Slot keys", Kind::Enum, 0, 1, 0, "chromatic|white keys"},
    {"latch", "Latch", Kind::Toggle, 0, 1, 0, ""},
    {"vel_target", "Velocity shapes", Kind::Enum, 0, 2, 1, "off|spread|brightness"},
    {"mod_depth", "Mod wheel tension", Kind::Continuous, 0, 100, 100, ""},
    {"bend", "Pitch bend reharm", Kind::Toggle, 0, 1, 1, ""},
    {"key_zones", "Key zones", Kind::Toggle, 0, 1, 1, ""},
}};

// Built-in pattern file names, in the order of the "pattern" enum.
inline constexpr std::array<std::string_view, 19> kPatternFiles = {
    "sustain",      "pulse_quarters", "pulse_8ths",  "charleston",   "two_feel",
    "anticipation", "neo_soul_push",  "house_stabs", "reggae_skank", "bossa_comp",
    "gospel_shout", "broken_chord",   "arp_up",      "arp_down",     "arp_updown",
    "arp_random",   "arp_as_played",  "strum_8ths",  "strum_16ths"};

constexpr const ParamSpec& spec(P p) {
  return kParams[static_cast<std::size_t>(p)];
}

}  // namespace chordgen::device
