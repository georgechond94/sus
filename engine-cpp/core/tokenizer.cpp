#include "core/tokenizer.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>

#include "core/sha256.hpp"

namespace chordgen {
namespace {

constexpr std::array<std::string_view, kNumStyles> kStyleNames = {
    "pop",    "rock",  "folk",       "jazz",      "blues", "soulrnb",
    "gospel", "latin", "electronic", "cinematic", "other"};
constexpr std::array<std::string_view, kNumHarmonicRhythms> kHrhyNames = {"fast", "medium", "slow",
                                                                          "unknown"};
constexpr std::string_view kVocabFormat = "chordgen-vocab";
constexpr int kVocabVersion = 1;

bool in_range(int id, int first, int count) {
  return id >= first && id < first + count;
}

std::vector<int> combo_indices(ExtensionSet s) {
  std::vector<int> out;
  s.for_each([&](Extension e) { out.push_back(static_cast<int>(e)); });
  return out;
}

}  // namespace

std::string_view to_string(Style s) noexcept {
  return kStyleNames[static_cast<std::size_t>(s)];
}
std::string_view to_string(HarmonicRhythm h) noexcept {
  return kHrhyNames[static_cast<std::size_t>(h)];
}
std::optional<Style> style_from_string(std::string_view s) noexcept {
  for (std::size_t i = 0; i < kStyleNames.size(); ++i)
    if (kStyleNames[i] == s) return static_cast<Style>(i);
  return std::nullopt;
}
std::optional<HarmonicRhythm> harmonic_rhythm_from_string(std::string_view s) noexcept {
  for (std::size_t i = 0; i < kHrhyNames.size(); ++i)
    if (kHrhyNames[i] == s) return static_cast<HarmonicRhythm>(i);
  return std::nullopt;
}

std::vector<std::string> fixed_tokens() {
  std::vector<std::string> t = {"PAD", "BOS", "EOS", "SEP", "BAR", "NC"};
  for (int k = 0; k < kNumMasks; ++k) t.push_back("MASK_" + std::to_string(k));
  for (int d = 0; d < 12; ++d) t.push_back("DEG_" + std::to_string(d));
  for (int q = 0; q < kNumQualities; ++q)
    t.push_back("QUAL_" + std::string(to_string(static_cast<Quality>(q))));
  t.emplace_back("EXT_none");
  t.emplace_back("EXT_rare");
  t.emplace_back("BASS_root");
  for (int b = 0; b < 12; ++b) t.push_back("BASS_" + std::to_string(b));
  for (int d : kDurations) t.push_back("DUR_" + std::to_string(d));
  t.emplace_back("STYLE_any");
  for (auto s : kStyleNames) t.push_back("STYLE_" + std::string(s));
  t.emplace_back("CPLX_any");
  for (int c = 1; c <= kMaxComplexity; ++c) t.push_back("CPLX_" + std::to_string(c));
  t.emplace_back("MODE_any");
  for (int m = 0; m < kNumModes; ++m)
    t.push_back("MODE_" + std::string(to_string(static_cast<Mode>(m))));
  t.emplace_back("LEN_any");
  for (int n = 1; n <= kMaxChords; ++n) t.push_back("LEN_" + std::to_string(n));
  t.emplace_back("HRHY_any");
  for (auto h : kHrhyNames) t.push_back("HRHY_" + std::string(h));
  t.emplace_back("LOOP_any");
  t.emplace_back("LOOP_no");
  t.emplace_back("LOOP_yes");
  return t;
}

std::string ext_combo_name(ExtensionSet exts) {
  if (exts.empty()) return "none";
  std::string out;
  exts.for_each([&](Extension e) {
    if (!out.empty()) out += '+';
    out += to_string(e);
  });
  return out;
}

ExtensionSet parse_ext_combo(std::string_view name) {
  if (name == "none") return {};
  ExtensionSet s;
  int last = -1;
  std::size_t start = 0;
  while (start <= name.size()) {
    const std::size_t end = std::min(name.find('+', start), name.size());
    const auto e = extension_from_string(name.substr(start, end - start));
    if (!e || static_cast<int>(*e) <= last)
      throw TokenizeError("bad or non-canonical extension combo " + std::string(name));
    last = static_cast<int>(*e);
    s.insert(*e);
    start = end + 1;
  }
  return s;
}

int quantize_duration(int sixteenths) {
  if (sixteenths < 1) throw TokenizeError("duration must be >= 1");
  if (sixteenths >= kDurations.back()) return kDurations.back();
  for (std::size_t i = 0; i + 1 < kDurations.size(); ++i) {
    const int lo = kDurations[i], hi = kDurations[i + 1];
    if (sixteenths <= hi) return sixteenths * sixteenths < lo * hi ? lo : hi;
  }
  return kDurations.back();  // unreachable
}

Vocab::Vocab(const std::vector<ExtensionSet>& extension_combos) {
  for (ExtensionSet c : extension_combos) {
    if (c.empty()) throw TokenizeError("the empty combo is EXT_none, not a data combo");
    if (std::find(combos_.begin(), combos_.end(), c) == combos_.end()) combos_.push_back(c);
  }
  std::sort(combos_.begin(), combos_.end(), [](ExtensionSet a, ExtensionSet b) {
    if (a.size() != b.size()) return a.size() < b.size();
    return combo_indices(a) < combo_indices(b);
  });
  tokens_ = fixed_tokens();
  if (static_cast<int>(tokens_.size()) != tok::kNumFixedTokens)
    throw std::logic_error("fixed token list does not match the tok:: layout");
  for (ExtensionSet c : combos_) tokens_.push_back("EXT_" + ext_combo_name(c));
  std::string joined;
  for (std::size_t i = 0; i < tokens_.size(); ++i) {
    ids_.emplace(tokens_[i], static_cast<int>(i));
    if (i) joined += '\n';
    joined += tokens_[i];
  }
  hash_ = sha256_hex(joined);
}

Vocab Vocab::from_json(const nlohmann::json& j) {
  if (!j.is_object() || j.value("format", "") != kVocabFormat ||
      j.value("version", 0) != kVocabVersion)
    throw TokenizeError("not a chordgen vocab v1 file");
  std::vector<ExtensionSet> combos;
  for (const auto& n : j.at("extension_combos"))
    combos.push_back(parse_ext_combo(n.get<std::string>()));
  Vocab v(combos);
  if (j.at("tokens").get<std::vector<std::string>>() != v.tokens_ ||
      j.at("hash").get<std::string>() != v.hash_)
    throw TokenizeError("vocab file does not match this tokenizer (hash mismatch)");
  return v;
}

Vocab Vocab::load(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) throw TokenizeError("cannot open vocab " + path.string());
  return from_json(nlohmann::json::parse(in));
}

nlohmann::json Vocab::to_json() const {
  nlohmann::json names = nlohmann::json::array();
  for (ExtensionSet c : combos_) names.push_back(ext_combo_name(c));
  return {{"format", kVocabFormat},
          {"version", kVocabVersion},
          {"extension_combos", names},
          {"tokens", tokens_},
          {"hash", hash_}};
}

const std::string& Vocab::token(int id) const {
  if (id < 0 || id >= size())
    throw TokenizeError("token id " + std::to_string(id) + " out of range");
  return tokens_[static_cast<std::size_t>(id)];
}

std::optional<int> Vocab::find(std::string_view token) const {
  auto it = ids_.find(std::string(token));
  return it == ids_.end() ? std::nullopt : std::optional<int>(it->second);
}

int Vocab::id(std::string_view token) const {
  if (auto i = find(token)) return *i;
  throw TokenizeError("unknown token " + std::string(token));
}

std::optional<int> Vocab::ext_combo_id(ExtensionSet exts) const {
  for (std::size_t i = 0; i < combos_.size(); ++i)
    if (combos_[i] == exts) return tok::kNumFixedTokens + static_cast<int>(i);
  return std::nullopt;
}

std::vector<int> chord_ids(const Vocab& v, const Chord& c, bool with_duration) {
  int ext = tok::kExtNone;
  if (!c.extensions().empty()) ext = v.ext_combo_id(c.extensions()).value_or(tok::kExtRare);
  std::vector<int> out = {tok::kDeg0 + c.degree(), tok::kQual0 + static_cast<int>(c.quality()), ext,
                          c.bass() ? tok::kBass0 + *c.bass() : tok::kBassRoot};
  if (with_duration) {
    if (!c.duration()) throw TokenizeError("with_duration=true but the chord has no duration");
    const int q = quantize_duration(*c.duration());
    const auto it = std::find(kDurations.begin(), kDurations.end(), q);
    out.push_back(tok::kDur0 + static_cast<int>(it - kDurations.begin()));
  }
  return out;
}

std::vector<int> control_ids(const Controls& c) {
  const auto opt = [](const auto& value, int any, int first) {
    return value ? first + static_cast<int>(*value) : any;
  };
  return {tok::kBos,
          opt(c.style, tok::kStyleAny, tok::kStyle0),
          c.complexity ? tok::kCplx1 + *c.complexity - 1 : tok::kCplxAny,
          opt(c.mode, tok::kModeAny, tok::kMode0),
          c.length ? tok::kLen1 + *c.length - 1 : tok::kLenAny,
          opt(c.harmonic_rhythm, tok::kHrhyAny, tok::kHrhy0),
          c.loop ? (*c.loop ? tok::kLoopYes : tok::kLoopNo) : tok::kLoopAny,
          tok::kSep};
}

std::vector<int> encode(const Vocab& v, const Controls& c, std::span<const Chord> chords,
                        bool with_durations) {
  if (c.complexity && (*c.complexity < 1 || *c.complexity > kMaxComplexity))
    throw TokenizeError("complexity out of range");
  if (c.length && (*c.length < 1 || *c.length > kMaxChords))
    throw TokenizeError("length out of range");
  std::vector<int> out = control_ids(c);
  for (const Chord& ch : chords) {
    const auto ids = chord_ids(v, ch, with_durations);
    out.insert(out.end(), ids.begin(), ids.end());
  }
  out.push_back(tok::kEos);
  return out;
}

Chord decode_chord(const Vocab& v, std::span<const int> ids) {
  if (ids.size() != 4 && ids.size() != 5) throw TokenizeError("a chord is 4 or 5 tokens");
  const int deg = ids[0], qual = ids[1], ext = ids[2], bass = ids[3];
  if (!in_range(deg, tok::kDeg0, 12)) throw TokenizeError("expected DEG_*, got " + v.token(deg));
  if (!in_range(qual, tok::kQual0, kNumQualities))
    throw TokenizeError("expected QUAL_*, got " + v.token(qual));
  ExtensionSet exts;
  if (ext >= tok::kNumFixedTokens && ext < v.size())
    exts = v.extension_combos()[static_cast<std::size_t>(ext - tok::kNumFixedTokens)];
  else if (ext != tok::kExtNone && ext != tok::kExtRare)
    throw TokenizeError("expected EXT_*, got " + v.token(ext));
  std::optional<int> b;
  if (in_range(bass, tok::kBass0, 12))
    b = bass - tok::kBass0;
  else if (bass != tok::kBassRoot)
    throw TokenizeError("expected BASS_*, got " + v.token(bass));
  std::optional<int> dur;
  if (ids.size() == 5) {
    if (!in_range(ids[4], tok::kDur0, static_cast<int>(kDurations.size())))
      throw TokenizeError("expected DUR_*, got " + v.token(ids[4]));
    dur = kDurations[static_cast<std::size_t>(ids[4] - tok::kDur0)];
  }
  return Chord::make(deg - tok::kDeg0, static_cast<Quality>(qual - tok::kQual0), exts, b, dur);
}

Decoded decode(const Vocab& v, std::span<const int> ids) {
  for (int id : ids) v.token(id);  // every id must exist
  if (ids.size() < 9 || ids[0] != tok::kBos || ids[7] != tok::kSep)
    throw TokenizeError("sequence must start with BOS, six controls and SEP");
  const auto control = [&](std::size_t pos, int any, int first, int count) -> std::optional<int> {
    const int id = ids[pos];
    if (id == any) return std::nullopt;
    if (!in_range(id, first, count)) throw TokenizeError("control out of order: " + v.token(id));
    return id - first;
  };
  Decoded out;
  if (auto s = control(1, tok::kStyleAny, tok::kStyle0, kNumStyles))
    out.controls.style = static_cast<Style>(*s);
  if (auto c = control(2, tok::kCplxAny, tok::kCplx1, kMaxComplexity))
    out.controls.complexity = *c + 1;
  if (auto m = control(3, tok::kModeAny, tok::kMode0, kNumModes))
    out.controls.mode = static_cast<Mode>(*m);
  if (auto n = control(4, tok::kLenAny, tok::kLen1, kMaxChords)) out.controls.length = *n + 1;
  if (auto h = control(5, tok::kHrhyAny, tok::kHrhy0, kNumHarmonicRhythms))
    out.controls.harmonic_rhythm = static_cast<HarmonicRhythm>(*h);
  if (auto l = control(6, tok::kLoopAny, tok::kLoopNo, 2)) out.controls.loop = *l == 1;

  std::size_t i = 8;
  while (true) {
    if (i >= ids.size()) throw TokenizeError("missing EOS");
    if (ids[i] == tok::kEos) break;
    if (ids[i] == tok::kBar) {
      ++i;
      continue;
    }
    const bool has_dur =
        i + 4 < ids.size() && in_range(ids[i + 4], tok::kDur0, static_cast<int>(kDurations.size()));
    const std::size_t n = has_dur ? 5 : 4;
    out.chords.push_back(decode_chord(v, ids.subspan(i, std::min(n, ids.size() - i))));
    i += n;
  }
  for (std::size_t k = i + 1; k < ids.size(); ++k)
    if (ids[k] != tok::kPad) throw TokenizeError("only PAD may follow EOS");
  return out;
}

std::vector<std::string> to_strings(const Vocab& v, std::span<const int> ids) {
  std::vector<std::string> out;
  out.reserve(ids.size());
  for (int id : ids) out.push_back(v.token(id));
  return out;
}

std::vector<int> to_ids(const Vocab& v, std::span<const std::string> tokens) {
  std::vector<int> out;
  out.reserve(tokens.size());
  for (const auto& t : tokens) out.push_back(v.id(t));
  return out;
}

}  // namespace chordgen
