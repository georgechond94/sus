#include "core/chord.hpp"

#include <string>

namespace chordgen {
namespace {

constexpr std::array<std::string_view, kNumQualities> kQualityNames = {
    "maj",  "min",  "dim",  "aug",     "sus2", "sus4", "dom7",  "maj7",
    "min7", "m7b5", "dim7", "minmaj7", "maj6", "min6", "power", "dom7sus4"};

constexpr std::array<std::string_view, kNumExtensions> kExtensionNames = {
    "b9", "9", "#9", "11", "#11", "b13", "13", "add9", "add11"};

constexpr std::array<std::string_view, kNumModes> kModeNames = {"major", "minor", "dorian",
                                                                "mixolydian", "other"};

constexpr std::array<std::array<int, 7>, kNumModes> kScales = {{
    {0, 2, 4, 5, 7, 9, 11},  // major
    {0, 2, 3, 5, 7, 8, 10},  // minor
    {0, 2, 3, 5, 7, 9, 10},  // dorian
    {0, 2, 4, 5, 7, 9, 10},  // mixolydian
    {0, 2, 4, 5, 7, 9, 11},  // other (as major)
}};

template <typename E, std::size_t N>
std::optional<E> lookup(const std::array<std::string_view, N>& names, std::string_view s) {
  for (std::size_t i = 0; i < N; ++i)
    if (names[i] == s) return static_cast<E>(i);
  return std::nullopt;
}

void check_pc(int v, const char* what) {
  if (v < 0 || v > 11)
    throw ChordError(std::string(what) + " must be in 0..11, got " + std::to_string(v));
}

}  // namespace

std::string_view to_string(Quality q) noexcept {
  return kQualityNames[static_cast<std::size_t>(q)];
}
std::string_view to_string(Extension e) noexcept {
  return kExtensionNames[static_cast<std::size_t>(e)];
}
std::string_view to_string(Mode m) noexcept {
  return kModeNames[static_cast<std::size_t>(m)];
}

std::optional<Quality> quality_from_string(std::string_view s) noexcept {
  return lookup<Quality>(kQualityNames, s);
}
std::optional<Extension> extension_from_string(std::string_view s) noexcept {
  return lookup<Extension>(kExtensionNames, s);
}
std::optional<Mode> mode_from_string(std::string_view s) noexcept {
  return lookup<Mode>(kModeNames, s);
}

bool is_seventh(Quality q) noexcept {
  switch (q) {
    case Quality::Dom7:
    case Quality::Maj7:
    case Quality::Min7:
    case Quality::M7b5:
    case Quality::Dim7:
    case Quality::MinMaj7:
    case Quality::Dom7Sus4: return true;
    default: return false;
  }
}

ExtensionSet canonical_extensions(Quality q, ExtensionSet s) noexcept {
  if (q == Quality::Power) return {};
  if (is_seventh(q)) {
    if (s.contains(Extension::Add9)) {
      s.erase(Extension::Add9);
      s.insert(Extension::N9);
    }
    if (s.contains(Extension::Add11)) {
      s.erase(Extension::Add11);
      s.insert(Extension::N11);
    }
    if (s.contains(Extension::N9) && (s.contains(Extension::N11) || s.contains(Extension::N13)))
      s.erase(Extension::N9);
  } else {
    if (s.contains(Extension::N9)) {
      s.erase(Extension::N9);
      s.insert(Extension::Add9);
    }
    if (s.contains(Extension::N11)) {
      s.erase(Extension::N11);
      s.insert(Extension::Add11);
    }
  }
  return s;
}

Chord Chord::make(int degree, Quality quality, ExtensionSet extensions, std::optional<int> bass,
                  std::optional<int> duration) {
  check_pc(degree, "degree");
  if (static_cast<int>(quality) >= kNumQualities) throw ChordError("unknown quality");
  if (bass) check_pc(*bass, "bass");
  if (duration && *duration < 1)
    throw ChordError("duration must be a positive number of 16ths, got " +
                     std::to_string(*duration));
  Chord c;
  c.degree_ = static_cast<std::int8_t>(degree);
  c.quality_ = quality;
  c.extensions_ = canonical_extensions(quality, extensions);
  c.bass_ = static_cast<std::int8_t>(bass && *bass != degree ? *bass : -1);
  c.duration_ = duration ? *duration : 0;
  return c;
}

Chord Chord::with_duration(std::optional<int> duration) const {
  return make(degree_, quality_, extensions_, bass(), duration);
}

const std::array<int, 7>& mode_scale(Mode m) noexcept {
  return kScales[static_cast<std::size_t>(m)];
}

bool in_scale(Mode m, int degree) noexcept {
  for (int s : mode_scale(m))
    if (s == ((degree % 12) + 12) % 12) return true;
  return false;
}

}  // namespace chordgen
