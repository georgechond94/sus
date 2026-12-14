#include "device/recognize.hpp"

#include <algorithm>
#include <array>

#include "voicing/tones.hpp"

namespace chordgen::device {
namespace {

bool has_major_third(Quality q) {
  switch (q) {
    case Quality::Maj:
    case Quality::Aug:
    case Quality::Dom7:
    case Quality::Maj7:
    case Quality::Maj6: return true;
    default: return false;
  }
}

// The extension a pitch `i` semitones above the root adds to quality `q`, if it takes one.
std::optional<Extension> extension_for(int i, Quality q) {
  const bool seventh = is_seventh(q);
  switch (i) {
    case 1: return seventh ? std::optional(Extension::B9) : std::nullopt;
    case 2: return seventh ? Extension::N9 : Extension::Add9;
    case 3: return seventh && has_major_third(q) ? std::optional(Extension::S9) : std::nullopt;
    case 5: return seventh ? Extension::N11 : Extension::Add11;
    case 6: return seventh ? std::optional(Extension::S11) : std::nullopt;
    case 8: return seventh ? std::optional(Extension::B13) : std::nullopt;
    case 9: return seventh ? std::optional(Extension::N13) : std::nullopt;
    default: return std::nullopt;
  }
}

}  // namespace

std::optional<Chord> recognize(std::span<const int> notes, int tonic) {
  if (notes.empty()) return std::nullopt;
  std::array<bool, 12> held{};
  int lowest = 128;
  for (const int n : notes) {
    held[static_cast<std::size_t>(((n % 12) + 12) % 12)] = true;
    lowest = std::min(lowest, n);
  }
  if (std::count(held.begin(), held.end(), true) < 3) return std::nullopt;
  const int bass = ((lowest % 12) + 12) % 12;
  std::optional<Chord> best;
  double best_cost = 1e300;
  for (int root = 0; root < 12; ++root) {
    for (int qi = 0; qi < kNumQualities; ++qi) {
      const auto q = static_cast<Quality>(qi);
      if (q == Quality::Power) continue;
      const auto base = voicing::chord_tones(Chord::make(0, q));
      ExtensionSet exts;
      double cost = 0;
      for (int pc = 0; pc < 12; ++pc) {
        if (!held[static_cast<std::size_t>(pc)]) continue;
        const int i = ((pc - root) % 12 + 12) % 12;
        if (base.has_pc(i)) continue;
        if (const auto e = extension_for(i, q)) {
          exts.insert(*e);
        } else if (pc != bass) {
          cost += 4.0;  // a note this reading cannot explain
        }
      }
      const int degree = ((root - tonic) % 12 + 12) % 12;
      const std::optional<int> slash =
          bass == root ? std::nullopt : std::optional<int>(((bass - tonic) % 12 + 12) % 12);
      std::optional<Chord> c;
      try {
        c = Chord::make(degree, q, exts, slash);
      } catch (const ChordError&) {
        continue;
      }
      const auto tones = voicing::chord_tones(*c);
      for (int t = 0; t < tones.count; ++t) {
        const auto& tone = tones.tones[static_cast<std::size_t>(t)];
        if (held[static_cast<std::size_t>((root + tone.interval) % 12)]) continue;
        switch (tone.role) {
          case voicing::Role::Fifth: cost += 0.3; break;
          case voicing::Role::Root: cost += 1.0; break;
          case voicing::Role::ImpliedNine: break;
          default: cost += tone.required ? 3.0 : 0.5; break;
        }
      }
      if (bass != root) cost += tones.has_pc(bass - root) ? 0.8 : 1.5;
      cost += 0.25 * exts.size();
      if (cost < best_cost - 1e-9) {
        best_cost = cost;
        best = c;
      }
    }
  }
  return best;
}

}  // namespace chordgen::device
