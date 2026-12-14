#include "rhythm/rhythm.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>
#include <tuple>

#include "voicing/tones.hpp"

namespace chordgen::rhythm {
namespace {

// ---- counter-based randomness: same inputs, same numbers, on any thread or platform ----

constexpr std::uint64_t mix(std::uint64_t x) {  // splitmix64 finaliser
  x += 0x9E3779B97F4A7C15ull;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
  return x ^ (x >> 31);
}

enum Salt : std::uint64_t {
  kProb = 1,
  kDrop,
  kMove,
  kMoveDir,
  kGhost,
  kInversion,
  kInversionSlot,
  kTurnaround,
  kSync,
  kSyncLen,
  kSyncBeat,
  kHumTime,
  kHumVel,
  kStrum,
  kArp,
  kSyncVary,  // appended: earlier salts keep their values (and outputs)
};

// Groove templates, by Metric (downbeat, beat, 8th offbeat, 16th). Downbeats never move
// early: playback often starts there. Values in the range players' micro-timing is measured
// in (5-20 ms); tuned by ear through the listening pack, ADR 0012.
constexpr std::array<std::array<FeelOffset, 4>, 4> kFeel = {{
    {{{0, 0}, {0, 0}, {0, 0}, {0, 0}}},      // Straight
    {{{4, 0}, {8, 0}, {14, -4}, {12, -6}}},  // Laid back: behind, offbeats soft
    {{{0, 2}, {-5, 2}, {-8, 2}, {-6, -2}}},  // On top: ahead, driving
    {{{0, 2}, {6, 0}, {10, -3}, {-2, -8}}},  // Pocket: late 8ths, crisp light 16ths
}};

}  // namespace

FeelOffset feel_offset(Feel f, Metric m) {
  return kFeel[static_cast<std::size_t>(f)][static_cast<std::size_t>(m)];
}

namespace {

double u01(std::uint64_t seed, std::int64_t loop, std::int64_t a, std::uint64_t salt,
           std::int64_t b = 0) {
  std::uint64_t h = mix(seed ^ 0xA5A5A5A5u);
  h = mix(h ^ static_cast<std::uint64_t>(loop) * 0xD6E8FEB86659FD93ull);
  h = mix(h ^ static_cast<std::uint64_t>(a) * 0x9E3779B97F4A7C15ull);
  h = mix(h ^ static_cast<std::uint64_t>(b) * 0xC2B2AE3D27D4EB4Full);
  h = mix(h ^ salt);
  return static_cast<double>(h >> 11) * 0x1.0p-53;
}

double gauss(std::uint64_t seed, std::int64_t loop, std::int64_t a, std::uint64_t salt,
             std::int64_t b) {
  const double u1 = std::max(u01(seed, loop, a, salt, b), 1e-12);
  const double u2 = u01(seed, loop, a, salt + 1000, b);
  return std::sqrt(-2.0 * std::log(u1)) * std::cos(2.0 * std::numbers::pi * u2);
}

int clamp_vel(double v) {
  return std::clamp(static_cast<int>(std::lround(v)), 1, 127);
}

double dynamics(Dynamics d, double x) {
  switch (d) {
    case Dynamics::Flat: return 1.0;
    case Dynamics::Build: return 0.8 + 0.35 * x;
    case Dynamics::Swell: return 0.85 + 0.3 * std::sin(std::numbers::pi * x);
    case Dynamics::Fade: return 1.15 - 0.35 * x;
  }
  return 1.0;
}

bool has_bass(Voices v) {
  return v == Voices::All || v == Voices::Bass;
}
bool has_upper(Voices v) {
  return v != Voices::Bass;
}

// The voices two simultaneous hits strike together, if one hit can express them.
// (Upper and NoBass both mean every upper voice; Top is the top voice only.)
std::optional<Voices> voice_union(Voices a, Voices b) {
  auto upper = [](Voices v) { return v == Voices::Upper || v == Voices::NoBass; };
  if (a == b) return a;
  if (a == Voices::All || b == Voices::All) return Voices::All;
  if ((a == Voices::Bass && upper(b)) || (b == Voices::Bass && upper(a))) return Voices::All;
  if (upper(a) && (upper(b) || b == Voices::Top)) return a;
  if (upper(b) && a == Voices::Top) return b;
  return std::nullopt;  // bass + top only: keep two hits
}

std::uint64_t params_hash(const PerformParams& p) {
  std::uint64_t h = 1469598103934665603ull;
  auto add = [&](double x) { h = mix(h ^ static_cast<std::uint64_t>(std::llround(x * 1e6))); };
  add(p.swing);
  add(p.swing_grid);
  add(p.syncopation);
  add(p.velocity);
  add(p.accent_depth);
  add(static_cast<double>(p.feel));
  add(p.feel_amount);
  add(static_cast<int>(p.dynamics));
  add(p.density);
  add(p.variation);
  add(static_cast<int>(p.bass_mode));
  add(static_cast<double>(p.seed & 0xFFFFFFFF));
  add(static_cast<double>(p.seed >> 32));
  add(static_cast<int>(p.strum_dir));
  return h;
}

}  // namespace

std::string_view to_string(PatternKind k) noexcept {
  switch (k) {
    case PatternKind::Hits: return "hits";
    case PatternKind::Sustain: return "sustain";
    case PatternKind::Arp: return "arp";
  }
  return "hits";
}

// ------------------------------------------------------------------------------------------
// Arrangement

void arrange(std::span<const Chord> chords, std::span<const voicing::Voicing> voicings,
             const Pattern& pattern, const ArrangeOptions& opt, Arrangement& out,
             const voicing::Voicing* turnaround, const Chord* turnaround_chord) {
  out = Arrangement{};
  out.pattern = pattern;
  out.tonic = opt.tonic;
  out.loop = opt.loop;
  out.bar_length = opt.meter_num * 4.0 / std::max(1, opt.meter_den);
  out.beats_per_bar = opt.meter_num;
  const int n = static_cast<int>(std::min({chords.size(), voicings.size(), std::size_t{16}}));
  out.n = n;
  if (n == 0) return;
  std::array<double, 16> len{};
  const double bars = opt.bars > 0 ? opt.bars : n;
  bool model_ok = opt.harmonic_rhythm == HarmonicRhythm::Model;
  for (int i = 0; i < n && model_ok; ++i)
    model_ok = chords[static_cast<std::size_t>(i)].duration().has_value();
  for (int i = 0; i < n; ++i) {
    const auto ui = static_cast<std::size_t>(i);
    switch (opt.harmonic_rhythm) {
      case HarmonicRhythm::Model:
        if (model_ok) {
          len[ui] = *chords[ui].duration() / 4.0;
          break;
        }
        [[fallthrough]];
      case HarmonicRhythm::Even: len[ui] = bars * out.bar_length / n; break;
      case HarmonicRhythm::LongShort: len[ui] = (i % 2 == 0) ? 2.0 : 1.0; break;
      case HarmonicRhythm::Custom:
        len[ui] = opt.custom_beats[ui] > 0 ? opt.custom_beats[ui] : out.bar_length;
        break;
    }
  }
  if (opt.harmonic_rhythm == HarmonicRhythm::LongShort) {
    double total = 0;
    for (int i = 0; i < n; ++i) total += len[static_cast<std::size_t>(i)];
    for (int i = 0; i < n; ++i) len[static_cast<std::size_t>(i)] *= bars * out.bar_length / total;
  }
  double t = 0;
  for (int i = 0; i < n; ++i) {
    const auto ui = static_cast<std::size_t>(i);
    Slot& s = out.slots[ui];
    s.start = t;
    s.length = len[ui];
    s.voicing = voicings[ui];
    // Another inversion: the lowest upper voice an octave up (or the top one down).
    s.alternate = s.voicing;
    if (s.alternate.count >= 3) {
      auto& nts = s.alternate.notes;
      if (nts[0] + 12 <= 84)
        nts[0] = static_cast<std::int8_t>(nts[0] + 12);
      else
        nts[static_cast<std::size_t>(s.alternate.count - 1)] =
            static_cast<std::int8_t>(nts[static_cast<std::size_t>(s.alternate.count - 1)] - 12);
      std::sort(nts.begin(), nts.begin() + s.alternate.count);
    }
    // Alternating bass: the bass note and the chord's fifth (its root when the fifth is
    // already in the bass). Measured from the root, so inversions and slash chords work.
    const int b = s.voicing.bass;
    s.fifth = -1;
    if (b >= 0) {
      const int above_root = ((b - opt.tonic - chords[ui].degree()) % 12 + 12) % 12;
      const int partner = b - above_root + (above_root == 7 ? 0 : 7);  // fifth or root
      int best = -1;
      for (int x = partner - 24; x <= partner + 24; x += 12)
        if (x != b && x >= opt.bass_low && x <= opt.bass_high &&
            (best < 0 || std::abs(x - b) < std::abs(best - b)))
          best = x;
      s.fifth =
          static_cast<std::int8_t>(best >= 0 ? best : (b + 7 <= opt.bass_high ? b + 7 : b - 5));
    }
    t += len[ui];
  }
  out.loop_length = t;
  // Walking bass: root on beat 1, chord tones in between, a chromatic approach on the last beat.
  for (int i = 0; i < n; ++i) {
    const auto ui = static_cast<std::size_t>(i);
    Slot& s = out.slots[ui];
    const int beats = std::clamp(static_cast<int>(std::lround(s.length)), 1, 16);
    s.n_walk = beats;
    const int b = s.voicing.bass;
    const int next_bass = out.slots[static_cast<std::size_t>((i + 1) % n)].voicing.bass;
    const auto tones = voicing::chord_tones(chords[ui]);
    int prev = b;
    for (int k = 0; k < beats; ++k) {
      int note = b;
      if (k > 0 && k == beats - 1 && beats > 1) {
        note = next_bass + ((next_bass >= prev) ? -1 : 1);  // approach from the nearer side
      } else if (k > 0) {
        int best = b, best_d = 1 << 20;
        const int root = b - ((b - opt.tonic - chords[ui].degree()) % 12 + 12) % 12;
        for (int ti = 0; ti < tones.count; ++ti) {
          const int pc = tones.tones[static_cast<std::size_t>(ti)].interval % 12;
          for (int oct = -12; oct <= 12; oct += 12) {
            const int cand = root + pc + oct;
            if (cand < opt.bass_low || cand > opt.bass_high || cand == prev) continue;
            const int d = std::abs(cand - prev) + (k % 2 == 1 ? 0 : 1);
            if (d < best_d) best = cand, best_d = d;
          }
        }
        note = best;
      }
      s.walk[static_cast<std::size_t>(k)] = static_cast<std::int8_t>(std::clamp(note, 0, 127));
      prev = note;
    }
  }
  if (turnaround && turnaround_chord && opt.loop && out.loop_length >= 4.0) {
    Slot& s = out.slots[static_cast<std::size_t>(n)];
    s.start = out.loop_length - 2.0;
    s.length = 2.0;
    s.voicing = *turnaround;
    s.alternate = *turnaround;
    s.fifth = static_cast<std::int8_t>(turnaround->bass + 7);
    s.n_walk = 2;
    s.walk[0] = turnaround->bass;
    s.walk[1] = turnaround->bass;
    out.has_turnaround = true;
  }
}

// ------------------------------------------------------------------------------------------
// Hits

int Performer::build(const Arrangement& arr, const PerformParams& p, std::int64_t loop,
                     std::span<Hit> out) const {
  const Pattern& pat = arr.pattern;
  const int n = arr.n;
  if (n == 0 || arr.loop_length <= 0) return 0;
  const double step = arr.bar_length / std::max(1, pat.steps_per_bar);
  const int steps_per_beat = std::max(1, pat.steps_per_bar / std::max(1, arr.beats_per_bar));
  const int pattern_steps = pat.steps_per_bar * std::max(1, pat.bars);
  const int total_steps = static_cast<int>(std::lround(arr.loop_length / step));
  const std::uint64_t seed = p.seed;
  const double v = std::clamp(p.variation, 0.0, 1.0);
  const double grid = ((p.swing_grid ? p.swing_grid : pat.swing_grid) == 16) ? 0.25 : 0.5;
  int count = 0;
  auto push_hit = [&](const Hit& h) {
    if (count < static_cast<int>(out.size())) out[static_cast<std::size_t>(count++)] = h;
  };

  // Push (syncopation): each chord change may be anticipated, 85 % of the time by an 8th,
  // else a 16th (Hooktheory transcriptions: 16.5 % of pop changes are pushed, 83 % of those
  // by an 8th; ADR 0011). Players repeat their pushes, so the decision belongs to the chord,
  // not the pass: it is the same every loop, except that Variation lets a pass re-decide.
  // Index n is the change back to the first chord at the end of the loop (none for a single
  // chord: there is no change to anticipate).
  // A change the pattern already anticipates (a `push` step within the half beat before it)
  // is not pushed again by Push: that struck the chord twice in a row (ADR 0011).
  auto pattern_pushes = [&](int k) {
    if (pat.kind != PatternKind::Hits) return false;
    const double start = k < n ? arr.slots[static_cast<std::size_t>(k)].start : arr.loop_length;
    const double plen = pattern_steps * step;
    for (int i = 0; i < pat.n_steps; ++i) {
      const Step& d = pat.steps[static_cast<std::size_t>(i)];
      if (!d.push) continue;
      const double pos = (d.step + d.nudge) * step;
      for (double m = std::floor(start / plen) - 1; m <= std::floor(start / plen); m += 1) {
        const double t = m * plen + pos;
        if (t >= start - 0.5 - 1e-9 && t < start - 1e-9) return true;
      }
    }
    return false;
  };
  auto push_at = [&](int k, std::int64_t pass_index) {
    if (k == n && (!arr.loop || n == 1)) return 0.0;
    if (pattern_pushes(k)) return 0.0;
    const std::int64_t pass = u01(seed, pass_index, k, kSyncVary) < v * 0.5 ? pass_index : 0;
    if (u01(seed, pass, k, kSync) >= p.syncopation) return 0.0;
    return u01(seed, pass, k, kSyncLen) < 0.85 ? 0.5 : 0.25;
  };
  std::array<double, kMaxSlots + 1> antic{};
  for (int k = 1; k <= n; ++k) antic[static_cast<std::size_t>(k)] = push_at(k, loop);
  auto eff_start = [&](int k) {
    const double s = k < n ? arr.slots[static_cast<std::size_t>(k)].start : arr.loop_length;
    return s - antic[static_cast<std::size_t>(k)];
  };
  auto turn_at = [&](std::int64_t pass_index) {
    return arr.has_turnaround && arr.loop && v > 0.6 && u01(seed, pass_index, -2, kTurnaround) < v;
  };
  const bool turn = turn_at(loop);
  // The previous pass pushed its last change (back to chord 0): that hit is tied over this
  // pass's first downbeat instead of the chord being struck twice.
  const double tied_in = loop > 0 && !turn_at(loop - 1) ? push_at(n, loop - 1) : 0.0;
  const int alt_slot = (u01(seed, loop, -1, kInversion) < v * 0.5)
                           ? static_cast<int>(u01(seed, loop, -1, kInversionSlot) * n)
                           : -1;
  // Which chord sounds at time t (PPQ within the loop), after anticipations.
  auto slot_at = [&](double t) -> int {
    if (turn && t >= arr.loop_length - 2.0 - 1e-9 && t < eff_start(n) - 1e-9) return n;
    if (t >= eff_start(n) - 1e-9) return 0;  // the next loop's first chord, anticipated
    int k = 0;
    for (int i = 0; i < n; ++i)
      if (t >= eff_start(i) - 1e-9) k = i;
    return k;
  };
  auto metric_of = [&](double t) {
    const double pos = std::fmod(t, arr.bar_length);
    if (pos < 1e-6 || arr.bar_length - pos < 1e-6) return Metric::Downbeat;
    const double f = t - std::floor(t + 1e-6);
    if (f < 1e-6 || 1.0 - f < 1e-6) return Metric::Beat;
    if (std::abs(f - 0.5) < 1e-6) return Metric::Eighth;
    return Metric::Sixteenth;
  };
  auto make = [&](double t, double length, double vel, Voices voices, bool accent, int k,
                  StrumDir dir) {
    Hit h;
    h.t = t;
    h.metric = metric_of(t);
    h.length = length;
    h.vel = static_cast<float>(vel);
    h.voices = voices;
    h.accent = accent;
    h.slot = static_cast<std::int8_t>(k);
    h.alternate = k == alt_slot;
    h.arp = pat.kind == PatternKind::Arp;
    h.dir = dir;
    return h;
  };
  const StrumDir pattern_dir = p.strum_dir == StrumDir::Pattern ? pat.strum : p.strum_dir;

  if (pat.kind == PatternKind::Sustain) {
    const Step& d = pat.steps[0];
    for (int k = 0; k < n; ++k) {
      if (k == 0 && tied_in > 0) continue;  // still sounding from the previous pass
      const double st = eff_start(k);
      const double end = (k + 1 < n) ? eff_start(k + 1) : eff_start(n);
      push_hit(make(std::max(0.0, st), std::max(end - st, 0.05), d.vel, Voices::All, d.accent, k,
                    pattern_dir));
    }
    if (antic[static_cast<std::size_t>(n)] > 0 && !turn) {
      // Chord 0 comes in early and rings through the next pass's first chord.
      const double st = eff_start(n);
      const double next_end = arr.slots[1].start - push_at(1, loop + 1);
      push_hit(
          make(st, arr.loop_length - st + next_end, d.vel, Voices::All, d.accent, 0, pattern_dir));
    }
    if (turn) {
      auto& last = out[static_cast<std::size_t>(count - 1)];
      last.length = std::max(0.05, arr.loop_length - 2.0 - last.t);
      push_hit(
          make(arr.loop_length - 2.0, 2.0, pat.steps[0].vel, Voices::All, false, n, pattern_dir));
    }
  } else {
    // Steps indexed by grid position for O(1) lookup.
    std::array<std::int8_t, 48> first{};
    std::array<std::int8_t, 64> next{};
    first.fill(-1);
    for (int i = pat.n_steps - 1; i >= 0; --i) {
      const int s = pat.steps[static_cast<std::size_t>(i)].step;
      if (s < 0 || s >= 48) continue;
      next[static_cast<std::size_t>(i)] = first[static_cast<std::size_t>(s)];
      first[static_cast<std::size_t>(s)] = static_cast<std::int8_t>(i);
    }
    for (int i = 0; i < total_steps; ++i) {
      const int ps = i % pattern_steps;
      if (ps >= 48) continue;
      for (int di = first[static_cast<std::size_t>(ps)]; di >= 0;
           di = next[static_cast<std::size_t>(di)]) {
        const Step& d = pat.steps[static_cast<std::size_t>(di)];
        const bool bar_downbeat = ps % pat.steps_per_bar == 0;
        double prob = d.p;
        if (!bar_downbeat) prob *= std::clamp(p.density, 0.0, 1.0);
        if (!bar_downbeat && v > 0 && u01(seed, loop, i, kDrop, di) < 0.15 * v) continue;
        if (u01(seed, loop, i, kProb, di) >= prob) continue;
        double t = i * step + d.nudge * step;
        if (v > 0 && !bar_downbeat && u01(seed, loop, i, kMove, di) < 0.1 * v)
          t += (u01(seed, loop, i, kMoveDir, di) < 0.5 ? -step : step);
        const bool on_beat = ps % steps_per_beat == 0;
        if (on_beat && !bar_downbeat && p.syncopation > 0) {
          // Same figure every pass (players repeat it), unless Variation re-decides this pass.
          const std::int64_t sp = u01(seed, loop, i, kSyncVary, di) < v * 0.5 ? loop : 0;
          if (u01(seed, sp, i, kSyncBeat, di) < p.syncopation * 0.5)
            t -= 0.5;  // on-beat hit moved to the preceding offbeat
        }
        const double t_grid = t;  // before swing: the grid position the feel is keyed on
        // Swing: delay every second position of the swing grid.
        const double g = (i * step) / grid;
        if (std::abs(g - std::round(g)) < 1e-6 && static_cast<long>(std::lround(g)) % 2 == 1)
          t += (2.0 * std::clamp(p.swing, 0.5, 0.75) - 1.0) * grid;
        const Metric grid_metric = metric_of(std::max(0.0, t_grid));
        t = std::max(0.0, t);
        int k = slot_at(t);
        if (d.push && k < n) {
          // The pattern's own anticipation: the chord after the one *written* at the step's
          // notated position (not where variation, syncopation or swing moved the hit: a push
          // nudged onto the bar line must still be the next chord, not the one after it).
          const double notated = i * step + d.nudge * step;
          int written = 0;
          for (int j = 0; j < n; ++j)
            if (notated >= arr.slots[static_cast<std::size_t>(j)].start - 1e-9) written = j;
          k = (written + 1 < n) ? written + 1 : (arr.loop ? 0 : written);
        }
        // A chord change anticipated by syncopation is tied over: its downbeat is not re-struck.
        if (k < n && antic[static_cast<std::size_t>(k)] > 0 &&
            std::abs(i * step - arr.slots[static_cast<std::size_t>(k)].start) < 1e-6 &&
            has_upper(d.voices))
          continue;
        if (k == 0 && tied_in > 0 && i == 0 && has_upper(d.voices)) continue;  // tied in
        const StrumDir dir = pattern_dir == StrumDir::Alternate
                                 ? (on_beat ? StrumDir::Down : StrumDir::Up)
                                 : pattern_dir;
        Hit hit = make(t, d.len * step, d.vel, d.voices, d.accent, k, dir);
        hit.metric = grid_metric;
        push_hit(hit);
      }
    }
    // Ghost hits (variation): empty 8ths sometimes get a soft hit.
    if (v > 0 && pat.kind == PatternKind::Hits) {
      for (int e = 0; e < static_cast<int>(arr.loop_length / 0.5); ++e) {
        const double t = e * 0.5;
        bool occupied = false;
        for (int h = 0; h < count; ++h)
          occupied |= std::abs(out[static_cast<std::size_t>(h)].t - t) < step * 0.75;
        if (!occupied && u01(seed, loop, e, kGhost) < 0.1 * v)
          push_hit(make(t, step, 48.0, Voices::NoBass, false, slot_at(t), pattern_dir));
      }
    }
    // Every chord change sounds: add a hit where no pattern hit carries the new chord, and the
    // anticipation hits, tied over the barline.
    if (pat.kind == PatternKind::Hits) {
      const Step& d0 = pat.steps[0];
      const int slots = n + (turn ? 1 : 0);
      for (int k = 0; k < slots; ++k) {
        const double st = k < n ? eff_start(k) : arr.loop_length - 2.0;
        bool covered = false;
        for (int h = 0; h < count; ++h) {
          const Hit& x = out[static_cast<std::size_t>(h)];
          covered |= x.slot == k && has_upper(x.voices) && std::abs(x.t - st) < step * 0.5;
        }
        if (covered || (k == 0 && tied_in > 0)) continue;
        const double length = k < n && antic[static_cast<std::size_t>(k)] > 0
                                  ? antic[static_cast<std::size_t>(k)] + 2 * step
                                  : std::min(4 * step, 1.0);
        push_hit(make(std::max(0.0, st), length, d0.vel, Voices::All, d0.accent, k, pattern_dir));
      }
      if (antic[static_cast<std::size_t>(n)] > 0) {  // the loop's last change, back to chord 0
        const double st = eff_start(n);
        push_hit(make(st, antic[static_cast<std::size_t>(n)] + 2 * step, d0.vel, Voices::All,
                      d0.accent, 0, pattern_dir));
      }
    }
  }
  // Walking bass: quarter notes from the arrangement, replacing the pattern's bass.
  if (p.bass_mode == BassMode::Walking) {
    for (int k = 0; k < n; ++k) {
      const Slot& s = arr.slots[static_cast<std::size_t>(k)];
      for (int b = 0; b < s.n_walk; ++b) {
        Hit h = make(s.start + b, 1.0, 88.0, Voices::Bass, b == 0, k, StrumDir::None);
        h.walk = true;
        h.ordinal = static_cast<std::int16_t>(b);
        h.arp = false;
        push_hit(h);
      }
    }
  }
  std::stable_sort(out.begin(), out.begin() + count,
                   [](const Hit& a, const Hit& b) { return a.t < b.t; });
  // A hit moved by Push or Variation can land where the pattern already has one: strike once,
  // at the louder velocity, rather than doubling the attack.
  {
    int w = 0;
    for (int r = 0; r < count; ++r) {
      const Hit& x = out[static_cast<std::size_t>(r)];
      // A hit moved onto (or past) the loop end would double the next pass's downbeat.
      if (arr.loop && x.t >= arr.loop_length - 1e-9) continue;
      bool merged = false;
      for (int q = w - 1; q >= 0 && x.t - out[static_cast<std::size_t>(q)].t < 1e-9; --q) {
        Hit& y = out[static_cast<std::size_t>(q)];
        const auto u = voice_union(y.voices, x.voices);
        if (y.slot == x.slot && u && y.arp == x.arp && y.walk == x.walk && !y.walk) {
          y.voices = *u;
          y.alternate = y.alternate || x.alternate;
          y.vel = std::max(y.vel, x.vel);
          y.length = std::max(y.length, x.length);
          y.accent = y.accent || x.accent;
          merged = true;
          break;
        }
      }
      if (!merged) out[static_cast<std::size_t>(w++)] = x;
    }
    count = w;
  }
  // Ordinals within each chord: drive arpeggios and the alternating bass.
  std::array<std::int16_t, kMaxSlots> ord{};
  std::array<std::int16_t, kMaxSlots> bass_ord{};
  for (int h = 0; h < count; ++h) {
    Hit& x = out[static_cast<std::size_t>(h)];
    if (x.walk) continue;
    const auto k = static_cast<std::size_t>(x.slot);
    x.ordinal = has_bass(x.voices) && !x.arp ? bass_ord[k]++ : ord[k]++;
    // Velocity: pattern level scaled by the velocity knob, accents, dynamics over the loop.
    double vel = static_cast<double>(x.vel) * p.velocity / 96.0 *
                 dynamics(p.dynamics, x.t / arr.loop_length);
    if (x.accent) vel += p.accent_depth;
    x.vel = static_cast<float>(vel);
  }
  return count;
}

int Performer::chase(const Arrangement& arr, const PerformParams& p, double at,
                     std::span<Event> out) {
  if (arr.n == 0 || arr.loop_length <= 0) return 0;
  double longest = 0;
  for (int k = 0; k < arr.n; ++k)
    longest = std::max(longest, arr.slots[static_cast<std::size_t>(k)].length);
  // Same reach as render(): a note sounding at `at` started within this window.
  const double lookback = longest + arr.bar_length + 0.5 + 1.0;
  // Same rules as NoteTracker: overlapping notes of one pitch are counted, and the note
  // sounds until the last of them ends.
  std::array<std::array<std::uint8_t, 128>, 16> count{};
  std::array<std::array<std::uint8_t, 128>, 16> vel{};
  std::array<std::array<std::uint8_t, 128>, 16> bass{};
  std::array<bool, 16> pedal{};
  // One beat at a time, so the scratch buffer never fills; note-offs exactly at `at` count.
  for (double b0 = at - lookback; b0 < at + 1e-7; b0 += 1.0) {
    const double b1 = std::min(b0 + 1.0, at + 1e-7);
    const int n = render(arr, p, b0, b1, scratch_);
    for (int i = 0; i < n; ++i) {
      const Event& e = scratch_[static_cast<std::size_t>(i)];
      auto& c = count[e.channel & 15][e.data1 & 127];
      if (e.type == EventType::NoteOff) {
        if (c > 0) --c;
      } else if (e.type == EventType::NoteOn && e.ppq < at) {
        if (c < 255) ++c;
        vel[e.channel & 15][e.data1 & 127] = e.data2;
        bass[e.channel & 15][e.data1 & 127] = e.bass;
      } else if (e.type == EventType::Control && e.data1 == 64 && e.ppq < at)
        pedal[e.channel & 15] = e.data2 >= 64;
    }
  }
  int written = 0;
  for (int ch = 0; ch < 16; ++ch) {
    if (pedal[static_cast<std::size_t>(ch)] && written < static_cast<int>(out.size()))
      out[static_cast<std::size_t>(written++)] =
          Event{at, EventType::Control, static_cast<std::uint8_t>(ch), 64, 127};
    for (int note = 0; note < 128; ++note) {
      const auto uch = static_cast<std::size_t>(ch);
      const auto un = static_cast<std::size_t>(note);
      if (count[uch][un] > 0 && written < static_cast<int>(out.size()))
        out[static_cast<std::size_t>(written++)] = Event{at,
                                                         EventType::NoteOn,
                                                         static_cast<std::uint8_t>(ch),
                                                         static_cast<std::uint8_t>(note),
                                                         vel[uch][un],
                                                         bass[uch][un]};
    }
  }
  return written;
}

std::span<const Hit> Performer::hits(const Arrangement& arr, const PerformParams& p,
                                     std::int64_t loop_index) {
  n_hits_ = build(arr, p, loop_index, hits_);
  cached_loop_ = -1;
  return {hits_.data(), static_cast<std::size_t>(n_hits_)};
}

// ------------------------------------------------------------------------------------------
// Rendering

int Performer::render(const Arrangement& arr, const PerformParams& p, double begin, double end,
                      std::span<Event> out) {
  if (arr.n == 0 || arr.loop_length <= 0 || end <= begin) return 0;
  const double L = arr.loop_length;
  const double ms_to_ppq = p.tempo_bpm / 60000.0;
  const double step = arr.bar_length / std::max(1, arr.pattern.steps_per_bar);
  double longest = 0;
  for (int k = 0; k < arr.n; ++k)
    longest = std::max(longest, arr.slots[static_cast<std::size_t>(k)].length);
  const double lookback = longest + arr.bar_length + 0.5;
  std::int64_t first = static_cast<std::int64_t>(std::floor((begin - lookback) / L));
  // Humanised timing can move a note of the next loop slightly before that loop starts.
  std::int64_t last = static_cast<std::int64_t>(std::floor((end + 1.0) / L));
  if (!arr.loop) {
    first = std::max<std::int64_t>(first, 0);
    last = std::min<std::int64_t>(last, 0);
  }
  int written = 0;
  auto emit = [&](double t, EventType type, int ch, int d1, int d2, bool bass_note = false) {
    if (t < begin || t >= end || written >= static_cast<int>(out.size())) return;
    out[static_cast<std::size_t>(written++)] = Event{t,
                                                     type,
                                                     static_cast<std::uint8_t>(ch),
                                                     static_cast<std::uint8_t>(d1),
                                                     static_cast<std::uint8_t>(d2),
                                                     static_cast<std::uint8_t>(bass_note ? 1 : 0)};
  };
  const std::uint64_t phash = params_hash(p);
  for (std::int64_t loop = first; loop <= last; ++loop) {
    if (loop != cached_loop_ || &arr != cached_arr_ || params_hash(cached_params_) != phash) {
      n_hits_ = build(arr, p, loop, hits_);
      cached_loop_ = loop;
      cached_arr_ = &arr;
      cached_params_ = p;
    }
    const double base = static_cast<double>(loop) * L;
    for (int hi = 0; hi < n_hits_; ++hi) {
      const Hit& h = hits_[static_cast<std::size_t>(hi)];
      const Slot& s = arr.slots[static_cast<std::size_t>(h.slot)];
      const voicing::Voicing& vc = h.alternate ? s.alternate : s.voicing;
      // Notes of this hit: (pitch, channel), low to high.
      std::array<std::pair<int, int>, voicing::kMaxNotes + 1> notes{};
      std::array<bool, voicing::kMaxNotes + 1> is_bass{};  // the bass line's note
      int m = 0;
      int bass = -1;
      switch (p.bass_mode) {
        case BassMode::Root: bass = vc.bass; break;
        case BassMode::Alternate:
          bass = (h.ordinal % 2 == 1 && s.fifth >= 0) ? s.fifth : vc.bass;
          break;
        case BassMode::Walking:
          bass = h.walk ? s.walk[static_cast<std::size_t>(std::clamp<int>(h.ordinal, 0, 15))] : -1;
          break;
        case BassMode::Pedal: bass = 36 + ((arr.tonic % 12) + 12) % 12; break;
        case BassMode::Off: bass = -1; break;
      }
      if (h.walk) {
        if (bass >= 0) {
          is_bass[static_cast<std::size_t>(m)] = true;
          notes[static_cast<std::size_t>(m++)] = {bass, p.bass_channel};
        }
      } else if (h.arp) {
        std::array<int, 32> seq{};
        int sn = 0;
        if (arr.pattern.arp_bass && bass >= 0) seq[static_cast<std::size_t>(sn++)] = bass;
        for (int o = 0; o < std::max(1, arr.pattern.arp_octaves); ++o)
          for (int k = 0; k < vc.count && sn < 32; ++k)
            seq[static_cast<std::size_t>(sn++)] = vc.notes[static_cast<std::size_t>(k)] + 12 * o;
        if (sn > 0) {
          int idx = h.ordinal;
          switch (arr.pattern.arp_order) {
            case ArpOrder::Up:
            case ArpOrder::AsPlayed: idx %= sn; break;
            case ArpOrder::Down: idx = sn - 1 - idx % sn; break;
            case ArpOrder::UpDown: {
              const int period = std::max(1, 2 * sn - 2);
              const int q = idx % period;
              idx = q < sn ? q : period - q;
              break;
            }
            case ArpOrder::Random:
              idx = static_cast<int>(u01(p.seed, loop, h.ordinal, kArp, h.slot) * sn) % sn;
              break;
          }
          if (arr.pattern.arp_order != ArpOrder::AsPlayed) {
            std::sort(seq.begin(), seq.begin() + sn);
          }
          const int note = seq[static_cast<std::size_t>(idx)];
          is_bass[static_cast<std::size_t>(m)] = note == bass;
          notes[static_cast<std::size_t>(m++)] = {note,
                                                  note == bass ? p.bass_channel : p.chord_channel};
        }
      } else {
        if (has_bass(h.voices) && bass >= 0 && p.bass_mode != BassMode::Walking) {
          is_bass[static_cast<std::size_t>(m)] = true;
          notes[static_cast<std::size_t>(m++)] = {bass, p.bass_channel};
        }
        if (h.voices == Voices::Top && vc.count)
          notes[static_cast<std::size_t>(m++)] = {vc.top(), p.chord_channel};
        else if (has_upper(h.voices))
          for (int k = 0; k < vc.count; ++k)
            notes[static_cast<std::size_t>(m++)] = {vc.notes[static_cast<std::size_t>(k)],
                                                    p.chord_channel};
      }
      if (m == 0) continue;
      // Note length: gate, or legato up to the next hit.
      double dur = h.length * std::clamp(p.gate, 0.05, 1.0);
      if (p.legato) {
        double next = h.t + h.length;
        for (int j = hi + 1; j < n_hits_; ++j)
          if (hits_[static_cast<std::size_t>(j)].t > h.t + 1e-6) {
            next = hits_[static_cast<std::size_t>(j)].t;
            break;
          }
        dur = std::max(dur, next - h.t - 0.01);
      }
      dur = std::max(dur, 0.02);
      // Strum: spread from the lowest to the highest note (or the reverse).
      const double strum = p.strum_ms * ms_to_ppq;
      StrumDir dir = h.dir;
      if (dir == StrumDir::Random)
        dir = u01(p.seed, loop, hi, kStrum) < 0.5 ? StrumDir::Down : StrumDir::Up;
      const double hum_limit = std::min(p.humanize_ms * ms_to_ppq, 0.45 * step);
      const FeelOffset feel = feel_offset(p.feel, h.metric);
      const double feel_amt = std::clamp(p.feel_amount, 0.0, 2.0);
      for (int k = 0; k < m; ++k) {
        double t = base + h.t;
        const bool bass_note = notes[static_cast<std::size_t>(k)].second == p.bass_channel;
        // Feel + humanise stay within 0.45 of a step, so notes never cross into the next one.
        double shift = feel.ms * feel_amt * (bass_note ? 0.6 : 1.0) * ms_to_ppq;
        if (strum > 0 && m > 1 && (dir == StrumDir::Down || dir == StrumDir::Up)) {
          const double x = static_cast<double>(dir == StrumDir::Down ? k : m - 1 - k) / (m - 1);
          t += strum * std::pow(x, std::exp2(std::clamp(p.strum_curve, -1.0, 1.0)));
        }
        if (hum_limit > 0) {
          double off = std::clamp(gauss(p.seed, loop, hi, kHumTime, k) * hum_limit * 0.5,
                                  -hum_limit, hum_limit);
          // On a bar downbeat, only lay back: playback often starts there, and an early note
          // would be lost before the transport starts.
          if (std::fmod(h.t, arr.bar_length) < 1e-9) off = std::abs(off);
          shift += off;
        }
        const double limit = 0.45 * step;
        t += std::clamp(shift, std::fmod(h.t, arr.bar_length) < 1e-9 ? 0.0 : -limit, limit);
        double vel = h.vel + feel.vel * feel_amt;
        if (k == m - 1 && m > 1 && notes[static_cast<std::size_t>(k)].second == p.chord_channel)
          vel += p.top_boost;
        if (p.humanize_vel > 0)
          vel += std::clamp(gauss(p.seed, loop, hi, kHumVel, k) * p.humanize_vel * 0.5,
                            -p.humanize_vel, p.humanize_vel);
        const auto [note, ch] = notes[static_cast<std::size_t>(k)];
        if (note < 0 || note > 127) continue;
        const bool flag = is_bass[static_cast<std::size_t>(k)];
        emit(t, EventType::NoteOn, ch, note, clamp_vel(vel), flag);
        emit(t + dur, EventType::NoteOff, ch, note, 0, flag);
      }
    }
    if (p.sustain_pedal) {  // pedal down at each chord change, up just before the next
      for (int k = 0; k < arr.n; ++k) {
        const Slot& s = arr.slots[static_cast<std::size_t>(k)];
        emit(base + s.start + 0.01, EventType::Control, p.chord_channel, 64, 127);
        emit(base + s.start + s.length - 0.02, EventType::Control, p.chord_channel, 64, 0);
      }
    }
  }
  // A total order, so output is identical on every compiler and window split: time, then
  // note-offs first (a re-struck note is released before it sounds), channel, note, value.
  auto rank = [](EventType t) {
    return t == EventType::NoteOff ? 0 : t == EventType::Control ? 1 : 2;
  };
  std::sort(out.begin(), out.begin() + written, [&](const Event& a, const Event& b) {
    return std::tuple(a.ppq, rank(a.type), a.channel, a.data1, a.data2) <
           std::tuple(b.ppq, rank(b.type), b.channel, b.data1, b.data2);
  });
  return written;
}

// ------------------------------------------------------------------------------------------
// Note bookkeeping

int NoteTracker::process(const Event& e, std::span<Event> out) {
  const auto ch = static_cast<std::size_t>(e.channel & 0x0F);
  const auto note = static_cast<std::size_t>(e.data1 & 0x7F);
  int n = 0;
  auto put = [&](const Event& x) {
    if (n < static_cast<int>(out.size())) out[static_cast<std::size_t>(n++)] = x;
  };
  switch (e.type) {
    case EventType::NoteOn:
      // Re-strike: release first. The older note's own off, which comes later, only lowers
      // the count, so it can't cut the new note short (common tones across a pushed change).
      if (on_[ch][note]) put(Event{e.ppq, EventType::NoteOff, e.channel, e.data1, 0});
      if (on_[ch][note] < 255) ++on_[ch][note];
      put(e);
      break;
    case EventType::NoteOff:
      if (on_[ch][note] && --on_[ch][note] == 0) put(e);
      break;
    case EventType::Control:
      if (e.data1 == 64) pedal_[ch] = e.data2 >= 64;
      put(e);
      break;
  }
  return n;
}

int NoteTracker::all_off(double ppq, std::span<Event> out) {
  int n = 0;
  for (std::size_t ch = 0; ch < 16; ++ch) {
    for (std::size_t note = 0; note < 128; ++note) {
      if (!on_[ch][note]) continue;
      on_[ch][note] = 0;
      if (n < static_cast<int>(out.size()))
        out[static_cast<std::size_t>(n++)] =
            Event{ppq, EventType::NoteOff, static_cast<std::uint8_t>(ch),
                  static_cast<std::uint8_t>(note), 0};
    }
    if (pedal_[ch]) {
      pedal_[ch] = false;
      if (n < static_cast<int>(out.size()))
        out[static_cast<std::size_t>(n++)] =
            Event{ppq, EventType::Control, static_cast<std::uint8_t>(ch), 64, 0};
    }
  }
  return n;
}

int NoteTracker::release(int channel, int note, double ppq, std::span<Event> out) {
  auto& c = on_[static_cast<std::size_t>(channel & 15)][static_cast<std::size_t>(note & 127)];
  if (c == 0 || out.empty()) return 0;
  c = 0;
  out[0] = Event{ppq, EventType::NoteOff, static_cast<std::uint8_t>(channel & 15),
                 static_cast<std::uint8_t>(note & 127), 0};
  return 1;
}

int NoteTracker::sounding() const {
  int n = 0;
  for (const auto& ch : on_)
    for (auto x : ch) n += x > 0 ? 1 : 0;
  return n;
}

}  // namespace chordgen::rhythm
