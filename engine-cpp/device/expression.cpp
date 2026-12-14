#include "device/expression.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace chordgen::device {

namespace {

using E = Extension;
using Q = Quality;

struct Step {
  Q quality;
  ExtensionSet exts;
};
using Table = std::array<Step, kTensionLevels>;  // [0] unused: level 0 is the chord as written

// triad -> 7th -> 9th -> 13th -> altered (ADR 0022). 13ths and 11ths imply the 9th.
constexpr Table kMajor = {{{Q::Maj7, {}},
                           {Q::Maj7, {}},
                           {Q::Maj7, {E::N9}},
                           {Q::Maj7, {E::N13}},
                           {Q::Maj7, {E::N13, E::S11}}}};  // lydian
constexpr Table kDominant = {{{Q::Dom7, {}},
                              {Q::Dom7, {}},
                              {Q::Dom7, {E::N9}},
                              {Q::Dom7, {E::N13}},
                              {Q::Dom7, {E::B9, E::B13}}}};  // altered
constexpr Table kSus = {{{Q::Dom7Sus4, {}},
                         {Q::Dom7Sus4, {}},
                         {Q::Dom7Sus4, {E::N9}},
                         {Q::Dom7Sus4, {E::N13}},
                         {Q::Dom7Sus4, {E::B9, E::B13}}}};  // phrygian
constexpr Table kMinor = {{{Q::Min7, {}},
                           {Q::Min7, {}},
                           {Q::Min7, {E::N9}},
                           {Q::Min7, {E::N11}},
                           {Q::Min7, {E::N11, E::N13}}}};  // dorian
constexpr Table kMinMaj = {{{Q::MinMaj7, {}},
                            {Q::MinMaj7, {}},
                            {Q::MinMaj7, {E::N9}},
                            {Q::MinMaj7, {E::N11}},
                            {Q::MinMaj7, {E::N11, E::N13}}}};
constexpr Table kHalfDim = {{{Q::M7b5, {}},
                             {Q::M7b5, {}},
                             {Q::M7b5, {E::N9}},
                             {Q::M7b5, {E::N11}},
                             {Q::M7b5, {E::N11, E::B13}}}};
constexpr Table kDim7 = {{{Q::Dim7, {}},
                          {Q::Dim7, {}},
                          {Q::Dim7, {E::N9}},
                          {Q::Dim7, {E::N11}},
                          {Q::Dim7, {E::N11, E::B13}}}};
constexpr Table kMaj6 = {{{Q::Maj6, {}},
                          {Q::Maj6, {}},
                          {Q::Maj6, {E::Add9}},
                          {Q::Maj6, {E::Add9, E::S11}},
                          {Q::Maj6, {E::Add9, E::S11}}}};
constexpr Table kMin6 = {{{Q::Min6, {}},
                          {Q::Min6, {}},
                          {Q::Min6, {E::Add9}},
                          {Q::Min6, {E::Add9, E::Add11}},
                          {Q::Min6, {E::Add9, E::Add11}}}};

// nullptr: stays as written (sus2, augmented, power: no upgrade keeps their colour).
const Table* table_for(const Chord& c) {
  switch (c.quality()) {
    case Q::Maj: return is_dominant(c) ? &kDominant : &kMajor;
    case Q::Maj7: return &kMajor;
    case Q::Dom7: return &kDominant;
    case Q::Sus4:
    case Q::Dom7Sus4: return &kSus;
    case Q::Min:
    case Q::Min7: return &kMinor;
    case Q::MinMaj7: return &kMinMaj;
    case Q::Dim:
    case Q::M7b5: return &kHalfDim;
    case Q::Dim7: return &kDim7;
    case Q::Maj6: return &kMaj6;
    case Q::Min6: return &kMin6;
    default: return nullptr;
  }
}

// Extensions of one family (ninths, elevenths, thirteenths) replace each other.
constexpr std::array<ExtensionSet, 3> kFamilies = {ExtensionSet{E::B9, E::N9, E::S9, E::Add9},
                                                   ExtensionSet{E::N11, E::S11, E::Add11},
                                                   ExtensionSet{E::B13, E::N13}};

ExtensionSet only(ExtensionSet s, ExtensionSet family) {
  ExtensionSet out;
  s.for_each([&](Extension e) {
    if (family.contains(e)) out.insert(e);
  });
  return out;
}

}  // namespace

bool is_dominant(const Chord& c) {
  return c.quality() == Q::Dom7 || (c.quality() == Q::Maj && c.degree() == 7);
}

Chord upgrade(const Chord& c, int level) {
  level = std::clamp(level, 0, kTensionLevels - 1);
  const Table* t = table_for(c);
  if (level == 0 || t == nullptr) return c;
  const Step& step = (*t)[static_cast<std::size_t>(level)];
  // Per family: what is written wins, except at the altered level, where the table's
  // alterations replace it. A family the table leaves alone keeps what is written.
  ExtensionSet exts;
  for (const ExtensionSet& fam : kFamilies) {
    const ExtensionSet written = only(c.extensions(), fam);
    const ExtensionSet target = only(step.exts, fam);
    const bool use_target = !target.empty() && (written.empty() || level == kTensionLevels - 1);
    (use_target ? target : written).for_each([&](Extension e) { exts.insert(e); });
  }
  // The 9th is implied by an 11th or 13th; a written altered 9th must not gain a natural one.
  return Chord::make(c.degree(), step.quality, exts, c.bass(), c.duration());
}

Chord tritone_sub(const Chord& c) {
  if (!is_dominant(c)) return c;
  return Chord::make((c.degree() + 6) % 12, Q::Dom7, {}, std::nullopt, c.duration());
}

Chord secondary_dominant(const Chord& c, const Chord& target) {
  switch (target.quality()) {
    case Q::Dim:
    case Q::Dim7:
    case Q::Aug: return c;
    default: break;
  }
  const Chord v7 = Chord::make((target.degree() + 7) % 12, Q::Dom7, {}, std::nullopt, c.duration());
  return c.harmony_equals(v7) ? c : v7;
}

Chord bend_substitute(std::span<const Chord> chords, std::size_t k, int bend, bool loop) {
  if (k >= chords.size() || bend == 0)
    return k < chords.size() ? chords[k] : Chord::make(0, Q::Maj);
  if (bend < 0) return tritone_sub(chords[k]);
  if (k + 1 >= chords.size() && !loop) return chords[k];
  return secondary_dominant(chords[k], chords[(k + 1) % chords.size()]);
}

int tension_level(int mod_value, float depth_percent) {
  const double x = std::clamp(mod_value, 0, 127) / 127.0 * std::clamp(depth_percent, 0.0f, 100.0f) /
                   100.0 * (kTensionLevels - 1);
  return std::clamp(static_cast<int>(std::lround(x)), 0, kTensionLevels - 1);
}

int velocity_level(int velocity) {
  if (velocity <= 40) return 0;
  if (velocity <= 70) return 1;
  if (velocity <= 100) return 2;
  if (velocity <= 118) return 3;
  return 4;
}

}  // namespace chordgen::device
