#include "core/format.hpp"

#include <array>
#include <cstdlib>
#include <string_view>
#include <utility>
#include <vector>

namespace chordgen {
namespace {

// UTF-8 as escapes so no compiler can misread the source encoding.
constexpr std::string_view kFlat = "\xE2\x99\xAD";   // U+266D ♭
constexpr std::string_view kSharp = "\xE2\x99\xAF";  // U+266F ♯
constexpr std::string_view kDegree = "\xC2\xB0";     // U+00B0 °
constexpr std::string_view kHalfDim = "\xC3\xB8";    // U+00F8 ø

constexpr std::string_view kLetters = "CDEFGAB";
constexpr std::array<int, 7> kLetterPc = {0, 2, 4, 5, 7, 9, 11};
constexpr std::array<int, 7> kMajorScale = {0, 2, 4, 5, 7, 9, 11};
constexpr std::array<std::string_view, 7> kNumerals = {"I", "II", "III", "IV", "V", "VI", "VII"};
constexpr std::array<std::string_view, 7> kNumeralsLower = {"i", "ii", "iii", "iv",
                                                            "v", "vi", "vii"};

// Parent-major tonic letter index, by pitch class.
constexpr std::array<int, 12> kParentLetter = {0, 1, 1, 2, 2, 3, 4, 4, 5, 5, 6, 6};
constexpr std::array<bool, 12> kFlatKey = {false, true,  false, true,  false, true,
                                           true,  false, true,  false, true,  false};
// Fallback spellings as (letter, accidental).
constexpr std::array<std::pair<int, int>, 12> kFlatNames = {{{0, 0},
                                                             {1, -1},
                                                             {1, 0},
                                                             {2, -1},
                                                             {2, 0},
                                                             {3, 0},
                                                             {4, -1},
                                                             {4, 0},
                                                             {5, -1},
                                                             {5, 0},
                                                             {6, -1},
                                                             {6, 0}}};
constexpr std::array<std::pair<int, int>, 12> kSharpNames = {{{0, 0},
                                                              {0, 1},
                                                              {1, 0},
                                                              {1, 1},
                                                              {2, 0},
                                                              {3, 0},
                                                              {3, 1},
                                                              {4, 0},
                                                              {4, 1},
                                                              {5, 0},
                                                              {5, 1},
                                                              {6, 0}}};

// Degree -> (step above the tonic, alteration), relative to the tonic's major scale.
constexpr std::array<std::pair<int, int>, 12> kRomanFlat = {{{0, 0},
                                                             {1, -1},
                                                             {1, 0},
                                                             {2, -1},
                                                             {2, 0},
                                                             {3, 0},
                                                             {4, -1},
                                                             {4, 0},
                                                             {5, -1},
                                                             {5, 0},
                                                             {6, -1},
                                                             {6, 0}}};
constexpr std::array<std::pair<int, int>, 12> kRomanSharp = {{{0, 0},
                                                              {0, 1},
                                                              {1, 0},
                                                              {1, 1},
                                                              {2, 0},
                                                              {3, 0},
                                                              {3, 1},
                                                              {4, 0},
                                                              {4, 1},
                                                              {5, 0},
                                                              {5, 1},
                                                              {6, 0}}};

constexpr int mode_parent_step(Mode m) {
  switch (m) {
    case Mode::Minor: return 5;
    case Mode::Dorian: return 1;
    case Mode::Mixolydian: return 4;
    case Mode::Major:
    case Mode::Other: return 0;
  }
  return 0;
}

int mod12(int x) {
  return ((x % 12) + 12) % 12;
}

bool dim_family(Quality q) {
  return q == Quality::Dim || q == Quality::Dim7 || q == Quality::M7b5;
}

bool minor_case(Quality q) {
  switch (q) {
    case Quality::Min:
    case Quality::Dim:
    case Quality::Min7:
    case Quality::M7b5:
    case Quality::Dim7:
    case Quality::MinMaj7:
    case Quality::Min6: return true;
    default: return false;
  }
}

bool replaces_seven(Quality q) {
  switch (q) {
    case Quality::Dom7:
    case Quality::Maj7:
    case Quality::Min7:
    case Quality::MinMaj7:
    case Quality::M7b5:
    case Quality::Dom7Sus4: return true;
    default: return false;
  }
}

std::string symbol_base(Quality q) {
  switch (q) {
    case Quality::Maj: return "";
    case Quality::Min: return "m";
    case Quality::Dim: return "dim";
    case Quality::Aug: return "aug";
    case Quality::Sus2: return "sus2";
    case Quality::Sus4: return "sus4";
    case Quality::Dom7: return "7";
    case Quality::Dom7Sus4: return "7sus4";
    case Quality::Maj7: return "maj7";
    case Quality::Min7: return "m7";
    case Quality::M7b5: return "m7" + std::string(kFlat) + "5";
    case Quality::Dim7: return "dim7";
    case Quality::MinMaj7: return "m(maj7)";
    case Quality::Maj6: return "6";
    case Quality::Min6: return "m6";
    case Quality::Power: return "5";
  }
  return "";
}

std::string roman_base(Quality q) {
  switch (q) {
    case Quality::Maj: return "";
    case Quality::Min: return "";
    case Quality::Dim: return std::string(kDegree);
    case Quality::Aug: return "+";
    case Quality::Sus2: return "sus2";
    case Quality::Sus4: return "sus4";
    case Quality::Dom7: return "7";
    case Quality::Dom7Sus4: return "7sus4";
    case Quality::Maj7: return "maj7";
    case Quality::Min7: return "7";
    case Quality::M7b5: return std::string(kHalfDim) + "7";
    case Quality::Dim7: return std::string(kDegree) + "7";
    case Quality::MinMaj7: return "(maj7)";
    case Quality::Maj6: return "6";
    case Quality::Min6: return "6";
    case Quality::Power: return "5";
  }
  return "";
}

std::string accidental(int n) {
  std::string out;
  for (int i = 0; i < std::abs(n); ++i) out += n < 0 ? kFlat : kSharp;
  return out;
}

std::string ext_text(Extension e) {
  std::string_view v = to_string(e);
  if (v[0] == 'b') return std::string(kFlat) + std::string(v.substr(1));
  if (v[0] == '#') return std::string(kSharp) + std::string(v.substr(1));
  return std::string(v);
}

// (letter, accidental in -6..5) needed for `letter` to sound as `pc`.
std::pair<int, int> spell(int letter, int pc) {
  return {letter, mod12(pc - kLetterPc[static_cast<std::size_t>(letter)] + 6) - 6};
}

struct KeySpelling {
  explicit KeySpelling(const Key& key) {
    const int step = mode_parent_step(key.mode);
    const int parent = mod12(key.tonic - kMajorScale[static_cast<std::size_t>(step)]);
    const int parent_letter = kParentLetter[static_cast<std::size_t>(parent)];
    tonic_letter = (parent_letter + step) % 7;
    for (std::size_t i = 0; i < 7; ++i)
      diatonic[i] = spell((parent_letter + static_cast<int>(i)) % 7, parent + kMajorScale[i]);
    flat = kFlatKey[static_cast<std::size_t>(parent)];
  }
  bool is_diatonic(std::pair<int, int> n) const {
    for (const auto& d : diatonic)
      if (d == n) return true;
    return false;
  }
  std::pair<int, int> respell(int pc) const {
    return (flat ? kFlatNames : kSharpNames)[static_cast<std::size_t>(pc)];
  }
  int tonic_letter = 0;
  std::array<std::pair<int, int>, 7> diatonic{};
  bool flat = false;
};

std::string name(std::pair<int, int> n) {
  return std::string(1, kLetters[static_cast<std::size_t>(n.first)]) + accidental(n.second);
}

bool rare_letter_name(std::pair<int, int> n) {  // C♭ F♭ E♯ B♯
  return n == std::pair{0, -1} || n == std::pair{3, -1} || n == std::pair{2, 1} ||
         n == std::pair{6, 1};
}

std::pair<int, int> roman_step(const Chord& c) {
  const auto& table = dim_family(c.quality()) ? kRomanSharp : kRomanFlat;
  return table[static_cast<std::size_t>(c.degree())];
}

int bass_step(const Chord& c, int interval) {
  if (interval == 6) return dim_family(c.quality()) ? 4 : 3;
  if (interval == 8) return c.quality() == Quality::Aug ? 4 : 5;
  constexpr std::array<int, 12> steps = {0, 1, 1, 2, 2, 3, 3, 4, 5, 5, 6, 6};
  return steps[static_cast<std::size_t>(interval)];
}

std::string numeral(int step, int alt, bool lower) {
  const auto i = static_cast<std::size_t>(step);
  return accidental(alt) + std::string(lower ? kNumeralsLower[i] : kNumerals[i]);
}

}  // namespace

std::string chord_suffix(Quality q, ExtensionSet exts, bool roman) {
  std::string base = roman ? roman_base(q) : symbol_base(q);
  if (q == Quality::Dom7 && exts == ExtensionSet{Extension::B9, Extension::S9, Extension::B13})
    return base + "alt";

  ExtensionSet items = exts;
  if (replaces_seven(q)) {
    for (Extension n : {Extension::N13, Extension::N11, Extension::N9}) {
      if (items.contains(n)) {
        base.replace(base.find('7'), 1, to_string(n));
        items.erase(n);
        break;
      }
    }
  }
  if ((q == Quality::Maj6 || q == Quality::Min6) && items.contains(Extension::Add9)) {
    base += "/9";
    items.erase(Extension::Add9);
  }
  if (items.empty()) return base;

  bool only_adds = true;
  items.for_each(
      [&](Extension e) { only_adds &= (e == Extension::Add9 || e == Extension::Add11); });
  if (q == Quality::Maj && only_adds) {
    items.for_each([&](Extension e) { base += to_string(e); });
    return base;
  }
  base += "(";
  bool first = true;
  items.for_each([&](Extension e) {
    if (!first) base += ",";
    base += ext_text(e);
    first = false;
  });
  return base + ")";
}

std::string chord_symbol(const Chord& chord, const Key& key) {
  const KeySpelling sp(key);
  const int pc = mod12(key.tonic + chord.degree());
  auto root = spell((sp.tonic_letter + roman_step(chord).first) % 7, pc);
  if (std::abs(root.second) >= 2 || (rare_letter_name(root) && !sp.is_diatonic(root)))
    root = sp.respell(pc);
  std::string out = name(root) + chord_suffix(chord.quality(), chord.extensions(), false);
  if (auto bass = chord.bass()) {
    const int interval = mod12(*bass - chord.degree());
    const int bass_pc = mod12(key.tonic + *bass);
    auto b = spell((root.first + bass_step(chord, interval)) % 7, bass_pc);
    if (std::abs(b.second) >= 2) b = sp.respell(bass_pc);
    out += "/" + name(b);
  }
  return out;
}

std::string roman_numeral(const Chord& chord, const Key& key) {
  const std::string suffix = chord_suffix(chord.quality(), chord.extensions(), true);
  const int d = chord.degree();
  if (chord.quality() == Quality::Dom7) {
    const bool diatonic = in_scale(key.mode, d) && in_scale(key.mode, d + 4) &&
                          in_scale(key.mode, d + 7) && in_scale(key.mode, d + 10);
    const int target = mod12(d + 5);
    if (!diatonic && target != 0 && in_scale(key.mode, target) && in_scale(key.mode, target + 7)) {
      const auto [t_step, t_alt] = kRomanFlat[static_cast<std::size_t>(target)];
      return "V" + suffix + "/" + numeral(t_step, t_alt, !in_scale(key.mode, target + 4));
    }
  }
  const auto [step, alt] = roman_step(chord);
  return numeral(step, alt, minor_case(chord.quality())) + suffix;
}

}  // namespace chordgen
