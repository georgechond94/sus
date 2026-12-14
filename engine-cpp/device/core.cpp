#include "device/core.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <fstream>
#include <numeric>
#include <stdexcept>

#include <nlohmann/json.hpp>

#include "core/format.hpp"
#include "core/json.hpp"
#include "core/tokenizer.hpp"
#include "device/expression.hpp"
#include "device/recognize.hpp"

namespace chordgen::device {

namespace {

rhythm::Pattern load_pattern(const std::filesystem::path& file) {
  std::ifstream in(file);
  if (!in) throw std::runtime_error("cannot open " + file.string());
  return rhythm::pattern_from_json(nlohmann::json::parse(in));
}

std::uint64_t mix(std::uint64_t z) {  // splitmix64
  z += 0x9E3779B97F4A7C15ull;
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return z ^ (z >> 31);
}

int iround(float v) {
  return static_cast<int>(std::lround(v));
}

}  // namespace

DeviceCore::DeviceCore(const Resources& res)
    : fallback_(MarkovFallback::load(res.markov_json)),
      ratings_path_(res.ratings_jsonl),
      favourites_path_(res.favourites_jsonl) {
  for (int i = 0; i < kNumParams; ++i)
    params_[static_cast<std::size_t>(i)].store(kParams[static_cast<std::size_t>(i)].def);
  // The user's taste profile: the ratings logged on this machine (ADR 0027). A line that
  // does not parse is skipped, not fatal.
  if (!ratings_path_.empty()) {
    std::ifstream in(ratings_path_);
    std::string text;
    while (in && std::getline(in, text)) {
      try {
        const auto j = nlohmann::json::parse(text);
        gen::TasteRating r;
        for (const auto& c : j.at("chords")) r.chords.push_back(chord_from_json(c));
        r.mode = static_cast<Mode>(std::clamp(
            static_cast<int>(std::lround(j.at("params").at("mode").get<double>())), 0, 3));
        r.rating = j.at("rating").get<int>();
        if (j.contains("taste_reference"))
          r.reference = j.at("taste_reference").get<std::vector<double>>();
        if (!r.chords.empty()) taste_ratings_.push_back(std::move(r));
      } catch (const std::exception&) {
      }
    }
  }
  ratings_ = static_cast<int>(taste_ratings_.size());
  // Favourites (ADR 0028): one progression per line; a broken line is skipped.
  if (!favourites_path_.empty()) {
    std::ifstream in(favourites_path_);
    std::string text;
    while (in && std::getline(in, text)) {
      try {
        // (The parsed line is kept in a variable: a range-for over a member of a temporary
        // iterates a destroyed object in C++20.)
        const auto j = nlohmann::json::parse(text);
        std::vector<Chord> chords;
        for (const auto& c : j.at("chords")) chords.push_back(chord_from_json(c));
        if (!chords.empty()) favourites_.push_back(std::move(chords));
      } catch (const std::exception&) {
      }
    }
  }
  if (!res.model_dir.empty() && std::filesystem::exists(res.model_dir / "weights.bin")) {
    try {
      composer_ = gen::Composer::load(res.model_dir);
      model_version_ = res.model_dir.filename().string();
    } catch (const std::exception&) {
      composer_.reset();  // the fallback takes over; snapshot().model_loaded tells the UI
    }
  }
  if (!res.rhythm_json.empty() && std::filesystem::exists(res.rhythm_json))
    rhythm_table_ = RhythmTable::load(res.rhythm_json);
  for (auto name : kPatternFiles)
    patterns_.push_back(load_pattern(res.patterns_dir / (std::string(name) + ".json")));
  thread_ = std::thread([this] { worker(); });
}

DeviceCore::~DeviceCore() {
  quit_.store(true);
  if (thread_.joinable()) thread_.join();
}

// ---- Parameters ---------------------------------------------------------------------------

bool DeviceCore::affects_arrangement(P id) {
  switch (id) {
    case P::Key:
    case P::VoicingStyle:
    case P::Voices:
    case P::VoicingDensity:
    case P::Register:
    case P::Spread:
    case P::MelodicTop:
    case P::Smoothness:
    case P::RootPosition:
    case P::BassInversions:
    case P::Complexity:  // the Auto voicing style follows it
    case P::Pattern:
    case P::HarmonicRhythm:
    case P::Bars:
    case P::Loop:
    case P::VelocityTarget: return true;
    default: return false;
  }
}

bool DeviceCore::affects_any(P id) {
  switch (id) {
    case P::PlayMode:
    case P::Style:
    case P::Mode:
    case P::Surprise:
    case P::Strength: return true;
    default: return false;
  }
}

void DeviceCore::set_param(P id, float value) {
  const auto& sp = spec(id);
  value = std::clamp(value, sp.min, sp.max);
  auto& slot = params_[static_cast<std::size_t>(id)];
  if (const float old = slot.exchange(value); old != value) {
    // The any-key table and follow's suggestions: built on entering those modes, rebuilt when
    // their controls change.
    const auto model_mode = [](float m) {
      return iround(m) == static_cast<int>(PlayMode::AnyKey) ||
             iround(m) == static_cast<int>(PlayMode::Follow);
    };
    const bool any_change = id == P::PlayMode ? model_mode(old) || model_mode(value)
                                              : affects_any(id) && model_mode(param(P::PlayMode));
    if (affects_arrangement(id) || any_change) request(kRevoice);
    if (id == P::ModDepth) request(kExpress);
  }
}

void DeviceCore::control_in(int controller, int value) {
  value = std::clamp(value, 0, 127);
  if (controller == kFootswitchCC) {
    foot_.store(value >= 64 ? 1 : 0, std::memory_order_relaxed);
  } else if (controller == 64) {
    pedal_.store(value >= 64, std::memory_order_relaxed);
  } else if (controller == 1) {
    mod_.store(value, std::memory_order_relaxed);
    if (tension_level(value, param(P::ModDepth)) != tension_.load(std::memory_order_relaxed))
      request(kExpress);
  }
}

void DeviceCore::bend_in(double value) {
  if (std::abs(value) < 0.25) {
    bend_armed_.store(true, std::memory_order_relaxed);
    return;
  }
  if (std::abs(value) < 0.5 || param(P::BendEnable) < 0.5f) return;
  if (!bend_armed_.exchange(false, std::memory_order_relaxed)) return;  // one per gesture
  bend_gesture_.store(value < 0 ? -1 : 1, std::memory_order_relaxed);
  request(kBend);
}

float DeviceCore::param(P id) const {
  return params_[static_cast<std::size_t>(id)].load(std::memory_order_relaxed);
}

void DeviceCore::request(std::uint32_t commands) {
  pending_.fetch_or(commands, std::memory_order_release);  // lock-free, any thread
}

voicing::Params DeviceCore::voicing_params() const {
  voicing::Params v;
  v.style = static_cast<voicing::Style>(iround(param(P::VoicingStyle)));
  v.voices = iround(param(P::Voices));
  v.density = param(P::VoicingDensity) / 100.0;
  v.register_center = iround(param(P::Register));
  v.spread = param(P::Spread) / 100.0;
  v.melodic_top = param(P::MelodicTop) >= 0.5f;
  v.smoothness = param(P::Smoothness) / 100.0;
  v.inversions = param(P::RootPosition) < 0.5f;
  v.bass_inversions = param(P::BassInversions) / 100.0;
  v.complexity = std::clamp(iround(param(P::Complexity)), 1, 5);
  return v;
}

rhythm::ArrangeOptions DeviceCore::arrange_options(const State& s) const {
  rhythm::ArrangeOptions o;
  o.tonic = iround(param(P::Key));
  o.loop = param(P::Loop) >= 0.5f;
  o.bars = iround(param(P::Bars));
  const int hr = iround(param(P::HarmonicRhythm));
  const bool timed =
      !s.chords.empty() && std::all_of(s.chords.begin(), s.chords.end(),
                                       [](const Chord& c) { return c.duration().has_value(); });
  if ((hr == 2 || hr == 3) && timed)  // natural / custom: the chords' own lengths
    o.harmonic_rhythm = rhythm::HarmonicRhythm::Model;
  else if (hr == 1)
    o.harmonic_rhythm = rhythm::HarmonicRhythm::LongShort;
  else
    o.harmonic_rhythm = rhythm::HarmonicRhythm::Even;
  return o;
}

rhythm::PerformParams DeviceCore::perform_params() const {
  rhythm::PerformParams r;
  r.swing = param(P::Swing) / 100.0;
  const int grid = iround(param(P::SwingGrid));
  r.swing_grid = grid == 1 ? 8 : grid == 2 ? 16 : 0;
  r.syncopation = param(P::Syncopation) / 100.0;
  r.strum_ms = param(P::StrumMs);
  r.strum_dir = static_cast<rhythm::StrumDir>(iround(param(P::StrumDir)));
  r.strum_curve = param(P::StrumCurve);
  r.feel = static_cast<rhythm::Feel>(iround(param(P::Feel)));
  r.feel_amount = param(P::FeelAmount) / 100.0;
  r.humanize_ms = param(P::HumanizeMs);
  r.humanize_vel = param(P::HumanizeVel);
  r.velocity = iround(param(P::Velocity));
  r.accent_depth = iround(param(P::Accent));
  r.dynamics = static_cast<rhythm::Dynamics>(iround(param(P::Dynamics)));
  r.gate = param(P::Gate) / 100.0;
  r.legato = param(P::Legato) >= 0.5f;
  r.density = param(P::Density) / 100.0;
  r.variation = param(P::Variation) / 100.0;
  r.sustain_pedal = param(P::Pedal) >= 0.5f;
  r.bass_mode = static_cast<rhythm::BassMode>(iround(param(P::BassMode)));
  r.bass_channel = iround(param(P::BassChannel)) - 1;
  r.chord_channel = 0;
  r.seed = rhythm_seed_.load(std::memory_order_relaxed);
  return r;
}

// ---- Audio thread -------------------------------------------------------------------------

void DeviceCore::route_keys(std::size_t n, Keys& keys) {
  const bool zones = param(P::KeyZones) >= 0.5f;
  const bool follow = keys.mode == PlayMode::Follow;
  if (!zones) n_bass_held_ = 0;
  std::size_t m = 0;
  for (std::size_t i = 0; i < n; ++i) {
    const KeyEvent k = keys_block_[i];
    // Follow: the bass zone is the player's own left hand too.
    if (!zones || k.note >= kChordZone || (follow && k.note >= kBassZone)) {
      chord_keys_[m++] = k;
    } else if (follow && k.note == kFootswitchKey) {
      keys.suggest = k.velocity > 0 ? 1 : -1;
      keys.suggest_velocity = k.velocity > 0 ? k.velocity : keys.suggest_velocity;
    } else if (k.note >= kBassZone) {  // bass override: the last held key wins
      int w = 0;
      for (int j = 0; j < n_bass_held_; ++j)
        if (bass_held_[static_cast<std::size_t>(j)] != k.note)
          bass_held_[static_cast<std::size_t>(w++)] = bass_held_[static_cast<std::size_t>(j)];
      n_bass_held_ = w;
      if (k.velocity > 0 && n_bass_held_ < static_cast<int>(bass_held_.size()))
        bass_held_[static_cast<std::size_t>(n_bass_held_++)] = k.note;
    } else if (k.note >= kSwitchZone && k.velocity > 0) {
      switch (k.note - kSwitchZone) {
        case 0: request(kReroll); break;       // C1
        case 2: request(kNextAlt); break;      // D1
        case 4: request(kPrevAlt); break;      // E1
        case 5: request(kLockCurrent); break;  // F1
        case 7:                                // G1
          set_param(P::Latch, param(P::Latch) >= 0.5f ? 0.0f : 1.0f);
          break;
        case 9: keys.panic = true; break;  // A1
        default: break;
      }
    }
  }
  keys.events = std::span<const KeyEvent>(chord_keys_.data(), m);
  keys.bass_note = n_bass_held_ > 0 ? bass_held_[static_cast<std::size_t>(n_bass_held_ - 1)] : -1;
}

int DeviceCore::process(const Transport& t, std::span<rhythm::Event> out) {
  std::size_t n = 0;
  KeyEvent k;
  while (n < keys_block_.size() && keys_in_.pop(k)) keys_block_[n++] = k;
  Keys keys;
  keys.mode = static_cast<PlayMode>(std::clamp(iround(param(P::PlayMode)), 0, 4));
  route_keys(n, keys);
  if (keys.mode == PlayMode::Follow) {
    // The worker follows the held notes (from nothing when the mode is entered).
    bool sent = keys.mode != last_mode_ && follow_in_.push({255, 0});
    for (const auto& e : keys.events) sent = follow_in_.push(e) || sent;
    if (sent) request(kFollow);
    const int foot = foot_.load(std::memory_order_relaxed);
    if (foot != foot_seen_ && keys.suggest == 0) keys.suggest = foot ? 1 : -1;
    foot_seen_ = foot;
  }
  last_mode_ = keys.mode;
  keys.white_keys = iround(param(P::SlotLayout)) == 1;
  keys.latch = param(P::Latch) >= 0.5f || pedal_.load(std::memory_order_relaxed);
  keys.tonic = std::clamp(iround(param(P::Key)), 0, 11);
  keys.audition = audition_.load(std::memory_order_relaxed);
  const int written = player_.process(t, perform_params(), out, keys);
  heard_tonic_.store(
      player_.progression_playing() ? ((keys.tonic + player_.transpose()) % 12 + 12) % 12 : -1,
      std::memory_order_relaxed);
  playing_.store(player_.playing_chord(), std::memory_order_relaxed);
  if (player_.any_presses() != any_reported_) {  // an any-key chord was struck
    any_reported_ = player_.any_presses();
    if (any_in_.push({player_.any_chord(), player_.any_voicing()})) request(kAnyPlayed);
  }
  adopted_.store(player_.serial(), std::memory_order_release);
  return written;
}

// ---- Worker -------------------------------------------------------------------------------

void DeviceCore::worker() {
  using namespace std::chrono_literals;
  while (!quit_.load()) {
    // A bend substitution lasts one chord: once its program is playing, the next one (as
    // written, taking over at the chord after) is published.
    if (revert_due()) {
      busy_.store(true);
      bend_k_ = -1;
      bend_chord_.reset();
      publish(false);
      revert_after_.store(0, std::memory_order_release);
      continue;
    }
    const std::uint32_t c = pending_.exchange(0, std::memory_order_acquire);
    if (c == 0) {
      busy_.store(false);
      std::this_thread::sleep_for(3ms);  // polling keeps request() wait-free on any thread
      continue;
    }
    busy_.store(true);
    handle(c);
  }
}

void DeviceCore::wait_idle() const {
  using namespace std::chrono_literals;
  std::this_thread::sleep_for(10ms);
  while (pending_.load() != 0 || busy_.load() || revert_due()) std::this_thread::sleep_for(2ms);
}

void DeviceCore::handle(std::uint32_t c) {
  if (c & kRestore) {  // a restored set wins over generation requests made before it
    publish(true);
    return;
  }
  bool fresh = false;
  const bool generating = (c & (kGenerate | kReroll)) != 0;
  if (generating)
    fresh = generate((c & kGenerate) == 0);
  else if (c & (kNextAlt | kPrevAlt))
    fresh = switch_option((c & kNextAlt) ? 1 : -1);
  else if (c & kSelectOption) {
    int step = 0;
    {
      std::lock_guard lock(mutex_);
      step = option_target_.load() - state_.option;
    }
    fresh = step != 0 && switch_option(step);
  } else if (c & kFavourite) {
    std::lock_guard lock(mutex_);
    const int i = favourite_target_.exchange(-1);
    const int n = static_cast<int>(favourites_.size());
    if (i >= 0 && i < n) {
      push_undo();
      state_.chords = favourites_[static_cast<std::size_t>(n - 1 - i)];  // newest first
      state_.locked.assign(state_.chords.size(), false);
      state_.overrides.assign(state_.chords.size(), {});
      state_.options = {state_.chords};
      state_.options_locked = state_.locked;
      state_.option = 0;
      state_.fallback = false;
      state_.taste_reference.clear();
      version_.fetch_add(1);
      fresh = true;
    }
  } else if (c & (kUndo | kRedo)) {
    std::lock_guard lock(mutex_);
    auto& from = (c & kUndo) ? undo_ : redo_;
    auto& to = (c & kUndo) ? redo_ : undo_;
    if (!from.empty()) {
      to.push_back(state_);
      state_ = std::move(from.back());
      from.pop_back();  // (generations run on this thread too: none is in flight)
      version_.fetch_add(1);
      fresh = true;
    }
  }
  if (c & kLockCurrent) lock_current();
  bool revoice = (c & kRevoice) != 0;
  const bool following = iround(param(P::PlayMode)) == static_cast<int>(PlayMode::Follow);
  if (c & kAnyPlayed) {
    AnyPlayed a;
    while (any_in_.pop(a)) {
      if (!a.chord) continue;
      any_prev_ = a.voicing;
      ++any_count_;
      if (following) {  // the footswitch's chord is what is heard now
        hear(*a.chord);
        continue;
      }
      any_history_.push_back(*a.chord);
      if (any_history_.size() > 8) any_history_.erase(any_history_.begin());
      std::lock_guard lock(mutex_);
      any_heard_ = any_history_;
      any_last_ = a.chord;
    }
    version_.fetch_add(1);
    revoice = true;
  }
  if (c & kFollow) {
    KeyEvent k;
    while (follow_in_.pop(k)) {
      if (k.note == 255)
        follow_held_.fill(false);
      else
        follow_held_[k.note & 127] = k.velocity > 0;
    }
    std::vector<int> notes;
    for (int i = 0; i < 128; ++i)
      if (follow_held_[static_cast<std::size_t>(i)]) notes.push_back(i);
    const int tonic = std::clamp(iround(param(P::Key)), 0, 11);
    if (const auto chord = recognize(notes, tonic)) {
      // What the player voiced: the next suggestion is voiced on from it.
      voicing::Voicing v;
      v.bass = static_cast<std::int8_t>(notes.front());
      for (std::size_t i = 1; i < notes.size() && v.count < voicing::kMaxNotes; ++i)
        v.notes[static_cast<std::size_t>(v.count++)] = static_cast<std::int8_t>(notes[i]);
      any_prev_ = v;
      if (hear(*chord)) revoice = true;
    }
  }
  if (c & kExpress) {
    const int level = tension_level(mod_.load(), param(P::ModDepth));
    if (level != tension_.load()) {
      tension_.store(level);
      version_.fetch_add(1);
      revoice = true;
    }
  }
  if (fresh)
    publish(true);
  else if (revoice && !generating)
    publish(false);
  if ((c & kBend) && !generating) bend_once(bend_gesture_.load());
}

void DeviceCore::bend_once(int direction) {
  const int playing = playing_.load(std::memory_order_relaxed);
  if (direction == 0 || playing < 0) return;  // nothing playing: no "next chord"
  std::vector<Chord> chords;
  {
    std::lock_guard lock(mutex_);
    chords = state_.chords;
  }
  if (chords.empty()) return;
  const auto k = static_cast<std::size_t>(playing + 1) % chords.size();
  const Chord sub = bend_substitute(chords, k, direction, param(P::Loop) >= 0.5f);
  if (sub == chords[k]) return;
  bend_k_ = static_cast<int>(k);
  bend_chord_ = sub;
  publish(false);
  revert_after_.store(serial_, std::memory_order_release);
}

bool DeviceCore::switch_option(int step) {
  std::lock_guard lock(mutex_);
  State& s = state_;
  const int count = static_cast<int>(s.options.size());
  if (count < 2) return false;
  if (s.locked != s.options_locked) {  // made around other locks: make new ones instead
    pending_.fetch_or(kReroll, std::memory_order_release);
    return false;
  }
  const int next = ((s.option + step) % count + count) % count;
  if (next == s.option) return false;
  push_undo();
  s.option = next;
  s.chords = s.options[static_cast<std::size_t>(s.option)];
  for (std::size_t i = 0; i < s.chords.size() && i < s.overrides.size(); ++i)
    if (!s.locked[i]) s.overrides[i] = {};
  version_.fetch_add(1);
  return true;
}

void DeviceCore::lock_current() {
  const int p = playing_.load(std::memory_order_relaxed);
  std::lock_guard lock(mutex_);
  if (p < 0 || p >= static_cast<int>(state_.locked.size())) return;
  state_.locked[static_cast<std::size_t>(p)] = !state_.locked[static_cast<std::size_t>(p)];
  ++edits_;
  version_.fetch_add(1);
}

gen::Request DeviceCore::make_request(const State& s, bool reroll) const {
  gen::Request r;
  r.length = std::clamp(iround(param(P::Chords)), 1, 16);
  const int style = iround(param(P::Style));
  if (style > 0) r.style = static_cast<Style>(style - 1);
  r.complexity = param(P::Complexity);
  r.mode = static_cast<Mode>(std::clamp(iround(param(P::Mode)), 0, 3));
  r.loop = param(P::Loop) >= 0.5f;
  r.surprise = param(P::Surprise) / 100.0;
  r.guidance = param(P::Strength);
  r.seed = s.seed;
  r.timing = iround(param(P::HarmonicRhythm)) >= 2;
  if (const int bars = iround(param(P::Bars)); bars > 0) r.bars = bars;
  r.pace = static_cast<HarmonicRhythm>(std::clamp(2 - iround(param(P::Pace)), 0, 2));
  if (reroll && static_cast<int>(s.chords.size()) == r.length) {
    r.chords = s.chords;
    r.locked = s.locked;
  }
  return r;
}

bool DeviceCore::generate(bool reroll) {
  State s;
  std::uint64_t edits = 0, loads = 0;
  {
    std::lock_guard lock(mutex_);
    s = state_;
    edits = edits_;
    loads = loads_;
    s.seed = mix(next_seed_++ ^ static_cast<std::uint64_t>(
                                    std::chrono::steady_clock::now().time_since_epoch().count()));
  }
  gen::Request req = make_request(s, reroll);
  // The user's taste, refitted when their ratings changed (ADR 0027).
  {
    std::vector<gen::TasteRating> ratings;
    bool refit = false;
    {
      std::lock_guard lock(mutex_);
      if ((refit = taste_dirty_)) ratings = taste_ratings_;
      taste_dirty_ = false;
    }
    if (refit) taste_ = gen::Taste::fit(ratings);
  }
  req.taste = &taste_;
  std::vector<double> reference;
  // The best progression and up to three alternatives (key switches D1 / E1).
  std::vector<std::vector<Chord>> options;
  bool used_fallback = true;
  if (composer_) {
    const auto res = composer_->compose(req);
    if (!res.used_fallback && !res.best.chords.empty()) {
      reference = res.taste_reference;
      options.push_back(res.best.chords);
      for (const auto& a : res.alternatives)
        if (a.chords.size() == res.best.chords.size()) options.push_back(a.chords);
      used_fallback = false;
    }
  }
  if (used_fallback) {
    std::array<bool, 16> lk{};
    for (std::size_t i = 0; i < req.locked.size() && i < lk.size(); ++i) lk[i] = req.locked[i];
    const std::span<const bool> lspan(lk.data(), static_cast<std::size_t>(req.length));
    const std::string style = req.style ? std::string(to_string(*req.style)) : std::string();
    const bool had =
        !req.chords.empty() && std::all_of(req.chords.begin(), req.chords.end(),
                                           [](const Chord& c) { return c.duration().has_value(); });
    for (std::uint64_t k = 0; k < 4; ++k) {  // the progression, then three alternatives
      const std::uint64_t seed = k == 0 ? req.seed : mix(req.seed + k);
      auto chords = fallback_.generate(req.length, req.mode, req.loop, seed, req.chords,
                                       req.chords.empty() ? std::span<const bool>{} : lspan, style,
                                       std::clamp(iround(param(P::Complexity)), 1, 5));
      // Lengths from real notated patterns (ADR 0010): keep existing ones on a re-roll.
      if (had) {
        for (std::size_t i = 0; i < chords.size(); ++i)
          chords[i] = chords[i].with_duration(req.chords[i].duration());
      } else if (req.timing && rhythm_table_) {
        const auto choices = gen::bar_choices(req.length, req.bars, req.pace, req.loop);
        if (auto lens = rhythm_table_->sample(req.length, choices, seed, style))
          for (std::size_t i = 0; i < chords.size(); ++i)
            chords[i] = chords[i].with_duration((*lens)[i]);
      }
      if (std::find(options.begin(), options.end(), chords) == options.end())
        options.push_back(std::move(chords));
    }
    // The taste orders the fallback's options too (stable: no taste, no change).
    std::vector<gen::TasteVec> tf;
    for (const auto& o : options) tf.push_back(gen::taste_features(o, req.mode));
    const auto mean = gen::mean_features(options, req.mode);
    reference.assign(mean.begin(), mean.end());
    const auto terms = taste_.terms(tf);
    std::vector<std::size_t> order(options.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::stable_sort(order.begin(), order.end(),
                     [&](std::size_t a, std::size_t b) { return terms[a] > terms[b]; });
    std::vector<std::vector<Chord>> sorted;
    for (const auto k : order) sorted.push_back(options[k]);
    options = std::move(sorted);
  }
  std::vector<Chord> chords = options.empty() ? std::vector<Chord>{} : options.front();
  if (before_commit_) before_commit_();
  std::lock_guard lock(mutex_);
  // The state changed while generating: a restored set wins outright; an edit (a lock, an
  // override) is kept by generating again on top of it.
  if (loads_ != loads) return false;
  if (edits_ != edits) {
    pending_.fetch_or(reroll ? kReroll : kGenerate, std::memory_order_release);
    return false;
  }
  const bool same_length = state_.chords.size() == chords.size();
  push_undo();
  state_.chords = std::move(chords);
  state_.seed = s.seed;
  state_.fallback = used_fallback;
  if (!reroll || !same_length) {
    state_.locked.assign(state_.chords.size(), false);
    state_.overrides.assign(state_.chords.size(), {});
  } else {  // a re-rolled chord loses its per-chord edits; locked ones keep theirs
    for (std::size_t i = 0; i < state_.chords.size(); ++i)
      if (!state_.locked[i]) state_.overrides[i] = {};
  }
  state_.options = std::move(options);
  state_.taste_reference = std::move(reference);
  state_.options_locked = state_.locked;
  state_.option = 0;
  version_.fetch_add(1);
  return true;
}

void DeviceCore::push_undo() {
  if (state_.chords.empty()) return;
  undo_.push_back(state_);
  if (undo_.size() > 50) undo_.erase(undo_.begin());
  redo_.clear();
}

void DeviceCore::publish(bool restart) {
  State s;
  {
    std::lock_guard lock(mutex_);
    s = state_;
  }
  if (s.chords.empty()) return;
  if (restart) {  // a new progression: a pending bend substitution belonged to the old one
    bend_k_ = -1;
    bend_chord_.reset();
    revert_after_.store(0, std::memory_order_release);
  }
  const int tonic = iround(param(P::Key));
  const auto n = std::min<std::size_t>(s.chords.size(), voicing::kMaxChords);
  // What plays: the chords with this moment's expression (ADR 0022). The state keeps them as
  // written.
  std::vector<Chord> chords(s.chords.begin(), s.chords.begin() + static_cast<std::ptrdiff_t>(n));
  if (bend_chord_ && bend_k_ >= 0 && static_cast<std::size_t>(bend_k_) < n)
    chords[static_cast<std::size_t>(bend_k_)] = *bend_chord_;
  const int tension = tension_.load();
  for (auto& c : chords) c = upgrade(c, tension);
  const std::span<const Chord> cs(chords);
  const std::span<const voicing::ChordOverride> ov(s.overrides.data(), n);
  auto& w = programs_.write_buffer();
  const auto& pattern = patterns_[static_cast<std::size_t>(
      std::clamp(iround(param(P::Pattern)), 0, static_cast<int>(patterns_.size()) - 1))];
  const auto opts = arrange_options(s);
  std::array<voicing::Voicing, voicing::kMaxChords> v{};
  const std::span<voicing::Voicing> vs(v.data(), n);
  voicer_.voice(cs, tonic, voicing_params(), vs, nullptr, ov);
  rhythm::arrange(cs, vs, pattern, opts, w.arrangement);
  {
    std::lock_guard lock(mutex_);
    last_arr_ = w.arrangement;
  }
  arrange_solos(cs, vs, pattern, opts, w);
  // Velocity levels: the same chords voiced wider / brighter for harder playing.
  w.has_levels = iround(param(P::VelocityTarget)) != 0;
  double span = 0, mean = 0;
  int notes = 0;
  for (const auto& x : vs) {
    if (x.count == 0) continue;
    span += x.notes[static_cast<std::size_t>(x.count - 1)] - x.notes[0];
    for (const auto t : x.upper()) mean += t;
    notes += x.count;
  }
  span /= static_cast<double>(n);
  mean = notes ? mean / notes : 64.0;
  if (w.has_levels)
    for (int level = 0; level < kVelocityLevels; ++level) {
      if (level == kNeutralLevel) continue;
      voicer_.voice(cs, tonic, level_params(level, span, mean), vs, nullptr, ov);
      const auto L = static_cast<std::size_t>(level);
      rhythm::arrange(cs, vs, pattern, opts, w.level_seq[L]);
      arrange_solos(cs, vs, pattern, opts, std::span<rhythm::Arrangement>(w.level_solo[L]));
    }
  w.has_any = iround(param(P::PlayMode)) == static_cast<int>(PlayMode::AnyKey);
  if (w.has_any) build_any(s, tonic, pattern, opts, w);
  w.has_follow = false;
  if (iround(param(P::PlayMode)) == static_cast<int>(PlayMode::Follow))
    build_follow(s, tonic, pattern, opts, w);
  w.restart = restart;
  w.serial = ++serial_;
  rhythm_seed_.store(s.seed | 1);
  programs_.publish(restart ? 0 : kTakeAtChange);
  published_.store(w.serial);
}

bool DeviceCore::hear(const Chord& c) {
  std::lock_guard lock(mutex_);
  if (follow_current_ && follow_current_->harmony_equals(c)) return false;
  if (follow_current_ && follow_current_->degree() != c.degree()) {
    any_history_.push_back(*follow_current_);
    if (any_history_.size() > 8) any_history_.erase(any_history_.begin());
    any_heard_ = any_history_;
  }
  follow_current_ = c;
  version_.fetch_add(1);
  return true;
}

void DeviceCore::build_follow(const State& s, int tonic, const rhythm::Pattern& pattern,
                              const rhythm::ArrangeOptions& opts, Program& w) {
  constexpr int kSuggestions = 4;
  const gen::Request r = make_request(s, false);
  std::vector<Chord> history = any_history_;
  std::optional<Chord> current;
  {
    std::lock_guard lock(mutex_);
    current = follow_current_;
  }
  if (current) history.push_back(current->with_duration(std::nullopt));
  std::vector<Chord> next;
  if (composer_) {
    try {
      next = composer_->next_chords(r, history, kSuggestions + 1);
    } catch (const std::exception&) {
      next.clear();
    }
  }
  if (next.empty()) {
    const std::string style = r.style ? std::string(to_string(*r.style)) : std::string();
    next = fallback_.next(r.mode, history, kSuggestions + 1, style,
                          std::clamp(iround(param(P::Complexity)), 1, 5));
  }
  // A suggestion is a change: not the chord already sounding.
  if (current)
    std::erase_if(next, [&](const Chord& c) {
      return c.degree() == current->degree() && c.quality() == current->quality() &&
             c.extensions() == current->extensions();
    });
  if (static_cast<int>(next.size()) > kSuggestions)
    next.erase(next.begin() + kSuggestions, next.end());
  {
    std::lock_guard lock(mutex_);
    if (follow_suggest_ != next) version_.fetch_add(1);
    follow_suggest_ = next;
  }
  w.has_follow = !next.empty();
  if (!w.has_follow) return;
  w.follow_chord = next.front();
  const std::array<Chord, 1> heard = {upgrade(next.front(), tension_.load())};
  std::array<voicing::Voicing, 1> v{};
  const voicing::Voicing* prev = any_prev_ ? &*any_prev_ : nullptr;
  voicer_.voice(heard, tonic, voicing_params(), v, prev);
  std::array<rhythm::Arrangement, 1> one{};
  arrange_solos(heard, v, pattern, opts, std::span<rhythm::Arrangement>(one));
  w.follow = one[0];
  if (!w.has_levels) return;
  const auto& x = v[0];
  const double span = x.count ? x.notes[static_cast<std::size_t>(x.count - 1)] - x.notes[0] : 0;
  double mean = 0;
  for (const auto t : x.upper()) mean += t;
  mean = x.count ? mean / x.count : 64.0;
  for (int level = 0; level < kVelocityLevels; ++level) {
    if (level == kNeutralLevel) continue;
    voicer_.voice(heard, tonic, level_params(level, span, mean), v, prev);
    arrange_solos(heard, v, pattern, opts, std::span<rhythm::Arrangement>(one));
    w.level_follow[static_cast<std::size_t>(level)] = one[0];
  }
}

void DeviceCore::build_any(const State& s, int tonic, const rhythm::Pattern& pattern,
                           const rhythm::ArrangeOptions& opts, Program& w) {
  gen::Request r = make_request(s, false);
  r.seed = mix(s.seed + any_count_);  // surprise samples differently at every press
  std::vector<Chord> table;
  if (composer_) {
    try {
      table = composer_->chords_by_root(r, any_history_);
    } catch (const std::exception&) {
      table.clear();
    }
  }
  if (table.size() != 12) {
    const std::string style = r.style ? std::string(to_string(*r.style)) : std::string();
    table = fallback_.by_root(r.mode, any_history_, style,
                              std::clamp(iround(param(P::Complexity)), 1, 5));
  }
  {
    std::lock_guard lock(mutex_);
    if (any_table_ != table) version_.fetch_add(1);
    any_table_ = table;
  }
  // What sounds: with the mod wheel's tension. The table and the history keep them as written.
  std::vector<Chord> heard = table;
  for (auto& c : heard) c = upgrade(c, tension_.load());
  std::array<voicing::Voicing, 12> v{};
  const voicing::Voicing* prev = any_prev_ ? &*any_prev_ : nullptr;
  auto voice_all = [&](const voicing::Params& p) {
    for (std::size_t d = 0; d < 12; ++d)
      voicer_.voice(std::span<const Chord>(&heard[d], 1), tonic, p,
                    std::span<voicing::Voicing>(&v[d], 1), prev);
  };
  voice_all(voicing_params());
  arrange_solos(heard, v, pattern, opts, std::span<rhythm::Arrangement>(w.any));
  for (std::size_t d = 0; d < 12; ++d) w.any_chord[d] = table[d];
  if (!w.has_levels) return;
  double span = 0, mean = 0;
  int notes = 0;
  for (const auto& x : v) {
    if (x.count == 0) continue;
    span += x.notes[static_cast<std::size_t>(x.count - 1)] - x.notes[0];
    for (const auto t : x.upper()) mean += t;
    notes += x.count;
  }
  span /= 12.0;
  mean = notes ? mean / notes : 64.0;
  for (int level = 0; level < kVelocityLevels; ++level) {
    if (level == kNeutralLevel) continue;
    voice_all(level_params(level, span, mean));
    arrange_solos(heard, v, pattern, opts,
                  std::span<rhythm::Arrangement>(w.level_any[static_cast<std::size_t>(level)]));
  }
}

voicing::Params DeviceCore::level_params(int level, double span, double mean) const {
  voicing::Params v = voicing_params();
  const int step = level - kNeutralLevel;  // -2 .. +2
  const auto L = static_cast<std::size_t>(level);
  if (iround(param(P::VelocityTarget)) == 1) {
    // Spread: the neutral voicings' span -10 / -5 / +6 / +12 semitones (closed when soft,
    // opened when hard), pulled firmly enough to win over voice leading (ADR 0022).
    static constexpr std::array<double, kVelocityLevels> kDelta = {-10, -5, 0, 6, 12};
    static constexpr std::array<double, kVelocityLevels> kWeight = {3, 2, 0, 2, 3};
    v.spread = (span + kDelta[L] - 10.0) / 20.0;  // the cost's target span is 10 + 20 * spread
    v.span_weight = kWeight[L];
    const auto bit = [](voicing::Style st) {
      return static_cast<std::uint16_t>(1u << static_cast<unsigned>(st));
    };
    v.extra_styles =
        step < 0
            ? bit(voicing::Style::Close)
            : static_cast<std::uint16_t>(bit(voicing::Style::Open) | bit(voicing::Style::Spread));
  } else {
    // Brightness: the upper voices' mean pitch -7 / -4 / +4 / +7 semitones from neutral.
    static constexpr std::array<int, kVelocityLevels> kShift = {-7, -4, 0, 4, 7};
    v.register_center = static_cast<int>(std::lround(mean)) + kShift[L];
    v.register_weight = 1.0;
    v.range_low += kShift[L];
    v.range_high += kShift[L];
  }
  return v;
}

// ---- Main thread --------------------------------------------------------------------------

namespace {
ChordView view(const Chord& c, const Key& key) {
  return {c, chord_symbol(c, key), roman_numeral(c, key), false, {}};
}
}  // namespace

Snapshot DeviceCore::snapshot() const {
  Snapshot snap;
  std::lock_guard lock(mutex_);
  const int heard = heard_tonic_.load(std::memory_order_relaxed);
  const int tonic = heard >= 0 ? heard : iround(param(P::Key));
  const Key key{tonic, static_cast<Mode>(std::clamp(iround(param(P::Mode)), 0, 3))};
  for (std::size_t i = 0; i < state_.chords.size(); ++i)
    snap.chords.push_back(
        {state_.chords[i], chord_symbol(state_.chords[i], key),
         roman_numeral(state_.chords[i], key), i < state_.locked.size() && state_.locked[i],
         i < state_.overrides.size() ? state_.overrides[i] : voicing::ChordOverride{}});
  snap.seed = state_.seed;
  snap.serial = published_.load();
  snap.fallback = state_.fallback;
  snap.model_loaded = composer_ != nullptr;
  snap.model_version = model_version_;
  snap.sounding_tonic = tonic;
  snap.transposed = heard >= 0 && heard != iround(param(P::Key));
  snap.version = version_.load();
  snap.playing = playing_.load(std::memory_order_relaxed);
  snap.options = static_cast<int>(state_.options.size());
  snap.option = state_.option;
  snap.tension = tension_.load(std::memory_order_relaxed);
  const Key written{iround(param(P::Key)), key.mode};
  if (any_last_) snap.any_chord = chord_symbol(*any_last_, written);
  if (iround(param(P::PlayMode)) == static_cast<int>(PlayMode::AnyKey))
    for (const auto& c : any_table_) snap.any_table.push_back(view(c, written));
  for (const auto& c : any_heard_) snap.heard.push_back(view(c, written));
  if (iround(param(P::PlayMode)) == static_cast<int>(PlayMode::Follow)) {
    if (follow_current_) {
      snap.follow_current = view(*follow_current_, written);
      snap.follow_chord = snap.follow_current->symbol;
    }
    for (const auto& c : follow_suggest_) snap.suggestions.push_back(view(c, written));
  }
  snap.can_undo = !undo_.empty();
  snap.can_redo = !redo_.empty();
  snap.ratings = std::max(ratings_, 0);
  for (auto it = favourites_.rbegin(); it != favourites_.rend(); ++it) {
    std::string name;
    for (const auto& c : *it) name += (name.empty() ? "" : " ") + chord_symbol(c, key);
    snap.favourites.push_back(name);
  }
  {
    double evidence = 0;  // as Taste::confidence, from the ratings (the fit is the worker's)
    for (const auto& r : taste_ratings_)
      evidence += r.rating >= 2 ? 2.0 : r.rating != 0 ? 1.0 : 0.0;
    snap.taste = evidence / (evidence + gen::Taste::kPrior);
  }
  return snap;
}

bool DeviceCore::rate(int rating) {
  nlohmann::json line;
  {
    std::lock_guard lock(mutex_);
    if (ratings_path_.empty() || state_.chords.empty()) return false;
    const Key key{iround(param(P::Key)),
                  static_cast<Mode>(std::clamp(iround(param(P::Mode)), 0, 3))};
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    line["time"] = std::chrono::duration_cast<std::chrono::seconds>(now).count();
    line["source"] = "device";
    line["rating"] = rating;
    line["label"] = rating == 2 ? "keep" : rating > 0 ? "up" : "down";
    line["chords"] = nlohmann::json::array();
    line["symbols"] = nlohmann::json::array();
    for (const auto& c : state_.chords) {
      line["chords"].push_back(chord_to_json(c));
      line["symbols"].push_back(chord_symbol(c, key));
    }
    line["locked"] = state_.locked;
    if (!state_.taste_reference.empty()) {
      auto& ref = line["taste_reference"] = nlohmann::json::array();
      for (const double v : state_.taste_reference) ref.push_back(std::round(v * 1e5) / 1e5);
    }
    line["seed"] = state_.seed;
    line["option"] = state_.option;
    line["fallback"] = state_.fallback;
    line["model"] = model_version_;
    for (int i = 0; i < kNumParams; ++i)
      line["params"][std::string(kParams[static_cast<std::size_t>(i)].id)] =
          params_[static_cast<std::size_t>(i)].load();
  }
  std::filesystem::create_directories(ratings_path_.parent_path());
  std::ofstream f(ratings_path_, std::ios::app);
  if (!f) return false;
  f << line.dump() << '\n';
  if (!f) return false;
  std::lock_guard lock(mutex_);
  gen::TasteRating r;
  r.chords = state_.chords;
  r.mode = static_cast<Mode>(std::clamp(iround(param(P::Mode)), 0, 3));
  r.rating = rating;
  if (line.contains("taste_reference"))
    r.reference = line["taste_reference"].get<std::vector<double>>();
  taste_ratings_.push_back(std::move(r));
  taste_dirty_ = true;
  if (rating == 2) keep_favourite(state_.chords);
  ratings_ = static_cast<int>(taste_ratings_.size());
  version_.fetch_add(1);
  return true;
}

std::vector<ClipNote> DeviceCore::clip_notes(double& length) const {
  rhythm::Arrangement arr;
  {
    std::lock_guard lock(mutex_);
    arr = last_arr_;
  }
  length = arr.loop_length;
  std::vector<ClipNote> notes;
  if (arr.n == 0 || length <= 0) return notes;
  rhythm::Performer perf;
  std::vector<rhythm::Event> ev(16384);
  const int k = perf.render(arr, perform_params(), 0.0, length, ev);
  ev.resize(static_cast<std::size_t>(std::max(k, 0)));
  // At one moment, endings come before strikes: a chord's note-off and the next chord's
  // note-on of the same pitch on the same beat are two notes, not one cut short. "One moment"
  // is a millionth of a beat: the two are computed differently and differ by rounding (at
  // gate 100%, the last chord's offs wrap to the loop start with the first chord's ons).
  auto moment = [](double ppq) { return std::llround(ppq * 1e6); };
  std::stable_sort(ev.begin(), ev.end(), [&](const rhythm::Event& a, const rhythm::Event& b) {
    const bool a_on = a.type == rhythm::EventType::NoteOn && a.data2 > 0;
    const bool b_on = b.type == rhythm::EventType::NoteOn && b.data2 > 0;
    const auto ta = moment(a.ppq), tb = moment(b.ppq);
    return ta != tb ? ta < tb : (!a_on && b_on);
  });
  // Pair each note-on with its note-off; a note still sounding at the loop end ends there.
  std::array<std::array<int, 128>, 16> open{};
  for (auto& ch : open) ch.fill(-1);
  for (const auto& e : ev) {
    if (e.type != rhythm::EventType::NoteOn && e.type != rhythm::EventType::NoteOff) continue;
    auto& o = open[e.channel & 15][e.data1 & 127];
    if (o >= 0) {  // an off, or a re-strike, ends the note sounding
      auto& n = notes[static_cast<std::size_t>(o)];
      n.duration = std::max(1e-3, e.ppq - n.start);
      o = -1;
    }
    if (e.type == rhythm::EventType::NoteOn && e.data2 > 0) {
      o = static_cast<int>(notes.size());
      notes.push_back({e.channel & 15, e.data1, e.ppq, length - e.ppq, e.data2});
    }
  }
  return notes;
}

void DeviceCore::write_midi(const std::filesystem::path& path, double tempo) const {
  double length = 0;
  const auto notes = clip_notes(length);
  constexpr int kPpq = 480;
  struct Ev {
    long tick;
    int order;  // offs before ons at the same tick
    std::uint8_t status, d1, d2;
  };
  std::vector<Ev> ev;
  auto tick = [](double beats) { return std::lround(beats * kPpq); };
  for (const auto& n : notes) {
    const auto ch = static_cast<std::uint8_t>(n.channel & 15);
    ev.push_back({tick(n.start), 1, static_cast<std::uint8_t>(0x90 | ch),
                  static_cast<std::uint8_t>(n.pitch), static_cast<std::uint8_t>(n.velocity)});
    ev.push_back({std::max(tick(n.start) + 1, tick(n.start + n.duration)), 0,
                  static_cast<std::uint8_t>(0x80 | ch), static_cast<std::uint8_t>(n.pitch), 0});
  }
  std::stable_sort(ev.begin(), ev.end(), [](const Ev& a, const Ev& b) {
    return a.tick != b.tick ? a.tick < b.tick : a.order < b.order;
  });
  std::vector<std::uint8_t> track;
  auto varlen = [&](long v) {
    std::uint8_t buf[5];
    int n = 0;
    buf[n++] = static_cast<std::uint8_t>(v & 0x7F);
    while ((v >>= 7) > 0) buf[n++] = static_cast<std::uint8_t>((v & 0x7F) | 0x80);
    while (n > 0) track.push_back(buf[--n]);
  };
  const auto us = static_cast<std::uint32_t>(std::lround(60e6 / std::max(tempo, 1.0)));
  varlen(0);  // tempo
  for (const std::uint8_t b : {std::uint8_t{0xFF}, std::uint8_t{0x51}, std::uint8_t{3},
                               static_cast<std::uint8_t>(us >> 16),
                               static_cast<std::uint8_t>(us >> 8), static_cast<std::uint8_t>(us)})
    track.push_back(b);
  long last = 0;
  for (const auto& e : ev) {
    varlen(e.tick - last);
    last = e.tick;
    track.insert(track.end(), {e.status, e.d1, e.d2});
  }
  varlen(std::max(0L, tick(length) - last));  // the clip ends at the loop's end
  track.insert(track.end(), {std::uint8_t{0xFF}, std::uint8_t{0x2F}, std::uint8_t{0}});
  std::ofstream f(path, std::ios::binary);
  if (!f) throw std::runtime_error("cannot write " + path.string());
  auto be = [&](std::uint32_t v, int bytes) {
    for (int i = bytes - 1; i >= 0; --i) f.put(static_cast<char>((v >> (8 * i)) & 0xFF));
  };
  f.write("MThd", 4);
  be(6, 4);
  be(0, 2);  // format 0
  be(1, 2);  // one track
  be(kPpq, 2);
  f.write("MTrk", 4);
  be(static_cast<std::uint32_t>(track.size()), 4);
  f.write(reinterpret_cast<const char*>(track.data()), static_cast<std::streamsize>(track.size()));
  if (!f) throw std::runtime_error("cannot write " + path.string());
}

void DeviceCore::select_option(int index) {
  option_target_.store(index);
  request(kSelectOption);
}

void DeviceCore::audition(int index, bool down) {
  if (down)
    audition_.store(index, std::memory_order_relaxed);
  else  // only the chord that went down comes up (a fast click elsewhere is not cut)
    audition_.compare_exchange_strong(index, -1, std::memory_order_relaxed);
}

void DeviceCore::set_lock(int index, bool locked) {
  std::lock_guard lock(mutex_);
  if (index >= 0 && index < static_cast<int>(state_.locked.size())) {
    state_.locked[static_cast<std::size_t>(index)] = locked;
    ++edits_;
    version_.fetch_add(1);
  }
}

void DeviceCore::set_override(int index, voicing::ChordOverride o) {
  {
    std::lock_guard lock(mutex_);
    if (index < 0 || index >= static_cast<int>(state_.overrides.size())) return;
    state_.overrides[static_cast<std::size_t>(index)] = o;
    ++edits_;
    version_.fetch_add(1);
  }
  request(kRevoice);
}

void DeviceCore::set_length(int index, int sixteenths) {
  {
    std::lock_guard lock(mutex_);
    if (index < 0 || index >= static_cast<int>(state_.chords.size())) return;
    auto& chords = state_.chords;
    // Lengths only make sense on every chord: give untimed chords a bar first.
    for (auto& c : chords)
      if (!c.duration()) c = c.with_duration(16);
    chords[static_cast<std::size_t>(index)] =
        chords[static_cast<std::size_t>(index)].with_duration(std::clamp(sixteenths, 1, 64));
    ++edits_;
    version_.fetch_add(1);
  }
  params_[static_cast<std::size_t>(P::HarmonicRhythm)].store(3);  // custom
  request(kRevoice);
}

std::string DeviceCore::save() const {
  nlohmann::json j;
  j["format"] = "chordgen-device";
  j["version"] = 1;
  {
    std::lock_guard lock(mutex_);
    j["seed"] = state_.seed;
    j["fallback"] = state_.fallback;
    auto& cs = j["chords"] = nlohmann::json::array();
    for (std::size_t i = 0; i < state_.chords.size(); ++i) {
      cs.push_back({{"chord", chord_to_json(state_.chords[i])},
                    {"locked", static_cast<bool>(state_.locked[i])},
                    {"bass", static_cast<int>(state_.overrides[i].bass)},
                    {"shift", static_cast<int>(state_.overrides[i].shift)}});
    }
  }
  {
    std::lock_guard lock(mutex_);
    auto& os = j["options"] = nlohmann::json::array();
    for (const auto& o : state_.options) {
      auto& one = os.emplace_back(nlohmann::json::array());
      for (const auto& c : o) one.push_back(chord_to_json(c));
    }
    j["option"] = state_.option;
  }
  j["model_version"] = model_version_;
  auto& ps = j["params"] = nlohmann::json::object();
  for (int i = 0; i < kNumParams; ++i)
    ps[std::string(kParams[static_cast<std::size_t>(i)].id)] =
        params_[static_cast<std::size_t>(i)].load();
  return j.dump();
}

void DeviceCore::load(const std::string& text) {
  const auto j = nlohmann::json::parse(text);
  if (j.value("format", "") != "chordgen-device") throw std::runtime_error("not a device state");
  State s;
  s.seed = j.value("seed", std::uint64_t{0});
  s.fallback = j.value("fallback", false);
  for (const auto& c : j.at("chords")) {
    s.chords.push_back(chord_from_json(c.at("chord")));
    s.locked.push_back(c.value("locked", false));
    voicing::ChordOverride o;
    o.bass = static_cast<voicing::BassChoice>(std::clamp(c.value("bass", -1), -1, 3));
    o.shift = static_cast<std::int8_t>(std::clamp(c.value("shift", 0), -8, 8));
    s.overrides.push_back(o);
  }
  if (s.chords.size() > voicing::kMaxChords) throw std::runtime_error("too many chords");
  // Alternatives (older states have none): only ones of the progression's length.
  if (j.contains("options"))
    for (const auto& o : j.at("options")) {
      std::vector<Chord> one;
      for (const auto& c : o) one.push_back(chord_from_json(c));
      if (one.size() == s.chords.size()) s.options.push_back(std::move(one));
    }
  if (s.options.empty()) s.options.push_back(s.chords);
  s.option = std::clamp(j.value("option", 0), 0, static_cast<int>(s.options.size()) - 1);
  if (s.options[static_cast<std::size_t>(s.option)] != s.chords) {  // keep them consistent
    s.options.assign(1, s.chords);
    s.option = 0;
  }
  s.options_locked = s.locked;
  // Parameters by stable ID; unknown IDs (a newer device) are ignored, missing ones keep
  // their current value.
  if (j.contains("params"))
    for (int i = 0; i < kNumParams; ++i) {
      const std::string id(kParams[static_cast<std::size_t>(i)].id);
      if (j["params"].contains(id)) set_param(static_cast<P>(i), j["params"][id].get<float>());
    }
  {
    std::lock_guard lock(mutex_);
    state_ = std::move(s);
    ++loads_;
    undo_.clear();
    redo_.clear();
    version_.fetch_add(1);
  }
  request(kRestore);  // published by the worker as a new progression
}

std::filesystem::path DeviceCore::reset_taste() {
  std::lock_guard lock(mutex_);
  std::filesystem::path archived;
  if (!ratings_path_.empty() && std::filesystem::exists(ratings_path_)) {
    char stamp[32];
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &local);
    archived = ratings_path_.parent_path() / ("ratings-" + std::string(stamp) + ".jsonl");
    for (int k = 2; std::filesystem::exists(archived); ++k)  // two resets in one second
      archived = ratings_path_.parent_path() /
                 ("ratings-" + std::string(stamp) + "-" + std::to_string(k) + ".jsonl");
    std::filesystem::rename(ratings_path_, archived);
  }
  taste_ratings_.clear();
  taste_dirty_ = true;
  ratings_ = 0;
  version_.fetch_add(1);
  return archived;
}

void DeviceCore::recall_favourite(int index) {
  favourite_target_.store(index);
  request(kFavourite);
}

void DeviceCore::keep_favourite(const std::vector<Chord>& chords) {
  if (favourites_path_.empty() || chords.empty()) return;
  if (std::find(favourites_.begin(), favourites_.end(), chords) != favourites_.end()) return;
  favourites_.push_back(chords);
  nlohmann::json line;
  line["chords"] = nlohmann::json::array();
  for (const auto& c : chords) line["chords"].push_back(chord_to_json(c));
  std::filesystem::create_directories(favourites_path_.parent_path());
  std::ofstream(favourites_path_, std::ios::app) << line.dump() << '\n';
  version_.fetch_add(1);
}

void DeviceCore::write_favourites() {
  const auto tmp = favourites_path_.string() + ".tmp";
  {
    std::ofstream f(tmp, std::ios::trunc);
    for (const auto& chords : favourites_) {
      nlohmann::json line;
      line["chords"] = nlohmann::json::array();
      for (const auto& c : chords) line["chords"].push_back(chord_to_json(c));
      f << line.dump() << '\n';
    }
    if (!f) throw std::runtime_error("cannot write " + tmp);
  }
  std::filesystem::rename(tmp, favourites_path_);  // whole or not at all
}

bool DeviceCore::remove_favourite(int index) {
  std::lock_guard lock(mutex_);
  const int n = static_cast<int>(favourites_.size());
  if (index < 0 || index >= n || favourites_path_.empty()) return false;
  favourites_.erase(favourites_.begin() + (n - 1 - index));
  write_favourites();
  version_.fetch_add(1);
  return true;
}

}  // namespace chordgen::device
