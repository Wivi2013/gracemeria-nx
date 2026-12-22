#pragma once

#include <cstddef>
#include <cstdint>

namespace renut::gpu {

inline size_t UploadChunkFallbacks(uint64_t size, uint64_t min_size, uint64_t out[4]) {
  constexpr uint64_t mb = uint64_t(1) << 20;
  const uint64_t floor = min_size > mb ? min_size : mb;
  const uint64_t rounded = (floor + mb - 1) & ~(mb - 1);
  const uint64_t candidates[4] = {8 * mb, 4 * mb, rounded, min_size};
  size_t n = 0;
  for (uint64_t c : candidates) {
    if (c == 0 || c >= size || c < min_size)
      continue;
    bool repeated = false;
    for (size_t i = 0; i < n; ++i)
      repeated = repeated || out[i] == c;
    if (!repeated)
      out[n++] = c;
  }
  return n;
}

}
