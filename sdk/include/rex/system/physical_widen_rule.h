#pragma once

#include <cstdint>

namespace rex::system {

struct PhysicalWidenWindow {
  uint32_t low = 0;
  uint32_t high = 0;
};

inline int PhysicalWidenWindows(bool on, uint32_t heap_base, uint32_t heap_size, uint32_t window_low,
                                uint32_t window_high, uint32_t size, PhysicalWidenWindow out[2]) {
  if (!on || !out || heap_size == 0 || size == 0 || size > heap_size) return 0;
  const uint64_t heap_last = uint64_t(heap_base) + (heap_size - 1);
  if (heap_last > 0xFFFFFFFFull) return 0;
  if (window_low < heap_base || window_high > heap_last || window_low > window_high) return 0;
  int n = 0;
  if (window_low > heap_base && uint64_t(window_high) - heap_base + 1 >= size) {
    out[n].low = heap_base;
    out[n].high = window_high;
    ++n;
  }
  if (window_low > heap_base || window_high < heap_last) {
    out[n].low = heap_base;
    out[n].high = uint32_t(heap_last);
    ++n;
  }
  return n;
}

}
