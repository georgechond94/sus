// Chord tones with roles, the input to the voicing engine (docs/DESIGN.md "Voicing engine").
// Real-time safe: fixed capacity, no allocation.
#pragma once

#include <array>
#include <cstdint>

#include "core/chord.hpp"

namespace chordgen::voicing {

// Keep-priority when a chord has more tones than voices (spec): guide tones > altered
// tensions > other extensions > root > 5th. Lower value = dropped first.
enum class Role : std::uint8_t {
  Fifth = 0,    // dropped first overall
  Root = 1,     // dropped next (the bass voice plays it)
  ImpliedNine,  // natural 9 implied by 11/13 (ADR 0002): optional colour
  Extension,    // natural 9/11/13, add9/add11, 6 on a 6th chord
  Altered,      // b9 #9 #11 b13, b5/#5 of dim/aug qualities
  Seventh,      // guide tone (or the 6 of a 6th chord, the bb7 of dim7)
  Third,        // guide tone (or the sus 2/4)
};

struct Tone {
  std::int8_t interval;  // semitones above the root, 0..23
  Role role;
  // Guide tones (3rd or sus tone, 7th or 6th, the altered 5th of dim/aug) are required in every
  // voicing. Extensions are "wanted": a voicing must hold as many as its voice count allows,
  // picked by priority (a 7alt in four voices is 3, b7 and two of b9 #9 b13).
  bool required;
};

struct ToneSet {
  std::array<Tone, 8> tones{};
  int count = 0;

  void add(int interval, Role role, bool required) {
    for (int i = 0; i < count; ++i)
      if ((tones[static_cast<std::size_t>(i)].interval - interval) % 12 == 0) return;
    if (count < static_cast<int>(tones.size()))
      tones[static_cast<std::size_t>(count++)] =
          Tone{static_cast<std::int8_t>(interval), role, required};
  }
  bool has_pc(int interval) const {
    for (int i = 0; i < count; ++i)
      if (((tones[static_cast<std::size_t>(i)].interval - interval) % 12 + 12) % 12 == 0)
        return true;
    return false;
  }
};

// All tones a chord can use, with roles. Applies the spec's rules: avoid a natural 11 against
// a major 3rd (on dominants the 3rd yields to the 11, giving the usual 11 = 9sus sound; on
// other major-third chords the 11 is dropped); a 6 on a dominant is written as a 13 already.
ToneSet chord_tones(const Chord& c);

// Tones sorted by keep-priority, highest first, at most `n` of them, always including every
// required tone (so the result can exceed `n` when a chord has more required tones).
int select_tones(const ToneSet& set, int n, std::array<Tone, 8>& out);

// Number of extension tones (Extension or Altered role, not implied) a voicing of `voices`
// notes must contain: as many as fit next to the required tones.
int wanted_extensions(const ToneSet& set, int voices);

}  // namespace chordgen::voicing
