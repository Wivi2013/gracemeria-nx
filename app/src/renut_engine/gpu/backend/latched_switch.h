#pragma once
#include <atomic>
#include <cstdint>

namespace renut::gpu {

template <typename F>
[[gnu::always_inline]] inline bool LatchedSwitch(std::atomic<int8_t> &slot, F &&compute) {
  int8_t v = slot.load(std::memory_order_relaxed);
  if (v == 0) [[unlikely]] {
    v = compute() ? 1 : -1;
    slot.store(v, std::memory_order_relaxed);
  }
  return v > 0;
}

}
