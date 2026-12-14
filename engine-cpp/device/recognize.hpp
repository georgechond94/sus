// Chord recognition for follow mode (ADR 0024): the chord a set of held notes spells.
#pragma once

#include <optional>
#include <span>

#include "core/chord.hpp"

namespace chordgen::device {

// The chord the notes (MIDI pitches, any order) spell, with its root and bass as degrees above
// `tonic`; nullopt under three pitch classes. Every root and quality is tried; the notes beyond
// a quality's own tones become extensions where the quality takes them. The simplest reading
// wins: missing guide tones cost most, then notes left unexplained, a bass that is not the
// root, extensions and a missing root or fifth.
std::optional<Chord> recognize(std::span<const int> notes, int tonic);

}  // namespace chordgen::device
