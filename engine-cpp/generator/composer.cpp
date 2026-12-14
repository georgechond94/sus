#include "generator/composer.hpp"

#include <algorithm>
#include <bitset>
#include <cmath>
#include <fstream>
#include <limits>
#include <numeric>
#include <set>
#include <stdexcept>
#include <tuple>

#include <nlohmann/json.hpp>

namespace chordgen::gen {
namespace {

// Decoder states, as in ml/model/sample.py.
enum State : int {
  kExpectDeg = 0,
  kAfterDeg,
  kAfterQual,
  kAfterExt,
  kAfterBass,
  kMustEos,
  kDone,
  kMarker
};

struct Rng {  // splitmix64 stream
  std::uint64_t s;
  std::uint64_t next() {
    std::uint64_t z = (s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
  }
  double uniform() { return static_cast<double>(next() >> 11) * 0x1.0p-53; }
};

constexpr int kFeatures = 10;
enum Feature {
  kLoglik,
  kVoiceLeading,
  kTensionArc,
  kLoopClosure,
  kComplexityMatch,
  kSurpriseMatch,
  kVariety,
  kCliche,
  kMemorised,
  kSessionHistory
};

using Key = std::tuple<int, int, std::uint16_t, int>;
Key key_of(const Chord& c) {
  return {c.degree(), static_cast<int>(c.quality()), c.extensions().bits(), c.bass().value_or(-1)};
}

bool passes_hard_filters(const Candidate& c, const Request& req) {
  const auto& ch = c.chords;
  const int n = req.length;
  if (static_cast<int>(ch.size()) != n) return false;
  for (int i = 2; i < n; ++i) {
    const auto ui = static_cast<std::size_t>(i);
    if (ch[ui].harmony_equals(ch[ui - 1]) && ch[ui - 1].harmony_equals(ch[ui - 2])) return false;
  }
  std::set<Key> keys;
  for (const auto& x : ch) keys.insert(key_of(x));
  if (n >= 4 && static_cast<int>(keys.size()) < std::min(3, n)) return false;
  if (!req.locked.empty() && req.chords.size() == ch.size())
    for (std::size_t i = 0; i < ch.size(); ++i)
      if (i < req.locked.size() && req.locked[i] && !ch[i].harmony_equals(req.chords[i]))
        return false;
  return true;
}

}  // namespace

ComposerConfig ComposerConfig::load(const std::filesystem::path& path) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("cannot open " + path.string());
  const auto j = nlohmann::json::parse(in);
  ComposerConfig c;
  const char* names[kFeatures] = {
      "loglik",         "voice_leading", "tension_arc", "loop_closure", "complexity_match",
      "surprise_match", "variety",       "cliche",      "memorised",    "session_history"};
  for (int i = 0; i < kFeatures; ++i)
    c.weights[static_cast<std::size_t>(i)] = j.at("weights").at(names[i]).get<double>();
  const auto& s = j.at("sampling");
  c.candidates = s.value("candidates", 64);
  c.temperature = s.value("temperature", 0.9);
  c.top_p = s.value("top_p", 0.9);
  c.twist_temperature = s.value("twist_temperature", 1.4);
  c.extra_rounds = s.value("extra_rounds", 3);
  const auto& su = j.at("surprise");
  c.band_low = su.at("band_low").get<double>();
  c.band_high = su.at("band_high").get<double>();
  c.resolution_median = su.at("resolution_median").get<double>();
  const auto t = j.at("complexity_targets").get<std::vector<double>>();
  for (std::size_t i = 0; i < 5 && i < t.size(); ++i) c.complexity_targets[i] = t[i];
  if (j.contains("repeat_rate")) c.repeat_rate = j.at("repeat_rate").get<std::vector<double>>();
  return c;
}

int twist_budget(double surprise, int n, double u) {
  const double s = std::clamp(surprise, 0.0, 1.0);
  constexpr std::array<std::pair<double, double>, 5> pts = {
      {{0.0, 0.0}, {0.25, 1.0}, {0.5, 1.5}, {0.75, 2.0}, {1.0, 3.0}}};
  double k = 0;
  for (std::size_t i = 1; i < pts.size(); ++i) {
    if (s <= pts[i].first) {
      const auto [x0, y0] = pts[i - 1];
      const auto [x1, y1] = pts[i];
      k = y0 + (y1 - y0) * (s - x0) / (x1 - x0);
      break;
    }
  }
  k *= std::max(1.0, n / 8.0);
  const double base = std::floor(k);
  return static_cast<int>(base) + (u < k - base ? 1 : 0);
}

std::vector<int> twist_positions(int n, int k, std::span<const bool> locked, bool loop,
                                 std::uint64_t seed) {
  std::vector<int> allowed;
  std::vector<double> w;
  for (int i = 1; i < n; ++i) {
    if (static_cast<std::size_t>(i) < locked.size() && locked[static_cast<std::size_t>(i)])
      continue;
    allowed.push_back(i);
    w.push_back((i % 2 == 1 ? 2.0 : 1.0) * (loop && i == n - 1 ? 1.5 : 1.0));
  }
  Rng rng{seed ^ 0x5157ull};
  std::vector<int> out;
  for (int t = 0; t < k && !allowed.empty(); ++t) {  // weighted sampling without replacement
    const double total = std::accumulate(w.begin(), w.end(), 0.0);
    double u = rng.uniform() * total;
    std::size_t pick = 0;
    while (pick + 1 < w.size() && u >= w[pick]) u -= w[pick++];
    out.push_back(allowed[pick]);
    allowed.erase(allowed.begin() + static_cast<long>(pick));
    w.erase(w.begin() + static_cast<long>(pick));
  }
  std::sort(out.begin(), out.end());
  return out;
}

Composer::Composer(std::unique_ptr<Model> model, Vocab vocab, ComposerConfig cfg,
                   std::unique_ptr<CorpusIndex> index)
    : model_(std::move(model)),
      vocab_(std::move(vocab)),
      cfg_(cfg),
      index_(std::move(index)),
      voicer_(std::make_unique<voicing::VoicingEngine>()) {
  if (model_->config().vocab != vocab_.size())
    throw std::runtime_error("model and vocab sizes differ");
  umodel_ = model_->share();
}

std::unique_ptr<Composer> Composer::load(const std::filesystem::path& folder) {
  auto model = Model::load(folder / "weights.bin");
  Vocab vocab = Vocab::load(folder / "vocab.json");
  if (model->config().vocab_hash != vocab.hash())
    throw std::runtime_error("weights.bin was exported with a different vocab (hash mismatch)");
  auto cfg = ComposerConfig::load(folder / "rerank.json");
  std::unique_ptr<CorpusIndex> index;
  if (std::filesystem::exists(folder / "memorised.bloom") &&
      std::filesystem::exists(folder / "cliches.json"))
    index = std::make_unique<CorpusIndex>(
        CorpusIndex::load(folder / "memorised.bloom", folder / "cliches.json"));
  return std::make_unique<Composer>(std::move(model), std::move(vocab), cfg, std::move(index));
}

namespace {

constexpr int kMaxTotal = 16 * 32;  // 16 chords of the longest length
using Reach = std::array<std::bitset<kMaxTotal + 1>, 17>;

// reach[m][t]: m durations, each >= floor, can add up to t sixteenths.
const Reach& reach_for(int floor) {
  auto build = [](int f) {
    Reach r{};
    r[0].set(0);
    for (std::size_t m = 1; m < r.size(); ++m)
      for (int t = 0; t <= kMaxTotal; ++t)
        if (r[m - 1].test(static_cast<std::size_t>(t)))
          for (int d : kDurations)
            if (d >= f && t + d <= kMaxTotal) r[m].set(static_cast<std::size_t>(t + d));
    return r;
  };
  static const Reach r1 = build(1), r2 = build(2), r4 = build(4);
  return floor >= 4 ? r4 : floor >= 2 ? r2 : r1;
}

bool reachable(const Reach& r, int m, int t) {
  return m >= 0 && m < static_cast<int>(r.size()) && t >= 0 && t <= kMaxTotal &&
         r[static_cast<std::size_t>(m)].test(static_cast<std::size_t>(t));
}

}  // namespace

HarmonicRhythm pace_of(int n, int sixteenths) {
  const double mean = static_cast<double>(sixteenths) / std::max(n, 1);
  if (mean < 8) return HarmonicRhythm::Fast;
  if (mean < 24) return HarmonicRhythm::Medium;
  return HarmonicRhythm::Slow;
}

std::vector<int> bar_choices(int n, std::optional<int> bars, std::optional<HarmonicRhythm> pace,
                             bool loop) {
  if (bars && *bars > 0) return {*bars};
  const HarmonicRhythm want = pace.value_or(HarmonicRhythm::Medium);
  // Never faster than a chord per beat, nor longer than the longest chord token allows.
  const int longest = kDurations.back();
  std::vector<int> pool;
  auto consider = [&](int b) {
    if (4 * n <= b * kBar && b * kBar <= longest * n) pool.push_back(b);
  };
  if (loop)
    for (int b : {1, 2, 4, 8, 16}) consider(b);
  else
    for (int b = 1; b <= 16; ++b) consider(b);
  if (pool.empty()) pool.push_back(std::max(1, (n + 3) / 4));
  std::vector<int> choices;
  for (int b : pool)
    if (pace_of(n, b * kBar) == want) choices.push_back(b);
  if (choices.empty()) {  // e.g. 16 chords "slow": the bar count nearest that pace
    const double mid = want == HarmonicRhythm::Fast ? 4 : want == HarmonicRhythm::Slow ? 32 : 16;
    int best = pool.front();
    for (int b : pool)
      if (std::abs(b * kBar / static_cast<double>(n) - mid) <
          std::abs(best * kBar / static_cast<double>(n) - mid))
        best = b;
    choices.push_back(best);
  }
  return choices;
}

std::optional<TimingPlan> timing_plan(const Request& req, int generated, int locked_sum) {
  if (!req.timing || generated < 1) return std::nullopt;
  const int n = req.length;
  const auto choices = bar_choices(n, req.bars, req.pace, req.loop);
  // A beat per chord when the bars allow it, else an 8th, else anything.
  for (int floor : {4, 2, 1}) {
    TimingPlan plan;
    for (int b : choices)
      if (reachable(reach_for(floor), generated, b * kBar - locked_sum))
        plan.totals.push_back(b * kBar - locked_sum);
    if (plan.totals.empty()) continue;
    plan.min_duration = floor;
    plan.hrhy = pace_of(n, *std::min_element(choices.begin(), choices.end()) * kBar);
    return plan;
  }
  return std::nullopt;
}

std::vector<int> Composer::control_prefix(const Request& req, bool drop_style,
                                          HarmonicRhythm hrhy) const {
  Controls c;
  if (!drop_style) c.style = req.style;
  if (req.complexity)
    c.complexity = std::clamp(static_cast<int>(std::lround(*req.complexity)), 1, 5);
  c.mode = req.mode;
  c.length = req.length;
  c.harmonic_rhythm = hrhy;
  c.loop = req.loop;
  return control_ids(c);
}

double Composer::voice_cost(std::span<const Chord> chords) {
  std::array<voicing::Voicing, voicing::kMaxChords> out{};
  voicing::Params p;
  const int n = voicer_->voice(chords, 0, p, out);
  double total = 0;
  for (int i = 1; i < n; ++i)
    total += voicing::movement(out[static_cast<std::size_t>(i - 1)].upper(),
                               out[static_cast<std::size_t>(i)].upper());
  return total;
}

std::vector<Candidate> Composer::decode(std::span<const int> prompt, std::span<const int> uprompt,
                                        std::span<const int> spans, std::uint64_t seed, bool infill,
                                        std::span<const int> twists, double guidance,
                                        const TimingPlan* plan) {
  const int B = std::max(1, cfg_.candidates);
  const int V = vocab_.size();
  const int per_chord = plan ? 5 : 4;
  const int total = std::accumulate(spans.begin(), spans.end(), 0);
  const int max_steps = total * per_chord + static_cast<int>(spans.size()) + 2;
  const bool guided = !uprompt.empty() && guidance != 1.0;
  model_->reserve(B, static_cast<int>(prompt.size()), max_steps + 1);
  std::vector<float> first(static_cast<std::size_t>(V)), logits(static_cast<std::size_t>(B * V));
  std::vector<float> ufirst, ulogits;
  model_->prefill(prompt, first);
  for (int r = 0; r < B; ++r)
    std::copy(first.begin(), first.end(), logits.begin() + static_cast<long>(r) * V);
  if (guided) {
    umodel_->reserve(B, static_cast<int>(uprompt.size()), max_steps + 1);
    ufirst.resize(static_cast<std::size_t>(V));
    ulogits.resize(logits.size());
    umodel_->prefill(uprompt, ufirst);
    for (int r = 0; r < B; ++r)
      std::copy(ufirst.begin(), ufirst.end(), ulogits.begin() + static_cast<long>(r) * V);
  }
  // Token-class masks (fixed layout, ADR 0002) and the data-dependent EXT combos.
  auto is_deg = [](int t) { return t >= tok::kDeg0 && t < tok::kDeg0 + 12; };
  auto is_qual = [](int t) {
    return t >= tok::kQual0 && t < tok::kQual0 + kNumQualities &&
           t != tok::kQual0 + static_cast<int>(Quality::Power);
  };
  auto is_ext = [&](int t) { return t == tok::kExtNone || t >= tok::kNumFixedTokens; };
  auto is_bass = [](int t) { return t >= tok::kBassRoot && t < tok::kBass0 + 12; };
  auto is_dur = [](int t) {
    return t >= tok::kDur0 && t < tok::kDur0 + static_cast<int>(kDurations.size());
  };

  // Lengths: each DUR choice keeps some allowed total reachable (whole bars, ADR 0010).
  const Reach& reach = reach_for(plan ? plan->min_duration : 1);
  auto dur_ok = [&](int t, int used, int done) {
    const int d = kDurations[static_cast<std::size_t>(t - tok::kDur0)];
    if (!plan || d < plan->min_duration) return plan == nullptr;
    for (int total_ok : plan->totals)
      if (reachable(reach, total - done - 1, total_ok - used - d)) return true;
    return false;
  };
  std::vector<int> used(static_cast<std::size_t>(B), 0);
  Rng rng{seed * 0x9E3779B97F4A7C15ull + 17};
  std::vector<int> state(static_cast<std::size_t>(B), infill ? kMarker : kExpectDeg);
  std::vector<int> span_idx(static_cast<std::size_t>(B), 0),
      in_span(static_cast<std::size_t>(B), 0);
  std::vector<std::vector<int>> cur(static_cast<std::size_t>(B));
  std::vector<double> lp_cur(static_cast<std::size_t>(B), 0.0);
  std::vector<std::vector<std::vector<int>>> chords(static_cast<std::size_t>(B));
  std::vector<std::vector<float>> lps(static_cast<std::size_t>(B));
  std::vector<int> next(static_cast<std::size_t>(B));
  std::vector<std::pair<float, int>> cand;
  cand.reserve(static_cast<std::size_t>(V));
  std::vector<double> g(static_cast<std::size_t>(V)), probs;
  probs.reserve(static_cast<std::size_t>(V));
  for (int step = 0; step < max_steps; ++step) {
    bool all_done = true;
    for (int r = 0; r < B; ++r) all_done &= state[static_cast<std::size_t>(r)] == kDone;
    if (all_done) break;
    for (int r = 0; r < B; ++r) {
      const auto ur = static_cast<std::size_t>(r);
      const float* lg = logits.data() + static_cast<long>(r) * V;
      const int st = state[ur];
      if (st == kDone) {
        next[ur] = tok::kEos;
        continue;
      }
      // Guided logits and their log-normaliser (for the chord log-probability).
      double mx = -1e300;
      for (int t = 0; t < V; ++t) {
        double v = lg[t];
        if (guided) {
          const double u = ulogits[static_cast<std::size_t>(r * V + t)];
          v = u + guidance * (v - u);
        }
        g[static_cast<std::size_t>(t)] = v;
        mx = std::max(mx, v);
      }
      double z = 0;
      for (double v : g) z += std::exp(v - mx);
      const double logz = mx + std::log(z);
      // Allowed tokens for this state.
      cand.clear();
      const bool twist = std::find(twists.begin(), twists.end(),
                                   static_cast<int>(chords[ur].size())) != twists.end() &&
                         st < kMustEos;
      const double temp = twist ? cfg_.twist_temperature : cfg_.temperature;
      for (int t = 0; t < V; ++t) {
        bool ok = false;
        if (st >= kMarker)
          ok = t == tok::kMask0 + (st - kMarker);
        else if (st == kExpectDeg)
          ok = is_deg(t);
        else if (st == kAfterDeg)
          ok = is_qual(t);
        else if (st == kAfterQual)
          ok = is_ext(t);
        else if (st == kAfterExt)
          ok = is_bass(t);
        else if (st == kAfterBass)
          ok = is_dur(t) && dur_ok(t, used[ur], static_cast<int>(chords[ur].size()));
        else if (st == kMustEos)
          ok = t == tok::kEos;
        if (ok) cand.push_back({static_cast<float>(g[static_cast<std::size_t>(t)] / temp), t});
      }
      if (cand.empty()) {
        next[ur] = tok::kEos;
        state[ur] = kDone;
        continue;
      }
      std::sort(cand.begin(), cand.end(), [](auto a, auto b) { return a.first > b.first; });
      double norm = 0;
      probs.assign(cand.size(), 0.0);
      for (std::size_t i = 0; i < cand.size(); ++i)
        norm += (probs[i] = std::exp(cand[i].first - cand[0].first));
      const double top_p = twist ? 1.0 : cfg_.top_p;
      double cum = 0;
      std::size_t keep = 0;
      for (; keep < cand.size(); ++keep) {
        if (keep > 0 && cum >= top_p) break;
        cum += probs[keep] / norm;
      }
      double kept = 0;
      for (std::size_t i = 0; i < keep; ++i) kept += probs[i];
      double u = rng.uniform() * kept;
      std::size_t pick = 0;
      while (pick + 1 < keep && u >= probs[pick]) u -= probs[pick++];
      const int t = cand[pick].second;
      next[ur] = t;
      if (st >= kMarker) {
        state[ur] = kExpectDeg;
        continue;
      }
      if (t == tok::kEos) {
        state[ur] = kDone;
        continue;
      }
      cur[ur].push_back(t);
      if (st == kAfterBass)  // a length: counted, not part of the harmony's log-probability
        used[ur] += kDurations[static_cast<std::size_t>(t - tok::kDur0)];
      else
        lp_cur[ur] += g[static_cast<std::size_t>(t)] - logz;
      state[ur] = st < kAfterBass ? st + 1 : kExpectDeg;
      if (static_cast<int>(cur[ur].size()) == per_chord) {
        chords[ur].push_back(cur[ur]);
        lps[ur].push_back(static_cast<float>(lp_cur[ur]));
        cur[ur].clear();
        lp_cur[ur] = 0;
        state[ur] = kExpectDeg;
        if (++in_span[ur] == spans[static_cast<std::size_t>(span_idx[ur])]) {
          ++span_idx[ur];
          in_span[ur] = 0;
          if (span_idx[ur] == static_cast<int>(spans.size()))
            state[ur] = kMustEos;
          else if (infill)
            state[ur] = kMarker + span_idx[ur];
        }
      }
    }
    model_->step(next, logits);
    if (guided) umodel_->step(next, ulogits);
  }
  std::vector<Candidate> out;
  for (int r = 0; r < B; ++r) {
    const auto ur = static_cast<std::size_t>(r);
    if (static_cast<int>(chords[ur].size()) != total) continue;
    Candidate c;
    for (const auto& ids : chords[ur]) c.chords.push_back(decode_chord(vocab_, ids));
    c.chord_logprobs = lps[ur];
    out.push_back(std::move(c));
  }
  return out;
}

std::vector<Chord> Composer::next_chords(const Request& req, std::span<const Chord> history,
                                         int k) {
  Request r = req;
  r.surprise = 0.0;
  std::vector<double> scores;
  const auto table = chords_by_root(r, history, &scores);
  std::array<int, 12> order{};
  for (int i = 0; i < 12; ++i) order[static_cast<std::size_t>(i)] = i;
  std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
    return scores[static_cast<std::size_t>(a)] > scores[static_cast<std::size_t>(b)];
  });
  std::vector<Chord> out;
  for (int i = 0; i < std::min(k, 12); ++i)
    out.push_back(table[static_cast<std::size_t>(order[static_cast<std::size_t>(i)])]);
  return out;
}

std::vector<Chord> Composer::chords_by_root(const Request& req, std::span<const Chord> history,
                                            std::vector<double>* scores) {
  constexpr int B = 12;
  const int V = vocab_.size();
  Controls c;
  c.style = req.style;
  if (req.complexity)
    c.complexity = std::clamp(static_cast<int>(std::lround(*req.complexity)), 1, 5);
  c.mode = req.mode;
  c.harmonic_rhythm = HarmonicRhythm::Unknown;  // untimed, like an untimed progression
  auto prompt = control_ids(c);
  const bool guided = req.style && req.guidance != 1.0;
  Controls uc = c;
  uc.style.reset();
  auto uprompt = guided ? control_ids(uc) : std::vector<int>{};
  const std::size_t from = history.size() > 8 ? history.size() - 8 : 0;
  for (std::size_t i = from; i < history.size(); ++i) {
    const auto ids = chord_ids(vocab_, history[i].with_duration(std::nullopt), false);
    prompt.insert(prompt.end(), ids.begin(), ids.end());
    if (guided) uprompt.insert(uprompt.end(), ids.begin(), ids.end());
  }
  std::vector<float> first(static_cast<std::size_t>(V)), logits(static_cast<std::size_t>(B * V)),
      ufirst, ulogits;
  model_->reserve(B, static_cast<int>(prompt.size()), 4);
  model_->prefill(prompt, first);
  if (guided) {
    ulogits.resize(logits.size());
    ufirst.resize(first.size());
    umodel_->reserve(B, static_cast<int>(uprompt.size()), 4);
    umodel_->prefill(uprompt, ufirst);
  }
  auto guide = [&](float cond, float u) {
    return guided ? u + req.guidance * (double{cond} - u) : double{cond};
  };
  // Scores: the root among the 12 degree tokens, then each pick among its allowed tokens.
  std::array<double, B> score{};
  {
    double mx = -1e300;
    for (int r = 0; r < B; ++r) {
      const auto t = static_cast<std::size_t>(tok::kDeg0 + r);
      score[static_cast<std::size_t>(r)] = guide(first[t], guided ? ufirst[t] : 0.0f);
      mx = std::max(mx, score[static_cast<std::size_t>(r)]);
    }
    double z = 0;
    for (double s : score) z += std::exp(s - mx);
    const double logz = mx + std::log(z);
    for (double& s : score) s -= logz;
  }
  std::array<std::array<int, 4>, B> ids{};
  std::array<int, B> tokens{};
  for (int r = 0; r < B; ++r) {
    ids[static_cast<std::size_t>(r)][0] = tokens[static_cast<std::size_t>(r)] = tok::kDeg0 + r;
    ids[static_cast<std::size_t>(r)][3] = tok::kBassRoot;
  }
  const double temp = req.surprise <= 0.0 ? 0.0 : 0.4 + 0.8 * std::clamp(req.surprise, 0.0, 1.0);
  std::uint64_t h = req.seed ^ 0xA11CE5ull;
  for (std::size_t i = from; i < history.size(); ++i)  // the chords the model sees
    for (int t : chord_ids(vocab_, history[i].with_duration(std::nullopt), false))
      h = h * std::uint64_t{1099511628211u} + static_cast<std::uint64_t>(t);
  Rng rng{h};
  auto is_qual = [](int t) {
    return t >= tok::kQual0 && t < tok::kQual0 + kNumQualities &&
           t != tok::kQual0 + static_cast<int>(Quality::Power);
  };
  auto is_ext = [&](int t) { return t == tok::kExtNone || t >= tok::kNumFixedTokens; };
  for (int pos = 1; pos <= 2; ++pos) {  // QUAL, then EXT
    model_->step(tokens, logits);
    if (guided) umodel_->step(tokens, ulogits);
    for (int r = 0; r < B; ++r) {
      const float* lg = logits.data() + static_cast<long>(r) * V;
      std::vector<std::pair<double, int>> cand;
      for (int t = 0; t < V; ++t) {
        if (!(pos == 1 ? is_qual(t) : is_ext(t))) continue;
        const double v = guide(lg[t], guided ? ulogits[static_cast<std::size_t>(r * V + t)] : 0.0f);
        cand.push_back({v, t});
      }
      std::sort(cand.begin(), cand.end(), [](auto a, auto b) { return a.first > b.first; });
      int pick = cand.front().second;
      double pick_v = cand.front().first;
      if (temp > 0) {
        double z = 0;
        for (const auto& [v, t] : cand) z += std::exp((v - cand.front().first) / temp);
        double u = rng.uniform() * z;
        for (const auto& [v, t] : cand)
          if ((u -= std::exp((v - cand.front().first) / temp)) <= 0) {
            pick = t;
            pick_v = v;
            break;
          }
      }
      double zc = 0;
      for (const auto& [v, t] : cand) zc += std::exp(v - cand.front().first);
      score[static_cast<std::size_t>(r)] += pick_v - cand.front().first - std::log(zc);
      ids[static_cast<std::size_t>(r)][static_cast<std::size_t>(pos)] = pick;
      tokens[static_cast<std::size_t>(r)] = pick;
    }
  }
  if (scores) scores->assign(score.begin(), score.end());
  std::vector<Chord> out;
  out.reserve(B);
  for (int r = 0; r < B; ++r) out.push_back(decode_chord(vocab_, ids[static_cast<std::size_t>(r)]));
  return out;
}

Result Composer::compose(const Request& req) {
  const int n = std::clamp(req.length, 1, 16);
  Rng rng{req.seed ^ 0xC0FFEEull};
  const int k = twist_budget(req.surprise, n, rng.uniform());
  std::vector<bool> locked = req.locked;
  locked.resize(static_cast<std::size_t>(n), false);
  bool lock_any =
      !req.chords.empty() && std::any_of(locked.begin(), locked.end(), [](bool b) { return b; });
  std::array<bool, 16> lockarr{};
  for (int i = 0; i < n; ++i)
    lockarr[static_cast<std::size_t>(i)] = locked[static_cast<std::size_t>(i)];
  const auto twists = twist_positions(
      n, k, std::span<const bool>(lockarr.data(), static_cast<std::size_t>(n)), req.loop, req.seed);

  Request r = req;
  r.length = n;
  // Harmonic rhythm: locked chords' lengths count toward the bars; a locked chord without a
  // length keeps the whole progression untimed.
  std::optional<TimingPlan> plan;
  {
    const bool relock = lock_any && static_cast<int>(req.chords.size()) == n;
    int nlocked = 0, locked_sum = 0;
    bool untimed = false;
    for (int i = 0; relock && i < n; ++i) {
      if (!locked[static_cast<std::size_t>(i)]) continue;
      const auto d = req.chords[static_cast<std::size_t>(i)].duration();
      untimed |= !d.has_value();
      locked_sum += d.value_or(0);
      ++nlocked;
    }
    if (!untimed) plan = timing_plan(r, n - nlocked, locked_sum);
  }
  const HarmonicRhythm hrhy = plan ? plan->hrhy : HarmonicRhythm::Unknown;
  auto locked_chord = [&](int i) {
    const Chord& c = req.chords[static_cast<std::size_t>(i)];
    return plan ? c : c.with_duration(std::nullopt);
  };
  const auto prefix = control_prefix(r, false, hrhy);
  const auto uprefix =
      (req.guidance != 1.0 && req.style) ? control_prefix(r, true, hrhy) : std::vector<int>{};
  // Prompt: plain generation, or infilling around locked chords.
  std::vector<int> prompt = prefix, uprompt = uprefix, spans;
  if (lock_any && static_cast<int>(req.chords.size()) == n) {
    std::vector<int> body;
    for (int i = 0; i < n;) {
      if (locked[static_cast<std::size_t>(i)]) {
        const auto ids = chord_ids(vocab_, locked_chord(i), plan.has_value());
        body.insert(body.end(), ids.begin(), ids.end());
        ++i;
        continue;
      }
      int j = i;
      while (j < n && !locked[static_cast<std::size_t>(j)]) ++j;
      body.push_back(tok::kMask0 + static_cast<int>(spans.size()));
      spans.push_back(j - i);
      i = j;
    }
    prompt.insert(prompt.end(), body.begin(), body.end());
    prompt.push_back(tok::kSep);
    if (!uprompt.empty()) {
      uprompt.insert(uprompt.end(), body.begin(), body.end());
      uprompt.push_back(tok::kSep);
    }
  } else {
    lock_any = false;
    spans = {n};
  }
  if (spans.empty()) {  // everything locked
    Result res;
    res.best.chords = req.chords;
    res.best.chord_logprobs.assign(req.chords.size(), 0.0f);
    return res;
  }
  // Twists are counted in generated-chord order: map chord indices to span-relative order.
  std::vector<int> gen_twists;
  {
    int g = 0;
    for (int i = 0; i < n; ++i) {
      const bool generated = !lock_any || !locked[static_cast<std::size_t>(i)];
      if (!generated) continue;
      if (std::find(twists.begin(), twists.end(), i) != twists.end()) gen_twists.push_back(g);
      ++g;
    }
  }
  auto twist_ok = [&](const Candidate& c) {
    for (int i : twists) {
      const double s = -c.chord_logprobs[static_cast<std::size_t>(i)];
      if (s < cfg_.band_low || s > cfg_.band_high) return false;
      if (i + 1 < n && -c.chord_logprobs[static_cast<std::size_t>(i + 1)] >= cfg_.resolution_median)
        return false;
    }
    return true;
  };
  std::vector<Candidate> pool;
  const int rounds = 1 + (twists.empty() ? 0 : cfg_.extra_rounds);
  for (int round = 0; round < rounds; ++round) {
    auto cands = decode(prompt, uprompt, spans,
                        req.seed * std::uint64_t{7919} + static_cast<std::uint64_t>(round),
                        lock_any, gen_twists, req.guidance, plan ? &*plan : nullptr);
    for (auto& c : cands) {
      if (lock_any) {  // splice generated chords between the locked ones
        Candidate merged;
        std::size_t g = 0;
        for (int i = 0; i < n; ++i) {
          if (locked[static_cast<std::size_t>(i)]) {
            merged.chords.push_back(locked_chord(i));
            merged.chord_logprobs.push_back(0.0f);
          } else {
            merged.chords.push_back(c.chords[g]);
            merged.chord_logprobs.push_back(c.chord_logprobs[g]);
            ++g;
          }
        }
        c = std::move(merged);
      }
      if (passes_hard_filters(c, r)) pool.push_back(std::move(c));
    }
    int ok = 0;
    for (const auto& c : pool) ok += twist_ok(c) ? 1 : 0;
    if (twists.empty() || ok >= 8) break;
  }
  Result res;
  res.twists = twists;
  if (pool.empty()) {
    res.used_fallback = true;
    return res;
  }
  if (!twists.empty()) {
    std::vector<Candidate> good;
    for (const auto& c : pool)
      if (twist_ok(c)) good.push_back(c);
    if (!good.empty()) pool = std::move(good);
  }
  // Repeated cycles at the rate real progressions of this length have (one seeded draw);
  // the reranker alone over-picks them, since a copy is easy to predict. Not with locks.
  if (!lock_any && static_cast<std::size_t>(n) < cfg_.repeat_rate.size()) {
    const bool want = rng.uniform() < cfg_.repeat_rate[static_cast<std::size_t>(n)];
    std::vector<Candidate> match;
    for (const auto& c : pool)
      if ((cycle_period(c.chords) < static_cast<int>(c.chords.size())) == want) match.push_back(c);
    if (!match.empty()) pool = std::move(match);
  }
  // Features.
  const double target = [&] {
    if (!req.complexity) return 0.0;
    const double s = std::clamp(*req.complexity, 1.0, 5.0) - 1.0;
    const int lo = static_cast<int>(std::floor(s));
    const int hi = std::min(lo + 1, 4);
    const double f = s - lo;
    return cfg_.complexity_targets[static_cast<std::size_t>(lo)] * (1 - f) +
           cfg_.complexity_targets[static_cast<std::size_t>(hi)] * f;
  }();
  std::vector<std::array<double, kFeatures>> feats(pool.size());
  for (std::size_t ci = 0; ci < pool.size(); ++ci) {
    const auto& c = pool[ci];
    auto& f = feats[ci];
    double sum = 0;
    int cnt = 0;
    for (int i = 0; i < n; ++i) {
      const float lp = c.chord_logprobs[static_cast<std::size_t>(i)];
      if (std::find(twists.begin(), twists.end(), i) != twists.end() || lp == 0.0f) continue;
      sum += lp;
      ++cnt;
    }
    f[kLoglik] = cnt ? sum / cnt : 0.0;
    f[kVoiceLeading] = voice_cost(c.chords) / std::max(n - 1, 1);
    f[kTensionArc] = tension_arc(c.chords, req.mode);
    f[kLoopClosure] = req.loop ? (loops(c.chords) ? 1.0 : 0.0) : 0.0;
    f[kComplexityMatch] =
        req.complexity
            ? std::max(0.0, 1.0 - std::abs(window_complexity(c.chords, req.mode) - target))
            : 0.5;
    int high = 0;
    for (float lp : c.chord_logprobs) high += -lp >= cfg_.band_low ? 1 : 0;
    const int kk = static_cast<int>(twists.size());
    f[kSurpriseMatch] =
        std::max(0.0, 1.0 - std::abs(high - kk) / static_cast<double>(std::max(kk, 1)));
    f[kVariety] = variety(c.chords);
    const bool easy = req.complexity && *req.complexity < 1.5;
    f[kCliche] = (easy || !index_) ? 0.0 : (index_->cliche(c.chords) ? 1.0 : 0.0);
    f[kMemorised] = index_ && index_->memorised(c.chords) ? 1.0 : 0.0;
    double sim = 0;
    for (const auto& h : history_) sim = std::max(sim, bigram_similarity(c.chords, h));
    f[kSessionHistory] = sim;
  }
  for (int fi : {static_cast<int>(kLoglik), static_cast<int>(kVoiceLeading)}) {
    double lo = 1e300, hi = -1e300;
    for (const auto& f : feats)
      lo = std::min(lo, f[static_cast<std::size_t>(fi)]),
      hi = std::max(hi, f[static_cast<std::size_t>(fi)]);
    for (auto& f : feats)
      f[static_cast<std::size_t>(fi)] =
          hi - lo < 1e-9 ? 0.5 : (f[static_cast<std::size_t>(fi)] - lo) / (hi - lo);
  }
  for (std::size_t ci = 0; ci < pool.size(); ++ci) {
    double s = 0;
    for (int fi = 0; fi < kFeatures; ++fi)
      s += cfg_.weights[static_cast<std::size_t>(fi)] * feats[ci][static_cast<std::size_t>(fi)];
    pool[ci].score = s;
  }
  // The user's own taste, on top (ADR 0027), and the reference their ratings are measured by.
  {
    std::vector<TasteVec> tf(pool.size());
    for (std::size_t ci = 0; ci < pool.size(); ++ci)
      tf[ci] = taste_features(pool[ci].chords, req.mode);
    res.taste_reference.assign(kTasteFeatures, 0.0);
    for (const auto& f : tf)
      for (std::size_t i = 0; i < f.size(); ++i)
        res.taste_reference[i] += f[i] / static_cast<double>(tf.size());
    if (req.taste && req.taste->active()) {
      const auto t = req.taste->terms(tf);
      for (std::size_t ci = 0; ci < pool.size(); ++ci) pool[ci].score += t[ci];
    }
  }
  std::stable_sort(pool.begin(), pool.end(),
                   [](const Candidate& a, const Candidate& b) { return a.score > b.score; });
  std::set<std::vector<Key>> seen;
  for (auto& c : pool) {
    std::vector<Key> key;
    for (const auto& x : c.chords) key.push_back(key_of(x));
    if (!seen.insert(key).second) continue;
    if (seen.size() == 1)
      res.best = c;
    else if (res.alternatives.size() < 3)
      res.alternatives.push_back(c);
    else
      break;
  }
  res.considered = static_cast<int>(pool.size());
  history_.push_back(res.best.chords);
  if (history_.size() > 20) history_.erase(history_.begin());
  return res;
}

}  // namespace chordgen::gen
