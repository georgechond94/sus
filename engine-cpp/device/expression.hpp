// Performance expression on chords (docs/DESIGN.md "Expression", ADR 0022): mod-wheel tension
// upgrades, pitch-bend substitutions, velocity levels. Pure functions; worker thread except
// velocity_level, which the audio thread calls.
#pragma once

#include <span>

#include "core/chord.hpp"

namespace chordgen::device {

inline constexpr int kTensionLevels = 5;   // 0 = as written .. 4 = altered
inline constexpr int kVelocityLevels = 5;  // 0 = softest .. 4 = hardest; 2 = as set
inline constexpr int kNeutralLevel = 2;

// The chord upgraded to tension `level` (0..4) by a fixed table per quality family:
// triad -> 7th -> 9th -> 13th (11th for minor-type chords) -> altered. Never removes what is
// written (a written 9th stays at level 1; a written altered 9th is not doubled by a natural
// one). Keeps the degree, slash bass and duration.
Chord upgrade(const Chord& c, int level);

// A dominant: a 7th chord with a major third and minor seventh, or the major triad on the
// fifth degree (V).
bool is_dominant(const Chord& c);

// Bend down: the tritone substitute of a dominant (a 7th chord a tritone away); other
// chords unchanged.
Chord tritone_sub(const Chord& c);

// Bend up: V7 of `target`, lasting as long as `c` (the chord it replaces); `c` unchanged when
// the target cannot be tonicised (diminished, augmented, or `c` already is its V7).
Chord secondary_dominant(const Chord& c, const Chord& target);

// Chord k as a bend gesture plays it (one-shot, ADR 0022): -1 its tritone substitute, +1 the
// secondary dominant of its successor (the first chord's, from the last, when looping; the
// last chord stays without a loop), 0 as written.
Chord bend_substitute(std::span<const Chord> chords, std::size_t k, int bend, bool loop);

// Mod wheel value (0..127) and depth (0..100 %) -> tension level 0..4.
int tension_level(int mod_value, float depth_percent);

// A key's velocity (1..127) -> velocity level 0..4 (2 for the usual playing range).
int velocity_level(int velocity);

}  // namespace chordgen::device
