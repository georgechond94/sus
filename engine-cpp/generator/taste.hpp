// A user's own taste (ADR 0027): learnt on their machine from Like / Nah / Keep, applied on top
// of the shipped reranker, never changing the shipped model. With no ratings it does nothing.
#pragma once

#include <array>
#include <span>
#include <vector>

#include "core/chord.hpp"

namespace chordgen::gen {

// Key-relative features of a progression, independent of the controls it was made with:
// - 12 overall measures (complexity, tension, variety, colour shares, ...), each about 0..1;
// - 84 chord shares: degree (12) x quality family (7);
// - 84 move shares: root interval (12) x the family moved to (7).
inline constexpr int kTasteDense = 12;
inline constexpr int kTasteFamilies = 7;
inline constexpr int kTasteFeatures = kTasteDense + 2 * 12 * kTasteFamilies;
using TasteVec = std::array<double, kTasteFeatures>;

TasteVec taste_features(std::span<const Chord> chords, Mode mode);
TasteVec mean_features(std::span<const std::vector<Chord>> progressions, Mode mode);

struct TasteRating {
  std::vector<Chord> chords;
  Mode mode = Mode::Major;
  int rating = 0;                 // 1 like, -1 nah, 2 keep
  std::vector<double> reference;  // the mean features of the options it was chosen from
                                  // (empty: unknown)
};

class Taste {
 public:
  // How strongly ratings are pulled toward neutral: this many ratings' worth of "no opinion".
  static constexpr double kPrior = 20.0;

  // The weights: what the rated progressions have more (likes) or less (nahs) of than the
  // options they came from. A Keep counts double. Order-independent.
  static Taste fit(std::span<const TasteRating> ratings);

  bool active() const { return ratings_ > 0; }
  int ratings() const { return ratings_; }
  // w · x: higher = more to this user's taste.
  double raw(const TasteVec& x) const;
  // The rerank term for each candidate: centred on the pool, bounded, at most kWeight.
  std::vector<double> terms(std::span<const TasteVec> pool) const;
  // How much the taste can move a choice now, 0..1 (for the panel).
  double confidence() const;

  static constexpr double kWeight = 1.5;  // vs the reranker's largest weight, 1.0
  static constexpr double kScale = 0.25;  // raw differences this large are near the maximum

  const TasteVec& weights() const { return w_; }

 private:
  TasteVec w_{};
  int ratings_ = 0;
  double evidence_ = 0;
};

}  // namespace chordgen::gen
