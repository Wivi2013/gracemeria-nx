#pragma once
#include <algorithm>
#include <cstdint>

namespace rex::memory {

struct AllocRangePages {
  bool ok = false;
  const char *why = nullptr;
  uint32_t low_address = 0, high_address = 0;
  uint32_t low_page = 0, high_page = 0;
};

inline AllocRangePages AllocRangePagesOf(uint32_t heap_base, uint32_t heap_size, uint32_t page_shift,
                                         uint32_t table_pages, uint32_t low, uint32_t high, uint32_t alignment,
                                         bool exact) {
  AllocRangePages r;
  const auto align_up = [](uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); };
  const uint32_t heap_last = heap_base + (heap_size - 1);
  r.low_address = std::max(heap_base, align_up(low, alignment));
  r.high_address = std::min(heap_last, exact ? high : align_up(high, alignment));
  if (r.high_address < r.low_address || table_pages == 0) {
    r.why = "range";
    return r;
  }
  r.low_page = (r.low_address - heap_base) >> page_shift;
  if (exact) {
    const uint64_t pages_through_high = (uint64_t(r.high_address) - heap_base + 1) >> page_shift;
    if (pages_through_high == 0) {
      r.why = "range";
      return r;
    }
    r.high_page = uint32_t(pages_through_high - 1);
  } else {
    r.high_page = (r.high_address - heap_base) >> page_shift;
  }
  r.low_page = std::min(table_pages - 1, r.low_page);
  r.high_page = std::min(table_pages - 1, r.high_page);
  if (r.high_page < r.low_page) {
    r.why = "page range";
    return r;
  }
  r.ok = true;
  return r;
}

}
