#include "voicing/tones.hpp"

#include <algorithm>

namespace chordgen::voicing {

ToneSet chord_tones(const Chord& c) {
  ToneSet s;
  const ExtensionSet ext = c.extensions();
  const Quality q = c.quality();
  const bool major_third = q == Quality::Maj || q == Quality::Dom7 || q == Quality::Maj7 ||
                           q == Quality::Maj6 || q == Quality::Aug;
  const bool dominant = q == Quality::Dom7 || q == Quality::Dom7Sus4;
  bool drop_third = false;
  bool drop_eleven = false;
  if (major_third && (ext.contains(Extension::N11) || ext.contains(Extension::Add11))) {
    if (q == Quality::Dom7)
      drop_third = true;  // C11: voiced as a 9sus4-type sound
    else
      drop_eleven = true;  // avoid note against the major 3rd
  }

  s.add(0, Role::Root, false);
  switch (q) {
    case Quality::Maj:
      s.add(4, Role::Third, true);
      s.add(7, Role::Fifth, false);
      break;
    case Quality::Min:
      s.add(3, Role::Third, true);
      s.add(7, Role::Fifth, false);
      break;
    case Quality::Dim:
      s.add(3, Role::Third, true);
      s.add(6, Role::Altered, true);
      break;
    case Quality::Aug:
      s.add(4, Role::Third, true);
      s.add(8, Role::Altered, true);
      break;
    case Quality::Sus2:
      s.add(2, Role::Third, true);
      s.add(7, Role::Fifth, false);
      break;
    case Quality::Sus4:
      s.add(5, Role::Third, true);
      s.add(7, Role::Fifth, false);
      break;
    case Quality::Dom7:
      if (!drop_third) s.add(4, Role::Third, true);
      s.add(10, Role::Seventh, true);
      s.add(7, Role::Fifth, false);
      break;
    case Quality::Dom7Sus4:
      s.add(5, Role::Third, true);
      s.add(10, Role::Seventh, true);
      s.add(7, Role::Fifth, false);
      break;
    case Quality::Maj7:
      s.add(4, Role::Third, true);
      s.add(11, Role::Seventh, true);
      s.add(7, Role::Fifth, false);
      break;
    case Quality::Min7:
      s.add(3, Role::Third, true);
      s.add(10, Role::Seventh, true);
      s.add(7, Role::Fifth, false);
      break;
    case Quality::M7b5:
      s.add(3, Role::Third, true);
      s.add(10, Role::Seventh, true);
      s.add(6, Role::Altered, true);
      break;
    case Quality::Dim7:
      s.add(3, Role::Third, true);
      s.add(9, Role::Seventh, true);
      s.add(6, Role::Altered, true);
      break;
    case Quality::MinMaj7:
      s.add(3, Role::Third, true);
      s.add(11, Role::Seventh, true);
      s.add(7, Role::Fifth, false);
      break;
    case Quality::Maj6:
      s.add(4, Role::Third, true);
      s.add(9, Role::Seventh, true);
      s.add(7, Role::Fifth, false);
      break;
    case Quality::Min6:
      s.add(3, Role::Third, true);
      s.add(9, Role::Seventh, true);
      s.add(7, Role::Fifth, false);
      break;
    case Quality::Power: s.add(7, Role::Third, true); break;  // the 5th is the defining tone
  }
  // An altered 5th (b13 / #11 written as tensions) replaces the natural 5th.
  if (ext.contains(Extension::B13) || (dominant && ext.contains(Extension::S11))) {
    for (int i = 0; i < s.count; ++i)
      if (s.tones[static_cast<std::size_t>(i)].role == Role::Fifth)
        s.tones[static_cast<std::size_t>(i)] = s.tones[static_cast<std::size_t>(--s.count)];
  }
  ext.for_each([&](Extension e) {
    switch (e) {
      case Extension::B9: s.add(13, Role::Altered, false); break;
      case Extension::S9: s.add(15, Role::Altered, false); break;
      case Extension::S11: s.add(18, Role::Altered, false); break;
      case Extension::B13: s.add(20, Role::Altered, false); break;
      case Extension::N9:
      case Extension::Add9: s.add(14, Role::Extension, false); break;
      case Extension::N11:
      case Extension::Add11:
        if (!drop_eleven) s.add(17, Role::Extension, false);
        break;
      case Extension::N13: s.add(21, Role::Extension, false); break;
    }
  });
  // Natural 9 implied by 11 or 13 on seventh chords, unless an altered 9 is present.
  const bool has_nine =
      ext.contains(Extension::N9) || ext.contains(Extension::B9) || ext.contains(Extension::S9);
  if (is_seventh(q) && !has_nine && (ext.contains(Extension::N11) || ext.contains(Extension::N13)))
    s.add(14, Role::ImpliedNine, false);
  return s;
}

int select_tones(const ToneSet& set, int n, std::array<Tone, 8>& out) {
  std::array<Tone, 8> sorted = set.tones;
  const auto first = sorted.begin();
  const auto last = first + set.count;
  std::stable_sort(first, last, [](const Tone& a, const Tone& b) {
    if (a.required != b.required) return a.required;
    return static_cast<int>(a.role) > static_cast<int>(b.role);
  });
  int required = 0;
  for (int i = 0; i < set.count; ++i)
    required += set.tones[static_cast<std::size_t>(i)].required ? 1 : 0;
  const int take = std::min(set.count, std::max(n, required));
  for (int i = 0; i < take; ++i)
    out[static_cast<std::size_t>(i)] = sorted[static_cast<std::size_t>(i)];
  return take;
}

int wanted_extensions(const ToneSet& set, int voices) {
  int required = 0, ext = 0;
  for (int i = 0; i < set.count; ++i) {
    const Tone& t = set.tones[static_cast<std::size_t>(i)];
    required += t.required ? 1 : 0;
    ext += (!t.required && (t.role == Role::Extension || t.role == Role::Altered)) ? 1 : 0;
  }
  return std::max(0, std::min(ext, voices - required));
}

}  // namespace chordgen::voicing
