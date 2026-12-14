// A fixed-size single-producer single-consumer queue: wait-free, no allocation after
// construction. Used for MIDI between Max's scheduler and the audio thread.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>

namespace chordgen::device {

template <typename T, std::size_t N>
class Spsc {
 public:
  bool push(const T& v) {  // producer; false when full (the item is dropped)
    const auto w = w_.load(std::memory_order_relaxed);
    const auto next = (w + 1) % N;
    if (next == r_.load(std::memory_order_acquire)) return false;
    buf_[w] = v;
    w_.store(next, std::memory_order_release);
    return true;
  }
  bool pop(T& v) {  // consumer
    const auto r = r_.load(std::memory_order_relaxed);
    if (r == w_.load(std::memory_order_acquire)) return false;
    v = buf_[r];
    r_.store((r + 1) % N, std::memory_order_release);
    return true;
  }

 private:
  std::array<T, N> buf_{};
  std::atomic<std::size_t> w_{0}, r_{0};
};

}  // namespace chordgen::device
