#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace banjo::display_sync {

inline uint64_t CapRefreshes(uint64_t frame_ns, uint64_t period_ns, bool timed) {
  const double ratio = double(frame_ns) / double(period_ns);
  const uint64_t refreshes = std::max<uint64_t>(1, uint64_t(std::llround(ratio)));
  if (timed && ratio > 1.0 && std::abs(ratio - double(refreshes)) > 0.05)
    return 0;
  return refreshes;
}

}
