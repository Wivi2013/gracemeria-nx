#pragma once

#include <atomic>
#include <cstdint>
#include <limits>

namespace rex {

template <typename F>
[[gnu::always_inline]] inline bool LatchedFlag(std::atomic<int8_t>& slot, F&& compute) {
  int8_t v = slot.load(std::memory_order_relaxed);
  if (v == 0) [[unlikely]] {
    v = compute() ? 1 : -1;
    slot.store(v, std::memory_order_relaxed);
  }
  return v > 0;
}

template <typename F>
[[gnu::always_inline]] inline int32_t LatchedInt(std::atomic<int64_t>& slot, F&& compute) {
  int64_t v = slot.load(std::memory_order_relaxed);
  if (v == std::numeric_limits<int64_t>::min()) [[unlikely]] {
    v = int64_t(int32_t(compute()));
    slot.store(v, std::memory_order_relaxed);
  }
  return int32_t(v);
}

}
