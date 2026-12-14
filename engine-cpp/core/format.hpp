// Display formatting: chord symbols and Roman numerals (UTF-8). Twin of ml/core/format.py.
// Display only; allocates, so never call it on the audio thread.
#pragma once

#include <string>

#include "core/chord.hpp"

namespace chordgen {

// Quality + extensions as text, e.g. "maj9(♯11)"; `roman` selects the numeral style.
std::string chord_suffix(Quality q, ExtensionSet exts, bool roman);

// Absolute chord symbol spelled for the key, e.g. "D7/F♯" for (2, dom7, bass 6) in C major.
std::string chord_symbol(const Chord& chord, const Key& key);

// Roman numeral relative to the tonic's major scale, e.g. "V7/V", "♭VImaj7", "iiø7".
std::string roman_numeral(const Chord& chord, const Key& key);

}  // namespace chordgen
