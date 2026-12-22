#pragma once

#include <cstdint>

namespace renut::gpu {

struct FetchFilterOverrides {
  uint32_t slots = 0;
  uint32_t clear[32] = {};
  uint32_t set[32] = {};
  uint32_t conflicts = 0;
  uint32_t fetched = 0xFFFFFFFFu;

  bool Empty() const { return slots == 0; }
  uint32_t Apply(uint32_t r, uint32_t word3) const {
    return (slots >> r) & 1u ? (word3 & ~clear[r]) | set[r] : word3;
  }
};

FetchFilterOverrides ScanFetchFilters(const uint8_t *container);

void MergeFetchFilters(FetchFilterOverrides &into, const FetchFilterOverrides &from);

}
