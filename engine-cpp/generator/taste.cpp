#include "generator/taste.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "generator/features.hpp"

namespace chordgen::gen {
namespace {

// Major-like, minor-like, dominant, diminished, augmented, suspended, power.
int family(Quality q) {
  switch (q) {
    case Quality::Maj:
    case Quality::Maj7:
    case Quality::Maj6: return 0;
    case Quality::Min:
    case Quality::Min7:
    case Quality::Min6:
    case Quality::MinMaj7: return 1;
    case Quality::Dom7:
    case Quality::Dom7Sus4: return 2;
    case Quality::Dim:
    case Quality::Dim7:
    case Quality::M7b5: return 3;
    case Quality::Aug: return 4;
    case Quality::Sus2:
    case Quality::Sus4: return 5;
    case Quality::Power: return 6;
  }
  return 0;
}

bool has_upper_extension(const Chord& c) {
  for (const Extension e : {Extension::B9, Extension::N9, Extension::S9, Extension::N11,
                            Extension::S11, Extension::B13, Extension::N13})
    if (c.extensions().contains(e)) return true;
  return false;
}

bool altered(const Chord& c) {
  for (const Extension e : {Extension::B9, Extension::S9, Extension::S11, Extension::B13})
    if (c.extensions().contains(e)) return true;
  return family(c.quality()) == 3 || family(c.quality()) == 4;
}

}  // namespace

TasteVec taste_features(std::span<const Chord> chords, Mode mode) {
  TasteVec f{};
  const auto n = chords.size();
  if (n == 0) return f;
  const double inv = 1.0 / static_cast<double>(n);
  f[0] = std::min(window_complexity(chords, mode) / 2.0, 1.0);
  f[1] = tension_arc(chords, mode);
  f[2] = variety(chords);
  f[3] = cycle_period(chords) < static_cast<int>(n) ? 1.0 : 0.0;
  for (const auto& c : chords) {
    f[4] += (is_seventh(c.quality()) ? 1.0 : 0.0) * inv;
    f[5] += (has_upper_extension(c) ? 1.0 : 0.0) * inv;
    f[6] += (altered(c) ? 1.0 : 0.0) * inv;
    f[7] += (family(c.quality()) == 1 ? 1.0 : 0.0) * inv;
    f[8] += (in_scale(mode, c.degree()) ? 0.0 : 1.0) * inv;
    f[9] += (c.bass() && *c.bass() != c.degree() ? 1.0 : 0.0) * inv;
    f[10] += (family(c.quality()) == 5 ? 1.0 : 0.0) * inv;
    f[static_cast<std::size_t>(kTasteDense + (c.degree() % 12) * kTasteFamilies +
                               family(c.quality()))] += inv;
  }
  std::vector<int> roots;
  for (const auto& c : chords)
    if (roots.empty() || roots.back() != c.degree() % 12) roots.push_back(c.degree() % 12);
  f[11] = static_cast<double>(roots.size()) * inv;  // how often the root moves
  if (n >= 2) {
    const double inv_moves = 1.0 / static_cast<double>(n - 1);
    for (std::size_t i = 1; i < n; ++i) {
      const int step = ((chords[i].degree() - chords[i - 1].degree()) % 12 + 12) % 12;
      f[static_cast<std::size_t>(kTasteDense + 12 * kTasteFamilies + step * kTasteFamilies +
                                 family(chords[i].quality()))] += inv_moves;
    }
  }
  return f;
}

TasteVec mean_features(std::span<const std::vector<Chord>> progressions, Mode mode) {
  TasteVec m{};
  if (progressions.empty()) return m;
  for (const auto& p : progressions) {
    const auto f = taste_features(p, mode);
    for (std::size_t i = 0; i < m.size(); ++i) m[i] += f[i];
  }
  for (double& v : m) v /= static_cast<double>(progressions.size());
  return m;
}

Taste Taste::fit(std::span<const TasteRating> ratings) {
  Taste t;
  if (ratings.empty()) return t;
  // Ratings with no reference are centred on the mean of everything rated.
  TasteVec all{};
  for (const auto& r : ratings) {
    const auto f = taste_features(r.chords, r.mode);
    for (std::size_t i = 0; i < all.size(); ++i) all[i] += f[i];
  }
  for (double& v : all) v /= static_cast<double>(ratings.size());
  for (const auto& r : ratings) {
    const double y = r.rating >= 2 ? 2.0 : r.rating > 0 ? 1.0 : r.rating < 0 ? -1.0 : 0.0;
    if (y == 0.0) continue;
    const auto f = taste_features(r.chords, r.mode);
    const bool ref = r.reference.size() == f.size();
    for (std::size_t i = 0; i < f.size(); ++i)
      t.w_[i] += y * (f[i] - (ref ? r.reference[i] : all[i]));
    t.evidence_ += std::abs(y);
    ++t.ratings_;
  }
  for (double& w : t.w_) w /= t.evidence_ + kPrior;
  return t;
}

double Taste::raw(const TasteVec& x) const {
  double s = 0;
  for (std::size_t i = 0; i < x.size(); ++i) s += w_[i] * x[i];
  return s;
}

std::vector<double> Taste::terms(std::span<const TasteVec> pool) const {
  std::vector<double> out(pool.size(), 0.0);
  if (!active() || pool.empty()) return out;
  double mean = 0;
  for (std::size_t i = 0; i < pool.size(); ++i) mean += (out[i] = raw(pool[i]));
  mean /= static_cast<double>(pool.size());
  for (double& v : out) v = kWeight * std::tanh((v - mean) / kScale);
  return out;
}

double Taste::confidence() const {
  return evidence_ / (evidence_ + kPrior);
}

}  // namespace chordgen::gen
