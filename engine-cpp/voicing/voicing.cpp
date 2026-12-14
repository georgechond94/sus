#include "voicing/voicing.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include "voicing/tones.hpp"

namespace chordgen::voicing {
namespace {

constexpr std::array<std::string_view, kNumStyles> kStyleNames = {
    "close",      "open",       "drop2",   "drop3",  "drop24",          "shell",
    "rootless_a", "rootless_b", "quartal", "spread", "upper_structure", "auto"};

int mod12(int x) {
  return ((x % 12) + 12) % 12;
}

// A voicing template: intervals above the chord root (may exceed 12), any order.
struct Shape {
  std::array<int, kMaxNotes> iv{};
  int n = 0;
  Style style = Style::Close;
  void push(int x) {
    if (n < kMaxNotes) iv[static_cast<std::size_t>(n++)] = x;
  }
};

struct ShapeList {
  std::array<Shape, 48> shapes{};
  int n = 0;
  void push(const Shape& s) {
    if (n < static_cast<int>(shapes.size())) shapes[static_cast<std::size_t>(n++)] = s;
  }
};

// Intervals of the selected tones, stacked in close position from each rotation.
void close_rotations(const std::array<Tone, 8>& tones, int n, Style style, ShapeList& out) {
  std::array<int, 8> pcs{};
  for (int i = 0; i < n; ++i)
    pcs[static_cast<std::size_t>(i)] = mod12(tones[static_cast<std::size_t>(i)].interval);
  std::sort(pcs.begin(), pcs.begin() + n);
  for (int r = 0; r < n; ++r) {
    Shape s;
    s.style = style;
    int prev = -1;
    for (int k = 0; k < n; ++k) {
      int pc = pcs[static_cast<std::size_t>((r + k) % n)];
      int x = pc;
      while (x <= prev) x += 12;
      s.push(x);
      prev = x;
    }
    out.push(s);
  }
}

void sort_shape(Shape& s) {
  std::sort(s.iv.begin(), s.iv.begin() + s.n);
}

// Moves the k-th voice from the top (1 = top) by `octaves` octaves.
Shape move_from_top(const Shape& base, int k, int octaves, Style style) {
  Shape s = base;
  sort_shape(s);
  s.iv[static_cast<std::size_t>(s.n - k)] += 12 * octaves;
  sort_shape(s);
  s.style = style;
  return s;
}

int find_role(const ToneSet& set, Role role) {
  for (int i = 0; i < set.count; ++i)
    if (set.tones[static_cast<std::size_t>(i)].role == role)
      return set.tones[static_cast<std::size_t>(i)].interval;
  return -1;
}

// First of `prefer` (pitch classes) present as a colour tone (extension, alteration or implied
// 9), never as a chord tone: a minor 3rd is not a #9.
int best_ext(const ToneSet& set, std::initializer_list<int> prefer) {
  for (int x : prefer)
    for (int i = 0; i < set.count; ++i) {
      const Tone& t = set.tones[static_cast<std::size_t>(i)];
      const bool colour =
          t.role == Role::Extension || t.role == Role::Altered || t.role == Role::ImpliedNine;
      if (colour && mod12(t.interval) == mod12(x)) return x;
    }
  return -1;
}

void shapes_for(const Chord& c, const ToneSet& set, const Params& p, Style style, ShapeList& out) {
  std::array<Tone, 8> sel{};
  const Quality q = c.quality();
  const int third = find_role(set, Role::Third);
  const int seventh = find_role(set, Role::Seventh);
  switch (style) {
    case Style::Close:
    case Style::Open: {
      const int want =
          std::max(3, static_cast<int>(std::lround(p.voices * std::clamp(p.density, 0.0, 1.0))));
      const int n = select_tones(set, std::clamp(want, 3, std::min(6, p.voices)), sel);
      ShapeList closes;
      close_rotations(sel, n, Style::Close, closes);
      for (int i = 0; i < closes.n; ++i) {
        const Shape& s = closes.shapes[static_cast<std::size_t>(i)];
        if (style == Style::Close)
          out.push(s);
        else if (s.n >= 3)
          out.push(move_from_top(s, 2, 1, Style::Open));
      }
      break;
    }
    case Style::Drop2:
    case Style::Drop3:
    case Style::Drop24: {
      int n = select_tones(set, 4, sel);
      if (n < 4) {  // triads: double the root to make the four-note close voicing
        sel[static_cast<std::size_t>(n++)] = Tone{12, Role::Root, false};
      }
      if (n != 4) break;
      ShapeList closes;
      close_rotations(sel, 4, Style::Close, closes);
      for (int i = 0; i < closes.n; ++i) {
        const Shape& s = closes.shapes[static_cast<std::size_t>(i)];
        if (style == Style::Drop2) out.push(move_from_top(s, 2, -1, style));
        if (style == Style::Drop3) out.push(move_from_top(s, 3, -1, style));
        if (style == Style::Drop24) {
          Shape t = s;
          sort_shape(t);
          t.iv[static_cast<std::size_t>(t.n - 2)] -= 12;
          t.iv[static_cast<std::size_t>(t.n - 4)] -= 12;
          sort_shape(t);
          t.style = style;
          out.push(t);
        }
      }
      break;
    }
    case Style::Shell: {
      if (third < 0 || seventh < 0) break;
      Shape a;
      a.style = style;
      a.push(0);
      a.push(third % 12);
      a.push(seventh % 12);
      Shape b;
      b.style = style;
      b.push(0);
      b.push(seventh % 12);
      b.push(third % 12 + 12);
      out.push(a);
      out.push(b);
      break;
    }
    case Style::RootlessA:
    case Style::RootlessB: {
      if (third < 0 || q == Quality::Dim7 || q == Quality::Power) break;
      const bool dominant = q == Quality::Dom7 || q == Quality::Dom7Sus4;
      int sev = seventh;
      if (sev < 0) sev = 9;  // triads: the 6 (6/9 forms)
      // Fifth slot: 13 on dominants, else the (altered) fifth.
      int five = -1;
      if (best_ext(set, {9}) >= 0 && sev != 9)
        five = 9;
      else if (dominant && !c.extensions().contains(Extension::B13))
        five = 9;
      else if (best_ext(set, {8}) >= 0)
        five = 8;
      else if (set.has_pc(6) && !set.has_pc(7))
        five = 6;  // dim / m7b5 fifth
      else if (set.has_pc(8) && !set.has_pc(7))
        five = 8;  // augmented fifth
      else
        five = 7;
      // Ninth slot: the chord's 9-type tension, else a natural 9 (11 on half-diminished).
      int nine = best_ext(set, {1, 3, 2});
      if (nine < 0) nine = q == Quality::M7b5 ? 5 : 2;
      if (c.extensions().contains(Extension::B9) && c.extensions().contains(Extension::S9)) {
        // alt: keep both 9s, drop the fifth slot unless it is the b13
        if (five != 8) five = 3;
      }
      std::array<int, 4> order{};
      if (style == Style::RootlessA)
        order = {third % 12, five % 12, sev % 12, nine % 12};
      else
        order = {sev % 12, nine % 12, third % 12, five % 12};
      Shape s;
      s.style = style;
      int prev = -1;
      for (int x : order) {
        int v = x;
        while (v <= prev) v += 12;
        s.push(v);
        prev = v;
      }
      out.push(s);
      break;
    }
    case Style::Quartal: {
      if (q == Quality::Min7) {  // "So What": root, 4, b7, b3, 5 (its b7 rules out m6 / m(maj7))
        Shape s;
        s.style = style;
        for (int x : {0, 5, 10, 15, 19}) s.push(x);
        out.push(s);
      }
      // Stacks of perfect fourths from a chord tone, all inside the chord's colour set.
      for (int start : {third, find_role(set, Role::Fifth), 2, 9, seventh}) {
        if (start < 0) continue;
        Shape s;
        s.style = style;
        bool ok = true;
        for (int k = 0; k < std::min(4, std::max(3, p.voices)); ++k) {
          const int x = (start % 12) + 5 * k;
          const int pc = mod12(x);
          const bool natural_colour = pc == 2 || pc == 9 || (pc == 5 && !set.has_pc(4));
          if (!set.has_pc(pc) && !natural_colour) ok = false;
          s.push(x);
        }
        if (ok) out.push(s);
      }
      break;
    }
    case Style::Spread: {
      if (third < 0) break;
      // The chord's real fifth (b5 on diminished, #5 on augmented chords).
      int fifth = find_role(set, Role::Fifth);
      if (fifth < 0) fifth = set.has_pc(6) ? 6 : set.has_pc(8) ? 8 : 7;
      int top = best_ext(set, {14, 21, 13, 15, 18, 20, 17});
      // No written extension: a natural 9 on top of a 7th chord (not on half-/fully
      // diminished ones), else the chord's fifth.
      if (top < 0) top = (seventh >= 0 && q != Quality::Dim7 && q != Quality::M7b5) ? 14 : fifth;
      // Left hand: the 5th or the 10th (the chord's own third, an octave up) above the bass.
      for (int low : {fifth, third % 12 + 12}) {
        Shape s;
        s.style = style;
        s.push(low);
        s.push(third % 12 + 12);  // right hand: guide tones and a colour tone on top
        s.push((seventh >= 0 ? seventh % 12 : fifth) + 12);
        s.push(top % 12 + 24);
        out.push(s);
      }
      break;
    }
    case Style::UpperStructure: {
      if (q != Quality::Dom7 || third < 0) break;
      // Triads over a 3 - b7 shell, offset from the root: II (9 #11 13), bVI (b13 R #9),
      // VI (13 b9 3), bIII (#9 5 b7), #IV (#11 b7 b9), bII (b9 11 b13).
      struct Ust {
        int offset;
        std::array<int, 3> tones;
      };
      constexpr std::array<Ust, 6> kTriads = {{{2, {2, 6, 9}},
                                               {8, {8, 0, 3}},
                                               {9, {9, 1, 4}},
                                               {3, {3, 7, 10}},
                                               {6, {6, 10, 1}},
                                               {1, {1, 5, 8}}}};
      for (const Ust& u : kTriads) {
        int fits = 0, colour = 0;
        for (int t : u.tones) {
          const bool in_chord = set.has_pc(t);
          const bool natural = t == 2 || t == 9;  // natural 9 and 13 always fit an unaltered 7th
          const bool altered_chord = c.extensions().contains(Extension::B9) ||
                                     c.extensions().contains(Extension::S9) ||
                                     c.extensions().contains(Extension::B13);
          if (in_chord || (natural && !altered_chord)) ++fits;
          if (t != 0 && t != 4 && t != 7 && t != 10) colour += in_chord ? 1 : 0;
        }
        if (fits < 3 || colour < 1) continue;
        Shape s;
        s.style = style;
        s.push(third % 12);
        s.push(10 + (third % 12 > 10 ? 12 : 0));
        int prev = s.iv[1];
        for (int t : {u.tones[0], u.tones[1], u.tones[2]}) {
          int v = t;
          while (v <= prev) v += 12;
          s.push(v);
          prev = v;
        }
        out.push(s);
      }
      break;
    }
    case Style::Auto: break;
  }
}

bool style_allowed_in_auto(Style s, int complexity) {
  if (complexity <= 2) return s == Style::Close || s == Style::Open || s == Style::Drop2;
  if (complexity == 3)
    return s == Style::Close || s == Style::Open || s == Style::Drop2 || s == Style::Drop3 ||
           s == Style::Shell;
  return s != Style::Auto;
}

bool is_rootless(Style s) {
  return s == Style::RootlessA || s == Style::RootlessB;
}

float style_bonus(Style s, const Params& p) {
  // Rootless A and B are one technique: players alternate the two forms to keep the hand
  // still (ii in A, V in B, ...). The chosen form is preferred only slightly per chord.
  if (is_rootless(p.style) && is_rootless(s)) return s == p.style ? -4.0f : -3.0f;
  if (p.style != Style::Auto) return s == p.style ? -4.0f : 0.0f;
  const int c = p.complexity;
  if (c <= 2) return (s == Style::Close || s == Style::Open) ? -3.0f : 0.0f;
  if (c == 3)
    return (s == Style::Shell || s == Style::Drop2) ? -3.0f : (s == Style::Close ? -1.0f : 0.0f);
  switch (s) {
    case Style::RootlessA:
    case Style::RootlessB:
    case Style::UpperStructure: return -3.0f;
    case Style::Drop2:
    case Style::Drop3:
    case Style::Quartal:
    case Style::Spread: return -1.5f;
    default: return 0.0f;
  }
}

float leap_cost(int d) {
  d = std::abs(d);
  if (d <= 2) return 0.0f;
  if (d <= 4) return 0.5f * static_cast<float>(d - 2);
  return 1.0f + std::pow(static_cast<float>(d - 4), 1.5f);
}

float unary_cost(const Voicing& v, const Params& p) {
  float c = style_bonus(v.style, p);
  float sum = 0.0f;
  for (int i = 0; i < v.count; ++i) {
    const int n = v.notes[static_cast<std::size_t>(i)];
    if (n < p.range_low) c += 3.0f * static_cast<float>(p.range_low - n);
    if (n > p.range_high) c += 3.0f * static_cast<float>(n - p.range_high);
    sum += static_cast<float>(n);
  }
  if (v.count) {
    c += static_cast<float>(p.register_weight) *
         std::abs(sum / static_cast<float>(v.count) - static_cast<float>(p.register_center));
    const float span =
        static_cast<float>(v.notes[static_cast<std::size_t>(v.count - 1)] - v.notes[0]);
    c += static_cast<float>(p.span_weight) *
         std::abs(span - (10.0f + 20.0f * static_cast<float>(p.spread)));
  }
  return c;
}

float pair_cost(const Voicing& a, const Voicing& b, const Params& p) {
  const auto w = static_cast<float>(std::clamp(p.smoothness, 0.0, 2.0));
  float c = w * movement(a.upper(), b.upper());
  c += w * (p.melodic_top ? 3.0f : 0.8f) * leap_cost(b.top() - a.top());
  // Parallel fifths/octaves between the outer voices (bass and top): a small penalty only.
  if (a.bass >= 0 && b.bass >= 0) {
    const int ia = mod12(a.top() - a.bass), ib = mod12(b.top() - b.bass);
    const int da = b.top() - a.top(), db = b.bass - a.bass;
    if (ia == ib && (ia == 0 || ia == 7) && da != 0 && (da > 0) == (db > 0)) c += 0.5f;
  }
  return c;
}

int place_bass(const Chord& c, int tonic, const Params& p, int previous_bass) {
  const int pc = mod12(tonic + (c.bass() ? *c.bass() : c.degree()));
  int best = -1, best_d = 1 << 20;
  for (int n = p.bass_low; n <= p.bass_high; ++n) {
    if (mod12(n) != pc) continue;
    const int d = std::abs(n - previous_bass);
    if (d < best_d) best = n, best_d = d;
  }
  if (best < 0) best = p.bass_low + mod12(pc - p.bass_low);
  return best;
}

}  // namespace

std::string_view to_string(Style s) noexcept {
  return kStyleNames[static_cast<std::size_t>(s)];
}

bool style_from_string(std::string_view s, Style& out) noexcept {
  for (std::size_t i = 0; i < kStyleNames.size(); ++i)
    if (kStyleNames[i] == s) {
      out = static_cast<Style>(i);
      return true;
    }
  return false;
}

float movement(std::span<const std::int8_t> a, std::span<const std::int8_t> b) {
  if (a.empty() || b.empty()) return 0.0f;
  if (a.size() == b.size()) {  // sorted pairing is the optimal one-to-one assignment in 1-D
    float c = 0.0f;
    for (std::size_t i = 0; i < a.size(); ++i) c += static_cast<float>(std::abs(a[i] - b[i]));
    return c;
  }
  std::array<std::array<float, kMaxNotes>, kMaxNotes> d{};
  for (std::size_t i = 0; i < a.size(); ++i)
    for (std::size_t j = 0; j < b.size(); ++j) {
      const float here = static_cast<float>(std::abs(a[i] - b[j]));
      float best = std::numeric_limits<float>::infinity();
      if (i == 0 && j == 0) best = 0.0f;
      if (i > 0 && j > 0) best = std::min(best, d[i - 1][j - 1]);
      if (i > 0) best = std::min(best, d[i - 1][j]);
      if (j > 0) best = std::min(best, d[i][j - 1]);
      d[i][j] = here + best;
    }
  return d[a.size() - 1][b.size() - 1];
}

bool satisfies_low_interval_limits(const Voicing& v, const LowIntervalLimits& lim) {
  std::array<int, kMaxNotes + 1> all{};
  int n = 0;
  if (v.bass >= 0) all[static_cast<std::size_t>(n++)] = v.bass;
  for (int i = 0; i < v.count; ++i)
    all[static_cast<std::size_t>(n++)] = v.notes[static_cast<std::size_t>(i)];
  std::sort(all.begin(), all.begin() + n);
  for (int i = 1; i < n; ++i) {
    const int lo = all[static_cast<std::size_t>(i - 1)];
    const int iv = all[static_cast<std::size_t>(i)] - lo;
    if (iv >= 1 && iv <= 7 && lo < lim.lowest[static_cast<std::size_t>(iv)]) return false;
  }
  return true;
}

bool contains_required_tones(const Voicing& v, const Chord& c, int tonic) {
  const ToneSet set = chord_tones(c);
  const int root = mod12(tonic + c.degree());
  auto present = [&](int interval) {
    for (int i = 0; i < v.count; ++i)
      if (mod12(v.notes[static_cast<std::size_t>(i)] - root) == mod12(interval)) return true;
    return false;
  };
  int ext_present = 0;
  for (int i = 0; i < set.count; ++i) {
    const Tone& t = set.tones[static_cast<std::size_t>(i)];
    if (t.required && !present(t.interval)) return false;
    if (!t.required && (t.role == Role::Extension || t.role == Role::Altered) &&
        present(t.interval))
      ++ext_present;
  }
  return ext_present >= wanted_extensions(set, v.count);
}

int VoicingEngine::generate(const Chord& c, int tonic, const Params& p,
                            std::span<Voicing> out) const {
  const ToneSet set = chord_tones(c);
  ShapeList shapes;
  for (int s = 0; s < kNumStyles - 1; ++s) {
    const auto st = static_cast<Style>(s);
    const bool wanted =
        (p.style == Style::Auto ? style_allowed_in_auto(st, p.complexity)
                                : st == p.style || (is_rootless(p.style) && is_rootless(st))) ||
        ((p.extra_styles >> s) & 1u) != 0;
    if (wanted) shapes_for(c, set, p, st, shapes);
  }
  const int root = mod12(tonic + c.degree());
  int n = 0;
  for (int pass = 0; pass < 3 && n == 0; ++pass) {
    if (pass == 1) {  // the chosen style cannot voice this chord in range: close position
      shapes.n = 0;
      shapes_for(c, set, p, Style::Close, shapes);
    }
    for (int si = 0; si < shapes.n; ++si) {
      const Shape& s = shapes.shapes[static_cast<std::size_t>(si)];
      int lo = s.iv[0], hi = s.iv[0];
      for (int k = 0; k < s.n; ++k) {
        lo = std::min(lo, s.iv[static_cast<std::size_t>(k)]);
        hi = std::max(hi, s.iv[static_cast<std::size_t>(k)]);
      }
      // Every octave placement whose notes overlap the range (soft range penalty does the rest).
      for (int base = root; base + lo <= p.range_high + 2; base += 12) {
        if (base + hi < p.range_low - 2) continue;
        if (base + lo < p.range_low - 6) continue;
        if (n >= static_cast<int>(out.size())) break;
        Voicing v;
        v.style = s.style;
        v.count = static_cast<std::int8_t>(s.n);
        for (int k = 0; k < s.n; ++k)
          v.notes[static_cast<std::size_t>(k)] =
              static_cast<std::int8_t>(base + s.iv[static_cast<std::size_t>(k)]);
        std::sort(v.notes.begin(), v.notes.begin() + v.count);
        bool dup = false;  // the same pitch twice is never useful
        for (int k = 1; k < v.count; ++k)
          dup |= v.notes[static_cast<std::size_t>(k)] == v.notes[static_cast<std::size_t>(k - 1)];
        if (dup || v.notes[0] < 0 || v.top() > 127) continue;
        // Range is a hard rule on the first pass; the second (fallback) pass relaxes it.
        if (pass < 2 && (v.notes[0] < p.range_low || v.top() > p.range_high)) continue;
        if (!satisfies_low_interval_limits(v, p.limits)) continue;
        if (!contains_required_tones(v, c, tonic)) continue;
        if (!p.inversions && pass == 0 && mod12(v.notes[0] - root) != 0) {
          bool has_root = false;  // rootless shapes are exempt
          for (int k = 0; k < v.count; ++k)
            has_root |= mod12(v.notes[static_cast<std::size_t>(k)] - root) == 0;
          if (has_root) continue;
        }
        out[static_cast<std::size_t>(n++)] = v;
      }
    }
  }
  if (n == 0 && !out.empty()) {
    // Last resort (never expected for canonical chords): required tones stacked from the
    // octave nearest the register centre, ignoring style and limits, so voice() never fails.
    std::array<Tone, 8> sel{};
    const int k = select_tones(set, 3, sel);
    Voicing v;
    v.style = Style::Close;
    int prev = p.register_center - 7;
    for (int i = 0; i < k; ++i) {
      int x = root + sel[static_cast<std::size_t>(i)].interval % 12;
      while (x <= prev) x += 12;
      while (x - 12 > prev) x -= 12;
      v.notes[static_cast<std::size_t>(v.count++)] = static_cast<std::int8_t>(x);
      prev = x;
    }
    std::sort(v.notes.begin(), v.notes.begin() + v.count);
    out[0] = v;
    n = 1;
  }
  return n;
}

std::span<const Voicing> VoicingEngine::candidates(const Chord& chord, int tonic, const Params& p) {
  n_cand_[0] = generate(chord, tonic, p, cand_[0]);
  return {cand_[0].data(), static_cast<std::size_t>(n_cand_[0])};
}

namespace {

// Bass tone options for one chord: interval above the root and an inversion penalty scale.
enum class BassRole : std::uint8_t { Root, Third, Fifth, Seventh, Written };
struct BassOption {
  int interval;
  float penalty;
  BassRole role;
};

int bass_options(const Chord& c, const Params& p, ChordOverride ov,
                 std::array<BassOption, 4>& out) {
  const ToneSet set = chord_tones(c);
  const int third = find_role(set, Role::Third), seventh = find_role(set, Role::Seventh);
  int fifth = -1;
  for (int i = 0; i < set.count; ++i)
    if (set.tones[static_cast<std::size_t>(i)].role == Role::Fifth)
      fifth = set.tones[static_cast<std::size_t>(i)].interval;
  auto interval_of = [&](BassChoice b) {
    switch (b) {
      case BassChoice::Third: return third;
      case BassChoice::Fifth: return fifth;
      case BassChoice::Seventh: return seventh;
      default: return 0;
    }
  };
  if (ov.bass != BassChoice::Auto) {  // pinned by the user (falls back to the root if absent)
    const int iv = interval_of(ov.bass);
    out[0] = {iv >= 0 ? iv % 12 : 0, 0.0f, BassRole::Written};
    return 1;
  }
  if (c.bass()) {  // a written slash bass is part of the harmony: keep it
    out[0] = {mod12(*c.bass() - c.degree()), 0.0f, BassRole::Written};
    return 1;
  }
  out[0] = {0, 0.0f, BassRole::Root};
  const auto b = static_cast<float>(std::clamp(p.bass_inversions, 0.0, 1.0));
  if (b <= 0.0f) return 1;
  int n = 1;
  const float k = 1.0f - b;
  // Penalties against bass_leap (0.6 per semitone, steps free): at 0.5 a first inversion is
  // taken when it turns a 4th/5th leap into steps (C  G/B  Am); 5ths and 7ths need more.
  if (third >= 0)
    out[static_cast<std::size_t>(n++)] = {third % 12, 0.3f + 3.5f * k, BassRole::Third};
  if (fifth >= 0)
    out[static_cast<std::size_t>(n++)] = {fifth % 12, 1.0f + 6.0f * k, BassRole::Fifth};
  if (seventh >= 0)
    out[static_cast<std::size_t>(n++)] = {seventh % 12, 0.8f + 6.0f * k, BassRole::Seventh};
  return n;
}

// Voice-leading rules for an inverted bass moving by `d` semitones from `a` to `b`:
// a 5th in the bass is a passing or pedal note (left and approached by step or held);
// a 7th in the bass resolves down by step and is approached by step or held.
float bass_rules(BassRole a, BassRole b, int d) {
  float c = 0.0f;
  const int ad = std::abs(d);
  if (a == BassRole::Fifth && ad > 2) c += 8.0f;
  if (a == BassRole::Seventh && !(d == -1 || d == -2)) c += 8.0f;
  if ((b == BassRole::Fifth || b == BassRole::Seventh) && ad > 2) c += 4.0f;
  return c;
}

float bass_leap(int d) {
  d = std::abs(d);
  if (d == 0) return 0.5f;  // a held bass is fine but slightly static
  if (d <= 2) return 0.0f;  // stepwise: the smoothest line
  return static_cast<float>(d) * 0.6f;
}

// Moves the upper voices `shift` inversions up (lowest note up an octave) or down.
Voicing rotate(Voicing v, int shift) {
  for (int s = 0; s < std::abs(shift) && v.count >= 2; ++s) {
    auto& nt = v.notes;
    if (shift > 0)
      nt[0] = static_cast<std::int8_t>(std::min(127, nt[0] + 12));
    else {
      auto& top = nt[static_cast<std::size_t>(v.count - 1)];
      top = static_cast<std::int8_t>(std::max(0, top - 12));
    }
    std::sort(nt.begin(), nt.begin() + v.count);
  }
  return v;
}

}  // namespace

void VoicingEngine::plan_bass(std::span<const Chord> chords, int tonic, const Params& p,
                              const Voicing* previous, std::span<const ChordOverride> overrides,
                              std::span<int> bass) const {
  const int n = static_cast<int>(bass.size());
  const int centre = (p.bass_low + p.bass_high) / 2;
  bool simple = p.bass_inversions <= 0.0;
  for (const auto& o : overrides) simple &= o.bass == BassChoice::Auto;
  if (simple) {  // written bass, nearest octave to the previous one (the original behaviour)
    int prev = previous && previous->bass >= 0 ? previous->bass : centre;
    for (int i = 0; i < n; ++i)
      prev = bass[static_cast<std::size_t>(i)] =
          place_bass(chords[static_cast<std::size_t>(i)], tonic, p, prev);
    return;
  }
  // Dynamic programming over (tone option, octave) per chord.
  constexpr int kMaxStates = 16;
  std::array<std::array<int, kMaxStates>, kMaxChords> note{};
  std::array<std::array<BassRole, kMaxStates>, kMaxChords> role{};
  std::array<std::array<float, kMaxStates>, kMaxChords> pen{}, cost{};
  std::array<std::array<std::int8_t, kMaxStates>, kMaxChords> back{};
  std::array<int, kMaxChords> ns{};
  for (int i = 0; i < n; ++i) {
    const auto ui = static_cast<std::size_t>(i);
    std::array<BassOption, 4> opts{};
    const ChordOverride ov = ui < overrides.size() ? overrides[ui] : ChordOverride{};
    const int m = bass_options(chords[ui], p, ov, opts);
    const int root = mod12(tonic + chords[ui].degree());
    for (int o = 0; o < m; ++o) {
      const int pc = mod12(root + opts[static_cast<std::size_t>(o)].interval);
      for (int x = p.bass_low; x <= p.bass_high && ns[ui] < kMaxStates; ++x) {
        if (mod12(x) != pc) continue;
        const auto k = static_cast<std::size_t>(ns[ui]++);
        note[ui][k] = x;
        const BassRole r = opts[static_cast<std::size_t>(o)].role;
        pen[ui][k] = opts[static_cast<std::size_t>(o)].penalty +
                     0.04f * static_cast<float>(std::abs(x - centre));
        // Open on the root position (or a mild first inversion): a 6/4 or a 7th in the bass
        // sounds unsettled as the first chord. With `previous` the line simply continues.
        if (i == 0 && !(previous && previous->bass >= 0)) {
          if (r == BassRole::Third) pen[ui][k] += 1.5f;
          if (r == BassRole::Fifth || r == BassRole::Seventh) pen[ui][k] += 8.0f;
        }
        role[ui][k] = r;
      }
    }
    if (ns[ui] == 0) {  // range narrower than an octave: the written bass anyway
      note[ui][0] = place_bass(chords[ui], tonic, p, centre);
      role[ui][0] = BassRole::Written;
      ns[ui] = 1;
    }
  }
  const int start = previous && previous->bass >= 0 ? previous->bass : -1;
  for (int k = 0; k < ns[0]; ++k) {
    float c = pen[0][static_cast<std::size_t>(k)];
    if (start >= 0) c += bass_leap(note[0][static_cast<std::size_t>(k)] - start);
    cost[0][static_cast<std::size_t>(k)] = c;
  }
  for (int i = 1; i < n; ++i) {
    const auto ui = static_cast<std::size_t>(i);
    for (int k = 0; k < ns[ui]; ++k) {
      float best = std::numeric_limits<float>::infinity();
      std::int8_t arg = 0;
      for (int j = 0; j < ns[ui - 1]; ++j) {
        const int d =
            note[ui][static_cast<std::size_t>(k)] - note[ui - 1][static_cast<std::size_t>(j)];
        float c = cost[ui - 1][static_cast<std::size_t>(j)] + bass_leap(d) +
                  bass_rules(role[ui - 1][static_cast<std::size_t>(j)],
                             role[ui][static_cast<std::size_t>(k)], d);
        if (c < best) best = c, arg = static_cast<std::int8_t>(j);
      }
      cost[ui][static_cast<std::size_t>(k)] = best + pen[ui][static_cast<std::size_t>(k)];
      back[ui][static_cast<std::size_t>(k)] = arg;
    }
  }
  const auto last = static_cast<std::size_t>(n - 1);
  int k = 0;
  for (int j = 1; j < ns[last]; ++j) {
    float cj = cost[last][static_cast<std::size_t>(j)],
          ck = cost[last][static_cast<std::size_t>(k)];
    auto unresolved = [](BassRole r) { return r == BassRole::Fifth || r == BassRole::Seventh; };
    if (unresolved(role[last][static_cast<std::size_t>(j)])) cj += 4.0f;  // nothing to resolve into
    if (unresolved(role[last][static_cast<std::size_t>(k)])) ck += 4.0f;
    if (cj < ck) k = j;
  }
  for (int i = n - 1; i >= 0; --i) {
    bass[static_cast<std::size_t>(i)] =
        note[static_cast<std::size_t>(i)][static_cast<std::size_t>(k)];
    k = back[static_cast<std::size_t>(i)][static_cast<std::size_t>(k)];
  }
}

void VoicingEngine::viterbi(int n, const Params& p, const Voicing* previous,
                            std::span<Voicing> out) {
  for (int k = 0; k < n_cand_[0]; ++k) {
    const Voicing& v = cand_[0][static_cast<std::size_t>(k)];
    float c = unary_cost(v, p);
    if (previous && previous->count) c += pair_cost(*previous, v, p);
    cost_[0][static_cast<std::size_t>(k)] = c;
    back_[0][static_cast<std::size_t>(k)] = -1;
  }
  for (int i = 1; i < n; ++i) {
    const auto& prev = cand_[static_cast<std::size_t>(i - 1)];
    for (int k = 0; k < n_cand_[static_cast<std::size_t>(i)]; ++k) {
      const Voicing& v = cand_[static_cast<std::size_t>(i)][static_cast<std::size_t>(k)];
      float best = std::numeric_limits<float>::infinity();
      std::int16_t arg = 0;
      for (int j = 0; j < n_cand_[static_cast<std::size_t>(i - 1)]; ++j) {
        const float c = cost_[static_cast<std::size_t>(i - 1)][static_cast<std::size_t>(j)] +
                        pair_cost(prev[static_cast<std::size_t>(j)], v, p);
        if (c < best) best = c, arg = static_cast<std::int16_t>(j);
      }
      cost_[static_cast<std::size_t>(i)][static_cast<std::size_t>(k)] = best + unary_cost(v, p);
      back_[static_cast<std::size_t>(i)][static_cast<std::size_t>(k)] = arg;
    }
  }
  int k = 0;
  for (int j = 1; j < n_cand_[static_cast<std::size_t>(n - 1)]; ++j)
    if (cost_[static_cast<std::size_t>(n - 1)][static_cast<std::size_t>(j)] <
        cost_[static_cast<std::size_t>(n - 1)][static_cast<std::size_t>(k)])
      k = j;
  for (int i = n - 1; i >= 0; --i) {
    out[static_cast<std::size_t>(i)] =
        cand_[static_cast<std::size_t>(i)][static_cast<std::size_t>(k)];
    k = back_[static_cast<std::size_t>(i)][static_cast<std::size_t>(k)];
  }
}

int VoicingEngine::voice(std::span<const Chord> chords, int tonic, const Params& p,
                         std::span<Voicing> out, const Voicing* previous,
                         std::span<const ChordOverride> overrides) {
  const int n =
      static_cast<int>(std::min({chords.size(), out.size(), static_cast<std::size_t>(kMaxChords)}));
  if (n == 0) return 0;
  // Bass line first: written bass, or a planned/pinned inversion.
  std::array<int, kMaxChords> bass{};
  plan_bass(chords.first(static_cast<std::size_t>(n)), tonic, p, previous, overrides,
            std::span<int>(bass.data(), static_cast<std::size_t>(n)));

  for (int i = 0; i < n; ++i) {
    auto& cands = cand_[static_cast<std::size_t>(i)];
    int m = generate(chords[static_cast<std::size_t>(i)], tonic, p, cands);
    for (int k = 0; k < m; ++k) {
      Voicing& v = cands[static_cast<std::size_t>(k)];
      v.bass = static_cast<std::int8_t>(bass[static_cast<std::size_t>(i)]);
      // The bass must stay below the voicing; drop candidates that collide with it.
      if (v.notes[0] <= v.bass || !satisfies_low_interval_limits(v, p.limits)) {
        cands[static_cast<std::size_t>(k)] = cands[static_cast<std::size_t>(--m)];
        --k;
      }
    }
    if (m == 0) {  // nothing fits above this bass: keep the raw candidates, bass an octave lower
      m = generate(chords[static_cast<std::size_t>(i)], tonic, p, cands);
      const int lower = std::max(0, bass[static_cast<std::size_t>(i)] - 12);
      for (int k = 0; k < m; ++k)
        cands[static_cast<std::size_t>(k)].bass = static_cast<std::int8_t>(lower);
    }
    n_cand_[static_cast<std::size_t>(i)] = m;
  }
  viterbi(n, p, previous, out);
  // Inversion shifts: pin each shifted chord to its planned voicing moved by `shift`
  // inversions, then re-plan so the neighbours lead into and out of it.
  bool shifted = false;
  for (int i = 0; i < n && static_cast<std::size_t>(i) < overrides.size(); ++i) {
    const int s = std::clamp<int>(overrides[static_cast<std::size_t>(i)].shift, -4, 4);
    if (s == 0) continue;
    Voicing v = rotate(out[static_cast<std::size_t>(i)], s);
    if (v.notes[0] <= v.bass) v.bass = static_cast<std::int8_t>(std::max(0, v.bass - 12));
    cand_[static_cast<std::size_t>(i)][0] = v;
    n_cand_[static_cast<std::size_t>(i)] = 1;
    shifted = true;
  }
  if (shifted) viterbi(n, p, previous, out);
  return n;
}

}  // namespace chordgen::voicing
