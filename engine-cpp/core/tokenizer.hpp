// Chord tokenizer. Twin of ml/model/tokenizer.py; pinned by tests/golden/tokens.json and
// tests/golden/random.json. Token layout: docs/decisions/0002-canonical-chord.md.
#pragma once

#include <filesystem>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/chord.hpp"

namespace chordgen {

class TokenizeError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// Declaration order is the STYLE_* token order; never reorder.
enum class Style : std::uint8_t {
  Pop,
  Rock,
  Folk,
  Jazz,
  Blues,
  SoulRnb,
  Gospel,
  Latin,
  Electronic,
  Cinematic,
  Other,
};
inline constexpr int kNumStyles = 11;
// Declaration order is the HRHY_* token order; never reorder.
enum class HarmonicRhythm : std::uint8_t { Fast, Medium, Slow, Unknown };
inline constexpr int kNumHarmonicRhythms = 4;

std::string_view to_string(Style s) noexcept;
std::string_view to_string(HarmonicRhythm h) noexcept;
std::optional<Style> style_from_string(std::string_view s) noexcept;
std::optional<HarmonicRhythm> harmonic_rhythm_from_string(std::string_view s) noexcept;

inline constexpr int kMaxChords = 16;
inline constexpr int kMaxComplexity = 5;
inline constexpr int kNumMasks = 16;
inline constexpr std::array<int, 10> kDurations = {1, 2, 3, 4, 6, 8, 12, 16, 24, 32};

// Control prefix values; nullopt means "any".
struct Controls {
  std::optional<Style> style;
  std::optional<int> complexity;  // 1..5
  std::optional<Mode> mode;
  std::optional<int> length;  // 1..16
  std::optional<HarmonicRhythm> harmonic_rhythm;
  std::optional<bool> loop;
  friend bool operator==(const Controls&, const Controls&) = default;
};

// Fixed token ids. Data-dependent EXT_<combo> tokens start at kNumFixedTokens.
namespace tok {
inline constexpr int kPad = 0, kBos = 1, kEos = 2, kSep = 3, kBar = 4, kNc = 5;
inline constexpr int kMask0 = 6;
inline constexpr int kDeg0 = kMask0 + kNumMasks;
inline constexpr int kQual0 = kDeg0 + 12;
inline constexpr int kExtNone = kQual0 + kNumQualities;
inline constexpr int kExtRare = kExtNone + 1;
inline constexpr int kBassRoot = kExtRare + 1;
inline constexpr int kBass0 = kBassRoot + 1;
inline constexpr int kDur0 = kBass0 + 12;
inline constexpr int kStyleAny = kDur0 + static_cast<int>(kDurations.size());
inline constexpr int kStyle0 = kStyleAny + 1;
inline constexpr int kCplxAny = kStyle0 + kNumStyles;
inline constexpr int kCplx1 = kCplxAny + 1;
inline constexpr int kModeAny = kCplx1 + kMaxComplexity;
inline constexpr int kMode0 = kModeAny + 1;
inline constexpr int kLenAny = kMode0 + kNumModes;
inline constexpr int kLen1 = kLenAny + 1;
inline constexpr int kHrhyAny = kLen1 + kMaxChords;
inline constexpr int kHrhy0 = kHrhyAny + 1;
inline constexpr int kLoopAny = kHrhy0 + kNumHarmonicRhythms;
inline constexpr int kLoopNo = kLoopAny + 1;
inline constexpr int kLoopYes = kLoopAny + 2;
inline constexpr int kNumFixedTokens = kLoopYes + 1;
static_assert(kNumFixedTokens == 124,
              "fixed token layout changed: update tests/golden/tokens.json");
}  // namespace tok

// Every fixed token string, in id order.
std::vector<std::string> fixed_tokens();

// "b9+#9+b13"; "none" when empty.
std::string ext_combo_name(ExtensionSet exts);
// Inverse of ext_combo_name; throws TokenizeError on a malformed or non-canonical name.
ExtensionSet parse_ext_combo(std::string_view name);

// Nearest DUR bucket in log space (exact integer midpoint test); >= 32 clamps to 32.
int quantize_duration(int sixteenths);

class Vocab {
 public:
  explicit Vocab(const std::vector<ExtensionSet>& extension_combos = {});

  // Loads a vocab file and refuses it unless it matches this tokenizer exactly (hash check).
  static Vocab from_json(const nlohmann::json& j);
  static Vocab load(const std::filesystem::path& path);
  nlohmann::json to_json() const;

  int size() const noexcept { return static_cast<int>(tokens_.size()); }
  const std::string& token(int id) const;
  int id(std::string_view token) const;  // throws TokenizeError
  std::optional<int> find(std::string_view token) const;
  const std::vector<std::string>& tokens() const noexcept { return tokens_; }
  const std::vector<ExtensionSet>& extension_combos() const noexcept { return combos_; }
  const std::string& hash() const noexcept { return hash_; }

  std::optional<int> ext_combo_id(ExtensionSet exts) const;  // EXT_<combo> id, if in vocab

 private:
  std::vector<ExtensionSet> combos_;
  std::vector<std::string> tokens_;
  std::unordered_map<std::string, int> ids_;
  std::string hash_;
};

struct Decoded {
  Controls controls;
  std::vector<Chord> chords;
};

std::vector<int> chord_ids(const Vocab& v, const Chord& c, bool with_duration);
std::vector<int> control_ids(const Controls& c);
std::vector<int> encode(const Vocab& v, const Controls& c, std::span<const Chord> chords,
                        bool with_durations);

// DEG QUAL EXT BASS [DUR]. EXT_rare decodes to no extensions.
Chord decode_chord(const Vocab& v, std::span<const int> ids);
// Strict: throws TokenizeError on any grammar violation.
Decoded decode(const Vocab& v, std::span<const int> ids);

std::vector<std::string> to_strings(const Vocab& v, std::span<const int> ids);
std::vector<int> to_ids(const Vocab& v, std::span<const std::string> tokens);

}  // namespace chordgen
