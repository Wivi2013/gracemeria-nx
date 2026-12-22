#pragma once

#include <cstdint>

namespace renut::gpu {

constexpr uint64_t OcclusionGameSamples(uint64_t a, uint64_t b, uint64_t own) {
  const uint64_t all = b >= a ? b - a : 0;
  return all >= own ? all - own : 0;
}

constexpr uint64_t OcclusionOwnSamples(uint64_t begin, uint64_t end) { return end >= begin ? end - begin : 0; }

}
