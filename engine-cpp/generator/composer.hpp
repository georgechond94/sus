// The device's generator: controls -> constrained batched sampling -> hard filters -> reranker
// (C++ twin of ml/model/controls.py). Runs on a background thread; the result is handed to the
// audio thread as an immutable object.
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "core/chord.hpp"
#include "core/tokenizer.hpp"
#include "generator/features.hpp"
#include "generator/model.hpp"
#include "generator/taste.hpp"
#include "voicing/voicing.hpp"

namespace chordgen::gen {

struct Request {
  int length = 4;
  std::optional<Style> style;
  std::optional<double> complexity;  // 1..5 continuous
  Mode mode = Mode::Major;
  bool loop = false;
  double surprise = 0.0;  // 0..1
  double guidance = 1.0;  // style strength 1..3
  std::uint64_t seed = 0;
  std::vector<Chord> chords;  // current progression (re-roll with locks)
  std::vector<bool> locked;
  bool timing = true;                  // the model chooses chord lengths (ADR 0010)
  std::optional<int> bars;             // total bars of 4/4; empty = chosen from `pace`
  std::optional<HarmonicRhythm> pace;  // slow / medium / fast; empty = medium
  const Taste* taste = nullptr;        // the user's own taste (ADR 0027); null or empty: none
};

// Harmonic-rhythm planning (twin of ml/model/controls.py; parity golden tests/golden/timing.json).
inline constexpr int kBar = 16;  // sixteenths in a 4/4 bar
HarmonicRhythm pace_of(int n, int sixteenths);
std::vector<int> bar_choices(int n, std::optional<int> bars, std::optional<HarmonicRhythm> pace,
                             bool loop);
struct TimingPlan {
  HarmonicRhythm hrhy = HarmonicRhythm::Unknown;
  std::vector<int> totals;  // allowed sums of the generated chords' lengths (sixteenths)
  int min_duration = 1;     // shortest generated chord
};
// Empty when lengths cannot be generated (timing off, or no bar count can be filled).
std::optional<TimingPlan> timing_plan(const Request& req, int generated, int locked_sum);

struct Candidate {
  std::vector<Chord> chords;
  std::vector<float> chord_logprobs;
  double score = 0.0;
};

struct Result {
  Candidate best;
  std::vector<Candidate> alternatives;  // up to 3, distinct
  std::vector<int> twists;
  int considered = 0;
  bool used_fallback = false;  // Markov / no model
  // The mean taste features of the candidates considered: what "typical" meant for this
  // request, the reference a rating of these progressions is measured against (ADR 0027).
  std::vector<double> taste_reference;
};

struct ComposerConfig {
  std::array<double, 10> weights{1.0, -0.6, 0.5, 0.8, 0.8, 0.6, 0.4, -0.5, -1.0, -0.4};
  int candidates = 64;
  double temperature = 0.9, top_p = 0.9, twist_temperature = 1.4;
  int extra_rounds = 3;
  double band_low = 3.0, band_high = 6.0, resolution_median = 1.5;
  std::array<double, 5> complexity_targets{0.0, 0.25, 0.55, 0.95, 1.8};
  // Share of real progressions of each length (index) that repeat a shorter cycle; empty
  // when the config predates it (no matching then).
  std::vector<double> repeat_rate;
  static ComposerConfig load(const std::filesystem::path& rerank_json);
};

int twist_budget(double surprise, int n, double u);
std::vector<int> twist_positions(int n, int k, std::span<const bool> locked, bool loop,
                                 std::uint64_t seed);

class Composer {
 public:
  // `index` may be null (no memorisation / cliché terms).
  Composer(std::unique_ptr<Model> model, Vocab vocab, ComposerConfig cfg,
           std::unique_ptr<CorpusIndex> index = nullptr);

  // Loads weights.bin, vocab.json, rerank.json and (if present) memorised.bloom +
  // cliches.json from an export folder. Throws when the vocab hash does not match.
  static std::unique_ptr<Composer> load(const std::filesystem::path& folder);

  Result compose(const Request& req);
  // Any-key mode: for each degree (0..11 above the tonic), the chord the model plays on it
  // after `history` (oldest first; the last 8 are used), under the request's style, complexity,
  // mode and style strength. Root position. Greedy when req.surprise is 0, else sampled with
  // more temperature as surprise grows (seeded by req.seed).
  // `scores` (optional) receives each root's log-probability: the root among the 12, then its
  // quality and extensions (with the style strength applied).
  std::vector<Chord> chords_by_root(const Request& req, std::span<const Chord> history,
                                    std::vector<double>* scores = nullptr);
  // Follow mode: the `k` likeliest next chords after `history` (greedy per root, ranked by
  // score), best first.
  std::vector<Chord> next_chords(const Request& req, std::span<const Chord> history, int k);
  void clear_history() { history_.clear(); }
  const Vocab& vocab() const { return vocab_; }

 private:
  std::vector<Candidate> decode(std::span<const int> prompt, std::span<const int> uprompt,
                                std::span<const int> spans, std::uint64_t seed, bool infill,
                                std::span<const int> twists, double guidance,
                                const TimingPlan* plan);
  std::vector<int> control_prefix(const Request& req, bool drop_style, HarmonicRhythm hrhy) const;
  double voice_cost(std::span<const Chord> chords);

  std::unique_ptr<Model> model_, umodel_;
  Vocab vocab_;
  ComposerConfig cfg_;
  std::unique_ptr<CorpusIndex> index_;
  std::unique_ptr<voicing::VoicingEngine> voicer_;
  std::vector<std::vector<Chord>> history_;
};

}  // namespace chordgen::gen
