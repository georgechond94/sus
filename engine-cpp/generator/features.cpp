#include "generator/features.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>
#include <numeric>
#include <set>
#include <stdexcept>
#include <tuple>

#include <nlohmann/json.hpp>

namespace chordgen::gen {
namespace {

bool altered(Extension e) {
  return e == Extension::B9 || e == Extension::S9 || e == Extension::S11 || e == Extension::B13;
}

using Key = std::tuple<int, int, std::uint16_t, int>;
Key key_of(const Chord& c) {
  return {c.degree(), static_cast<int>(c.quality()), c.extensions().bits(), c.bass().value_or(-1)};
}

}  // namespace

double chord_complexity(const Chord& c, Mode mode) {
  double s = 0.0;
  const Quality q = c.quality();
  if (is_seventh(q) || q == Quality::Maj6 || q == Quality::Min6) s += 1.0;
  c.extensions().for_each([&](Extension e) { s += altered(e) ? 1.5 : 1.0; });
  if (!in_scale(mode, c.degree())) s += 1.5;
  if (c.bass()) s += 0.5;
  if (q == Quality::Dim || q == Quality::Dim7 || q == Quality::M7b5 || q == Quality::Aug) s += 1.0;
  return s;
}

double window_complexity(std::span<const Chord> chords, Mode mode) {
  if (chords.empty()) return 0.0;
  double s = 0.0;
  for (const auto& c : chords) s += chord_complexity(c, mode);
  return s / static_cast<double>(chords.size());
}

bool loops(std::span<const Chord> chords) {
  if (chords.size() < 2) return false;
  const Chord& first = chords.front();
  const Chord& last = chords.back();
  if (last.harmony_equals(first)) return true;
  const int d = ((first.degree() - last.degree()) % 12 + 12) % 12;
  return d == 5 || d == 7 || d == 2;
}

int cycle_period(std::span<const Chord> chords) {
  const std::size_t n = chords.size();
  for (std::size_t p = 1; p <= n / 2; ++p) {
    bool repeats = true;
    for (std::size_t i = p; i < n && repeats; ++i)
      repeats = chords[i].harmony_equals(chords[i - p]);
    if (repeats) return static_cast<int>(p);
  }
  return static_cast<int>(n);
}

double tension(const Chord& c, Mode mode) {
  static const std::map<int, double> kBase = {{0, 0.0}, {5, 1.0}, {9, 0.8}, {4, 0.9},
                                              {2, 1.2}, {7, 2.0}, {11, 2.2}};
  const auto it = kBase.find(c.degree());
  double t = it != kBase.end() ? it->second : 1.6;
  if (!in_scale(mode, c.degree())) t += 1.0;
  const Quality q = c.quality();
  if (q == Quality::Dom7 || q == Quality::Dim7 || q == Quality::M7b5 || q == Quality::Aug ||
      q == Quality::Dim)
    t += 0.8;
  t += 0.3 * c.extensions().size();
  if (c.bass()) t += 0.3;
  return t;
}

double tension_arc(std::span<const Chord> chords, Mode mode) {
  const auto n = chords.size();
  if (n < 3) return 0.5;
  std::vector<double> ts(n), target(n);
  for (std::size_t i = 0; i < n; ++i) {
    ts[i] = tension(chords[i], mode);
    const double x = static_cast<double>(i) / static_cast<double>(n - 1);
    target[i] = x <= 2.0 / 3.0 ? x / (2.0 / 3.0) : (1.0 - x) / (1.0 / 3.0);
  }
  auto mean = [](const std::vector<double>& v) {
    return std::accumulate(v.begin(), v.end(), 0.0) / static_cast<double>(v.size());
  };
  const double mt = mean(ts), mg = mean(target);
  double cov = 0, vt = 0, vg = 0;
  for (std::size_t i = 0; i < n; ++i) {
    cov += (ts[i] - mt) * (target[i] - mg);
    vt += (ts[i] - mt) * (ts[i] - mt);
    vg += (target[i] - mg) * (target[i] - mg);
  }
  if (std::sqrt(vt / static_cast<double>(n)) < 1e-9) return 0.3;
  return (cov / std::sqrt(vt * vg) + 1.0) / 2.0;
}

double variety(std::span<const Chord> chords) {
  if (chords.empty()) return 0.0;
  std::set<Key> keys;
  std::set<std::pair<Key, Key>> bigrams;
  bool repeated = false;
  int immediate = 0;
  for (std::size_t i = 0; i < chords.size(); ++i) {
    keys.insert(key_of(chords[i]));
    if (i > 0) {
      auto bg = std::make_pair(key_of(chords[i - 1]), key_of(chords[i]));
      if (!bigrams.insert(bg).second) repeated = true;
      if (bg.first == bg.second) ++immediate;
    }
  }
  const double distinct = static_cast<double>(keys.size()) / static_cast<double>(chords.size());
  return std::max(0.0, distinct - (repeated ? 0.5 : 0.0) - 0.3 * immediate);
}

double bigram_similarity(std::span<const Chord> a, std::span<const Chord> b) {
  auto bigrams = [](std::span<const Chord> c) {
    std::set<std::pair<Key, Key>> s;
    for (std::size_t i = 1; i < c.size(); ++i) s.insert({key_of(c[i - 1]), key_of(c[i])});
    return s;
  };
  const auto sa = bigrams(a), sb = bigrams(b);
  std::size_t inter = 0;
  for (const auto& x : sa) inter += sb.count(x);
  const std::size_t uni = sa.size() + sb.size() - inter;
  return uni ? static_cast<double>(inter) / static_cast<double>(uni) : 0.0;
}

std::string harmony_key(std::span<const Chord> chords) {
  std::string out;
  for (std::size_t i = 0; i < chords.size(); ++i) {
    if (i) out += ';';
    const Chord& c = chords[i];
    out += std::to_string(c.degree()) + "," + std::string(to_string(c.quality())) + ",";
    bool first = true;
    c.extensions().for_each([&](Extension e) {
      if (!first) out += '+';
      out += to_string(e);
      first = false;
    });
    out += ",";
    if (c.bass()) out += std::to_string(*c.bass());
    out += ",";
  }
  return out;
}

std::uint64_t fnv1a64(std::string_view data) {
  std::uint64_t h = 0xCBF29CE484222325ull;
  for (char ch : data) {
    h ^= static_cast<std::uint8_t>(ch);
    h *= 0x100000001B3ull;
  }
  return h;
}

std::vector<std::uint64_t> run_hashes(std::span<const Chord> chords, int n) {
  std::vector<std::uint64_t> out;
  if (static_cast<int>(chords.size()) < n) return out;
  for (std::size_t i = 0; i + static_cast<std::size_t>(n) <= chords.size(); ++i) {
    std::string joined;
    for (int k = 0; k < n; ++k) {
      if (k) joined += '|';
      joined += harmony_key(chords.subspan(i + static_cast<std::size_t>(k), 1));
    }
    out.push_back(fnv1a64(joined));
  }
  return out;
}

BloomFilter BloomFilter::load(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) throw std::runtime_error("cannot open " + path.string());
  BloomFilter b;
  in.read(reinterpret_cast<char*>(&b.m_), sizeof b.m_);
  in.read(reinterpret_cast<char*>(&b.k_), sizeof b.k_);
  if (!in || b.m_ == 0 || b.m_ % 8) throw std::runtime_error("bad bloom header");
  b.bits_.resize(static_cast<std::size_t>(b.m_ / 8));
  in.read(reinterpret_cast<char*>(b.bits_.data()), static_cast<std::streamsize>(b.bits_.size()));
  if (!in) throw std::runtime_error("truncated bloom filter");
  return b;
}

bool BloomFilter::contains(std::uint64_t h) const {
  if (bits_.empty()) return false;
  const std::uint64_t h1 = h & 0xFFFFFFFFull;
  const std::uint64_t h2 = (h >> 32) | 1ull;
  for (std::uint32_t i = 0; i < k_; ++i) {
    const std::uint64_t idx = (h1 + i * h2) % m_;
    if (!(bits_[static_cast<std::size_t>(idx >> 3)] & (1u << (idx & 7)))) return false;
  }
  return true;
}

CorpusIndex CorpusIndex::load(const std::filesystem::path& bloom,
                              const std::filesystem::path& cliches) {
  CorpusIndex idx;
  idx.bloom_ = BloomFilter::load(bloom);
  std::ifstream in(cliches);
  if (!in) throw std::runtime_error("cannot open " + cliches.string());
  const auto j = nlohmann::json::parse(in);
  for (const auto& [len, list] : j.items())
    for (const auto& s : list) idx.cliches_.insert(s.get<std::string>());
  return idx;
}

bool CorpusIndex::memorised(std::span<const Chord> chords) const {
  for (auto h : run_hashes(chords)) {
    if (bloom_.contains(h)) return true;
  }
  return false;
}

bool CorpusIndex::cliche(std::span<const Chord> chords) const {
  return cliches_.count(harmony_key(chords)) > 0;
}

}  // namespace chordgen::gen
