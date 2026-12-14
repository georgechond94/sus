// Lock-free triple buffer: one writer thread, one reader thread. The writer fills
// write_buffer() and publishes it; the reader takes the newest published value when it
// chooses. Neither side ever waits, and a value being read is never written.
#pragma once

#include <array>
#include <atomic>

namespace chordgen::device {

template <class T>
class TripleBuffer {
 public:
  // Writer side. `flags` (small, >= 0) travel with the value: the reader can see them before
  // taking it (e.g. to choose when to switch).
  T& write_buffer() { return buf_[static_cast<std::size_t>(write_)]; }
  void publish(int flags = 0) {
    const int prev =
        middle_.exchange(write_ | kFresh | (flags << kFlagShift), std::memory_order_acq_rel);
    write_ = prev & kIndex;
  }

  // Reader side. fresh(): a newer value is waiting. take(): switch to it (returns false if
  // there was none). read_buffer() stays valid until the next take().
  bool fresh() const { return (middle_.load(std::memory_order_acquire) & kFresh) != 0; }
  // The flags the waiting value was published with (0 when none is waiting).
  int fresh_flags() const {
    const int m = middle_.load(std::memory_order_acquire);
    return (m & kFresh) != 0 ? m >> kFlagShift : 0;
  }
  bool take() {
    if (!fresh()) return false;
    const int prev = middle_.exchange(read_, std::memory_order_acq_rel);  // flags cleared
    read_ = prev & kIndex;
    return true;
  }
  const T& read_buffer() const { return buf_[static_cast<std::size_t>(read_)]; }

 private:
  static constexpr int kIndex = 3, kFresh = 4, kFlagShift = 3;
  std::array<T, 3> buf_{};
  int write_ = 0, read_ = 1;
  std::atomic<int> middle_{2};
};

}  // namespace chordgen::device
