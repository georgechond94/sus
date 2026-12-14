// Turns a host's per-block transport readings into the contiguous blocks the Player needs
// (ADR 0016). Hosts like Max report the position rounded to the scheduler tick, so reading it
// raw every block gives tiny gaps and overlaps that the Player would treat as jumps
// (release everything, chase). Instead, while playing, each block starts exactly where the
// last one ended and its end follows the host: drift is absorbed by stretching or shrinking
// the block, never by a gap. A reading further off than `jump_beats` is a real relocation.
#pragma once

#include <algorithm>
#include <cmath>

#include "device/player.hpp"

namespace chordgen::device {

class HostClock {
 public:
  explicit HostClock(double jump_beats = 0.5) : jump_(jump_beats) {}

  // `host_beats`: the host's position at the block start; `block_beats`: the block's length
  // at the current tempo.
  Transport next(double host_beats, double block_beats, bool playing, double tempo_bpm) {
    Transport t;
    t.playing = playing;
    t.tempo_bpm = tempo_bpm;
    const double host_end = host_beats + block_beats;
    if (playing && playing_ && std::abs(host_beats - end_) < jump_) {
      t.begin = end_;
      // Follow the host, but never stand still or run more than twice the nominal speed.
      t.end = std::clamp(host_end, t.begin + 0.5 * block_beats, t.begin + 2.0 * block_beats);
    } else {
      t.begin = host_beats;
      t.end = host_end;
    }
    playing_ = playing;
    end_ = t.end;
    return t;
  }

 private:
  double jump_;
  bool playing_ = false;
  double end_ = 0.0;
};

}  // namespace chordgen::device
