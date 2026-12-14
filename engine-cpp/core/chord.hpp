// Canonical key-relative chord. Twin of ml/core/chord.py; pinned by tests/golden/*.json.
// Normalisation rules: docs/decisions/0002-canonical-chord.md.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>

namespace chordgen {

class ChordError : public std::invalid_argument {
 public:
  using std::invalid_argument::invalid_argument;
};

// Declaration order is the QUAL_* token order; never reorder.
enum class Quality : std::uint8_t {
  Maj,
  Min,
  Dim,
  Aug,
  Sus2,
  Sus4,
  Dom7,
  Maj7,
  Min7,
  M7b5,
  Dim7,
  MinMaj7,
  Maj6,
  Min6,
  Power,
  Dom7Sus4,
};
inline constexpr int kNumQualities = 16;

// Declaration order is the canonical extension order; never reorder.
enum class Extension : std::uint8_t { B9, N9, S9, N11, S11, B13, N13, Add9, Add11 };
inline constexpr int kNumExtensions = 9;

std::string_view to_string(Quality q) noexcept;
std::string_view to_string(Extension e) noexcept;
std::optional<Quality> quality_from_string(std::string_view s) noexcept;
std::optional<Extension> extension_from_string(std::string_view s) noexcept;

bool is_seventh(Quality q) noexcept;

// A set of extensions; iteration is always in canonical order.
class ExtensionSet {
 public:
  constexpr ExtensionSet() noexcept = default;
  constexpr ExtensionSet(std::initializer_list<Extension> exts) noexcept {
    for (Extension e : exts) insert(e);
  }

  constexpr bool contains(Extension e) const noexcept { return (bits_ & bit(e)) != 0; }
  constexpr void insert(Extension e) noexcept {
    bits_ = static_cast<std::uint16_t>(bits_ | bit(e));
  }
  constexpr void erase(Extension e) noexcept {
    bits_ = static_cast<std::uint16_t>(bits_ & ~bit(e));
  }
  constexpr bool empty() const noexcept { return bits_ == 0; }
  constexpr int size() const noexcept {
    int n = 0;
    for (std::uint16_t b = bits_; b != 0; b = static_cast<std::uint16_t>(b & (b - 1))) ++n;
    return n;
  }
  constexpr std::uint16_t bits() const noexcept { return bits_; }
  friend constexpr bool operator==(ExtensionSet, ExtensionSet) noexcept = default;

  // Calls f(Extension) for each member in canonical order.
  template <typename F>
  constexpr void for_each(F&& f) const {
    for (int i = 0; i < kNumExtensions; ++i) {
      auto e = static_cast<Extension>(i);
      if (contains(e)) f(e);
    }
  }

 private:
  static constexpr std::uint16_t bit(Extension e) noexcept {
    return static_cast<std::uint16_t>(1u << static_cast<unsigned>(e));
  }
  std::uint16_t bits_ = 0;
};

// Apply the ADR 0002 rules (add9<->9 by family, implied 9, power has none).
ExtensionSet canonical_extensions(Quality q, ExtensionSet exts) noexcept;

// A chord relative to the key's tonic. Always canonical: only `make` can build one.
// Trivially copyable, so it can cross to the audio thread by value.
class Chord {
 public:
  // Validates and normalises. Throws ChordError on out-of-range values.
  static Chord make(int degree, Quality quality, ExtensionSet extensions = {},
                    std::optional<int> bass = std::nullopt,
                    std::optional<int> duration = std::nullopt);

  int degree() const noexcept { return degree_; }
  Quality quality() const noexcept { return quality_; }
  ExtensionSet extensions() const noexcept { return extensions_; }
  std::optional<int> bass() const noexcept {
    return bass_ < 0 ? std::nullopt : std::optional<int>(bass_);
  }
  std::optional<int> duration() const noexcept {
    return duration_ <= 0 ? std::nullopt : std::optional<int>(duration_);
  }

  Chord with_duration(std::optional<int> duration) const;
  bool harmony_equals(const Chord& o) const noexcept {
    return degree_ == o.degree_ && quality_ == o.quality_ && extensions_ == o.extensions_ &&
           bass_ == o.bass_;
  }
  friend bool operator==(const Chord&, const Chord&) noexcept = default;

 private:
  Chord() = default;
  std::int8_t degree_ = 0;
  Quality quality_ = Quality::Maj;
  ExtensionSet extensions_{};
  std::int8_t bass_ = -1;      // -1: root position
  std::int32_t duration_ = 0;  // 0: unknown; else 16th notes
};
static_assert(std::is_trivially_copyable_v<Chord>);

// Declaration order is the MODE_* token order; never reorder.
enum class Mode : std::uint8_t { Major, Minor, Dorian, Mixolydian, Other };
inline constexpr int kNumModes = 5;
std::string_view to_string(Mode m) noexcept;
std::optional<Mode> mode_from_string(std::string_view s) noexcept;

struct Key {
  int tonic = 0;  // pitch class, C = 0
  Mode mode = Mode::Major;
  friend bool operator==(const Key&, const Key&) noexcept = default;
};

// Semitones above the tonic for each mode's scale ('Other' is treated as major).
const std::array<int, 7>& mode_scale(Mode m) noexcept;
bool in_scale(Mode m, int degree) noexcept;

}  // namespace chordgen
