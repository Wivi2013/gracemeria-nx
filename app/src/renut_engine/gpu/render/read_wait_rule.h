#pragma once

#include <cstdint>

namespace renut::gpu {

constexpr int64_t kReadWaitWindowMs = 2000;

constexpr bool ReadWaitWanted(bool on, uint32_t bytes, int64_t now_ms, int64_t last_export_ms,
                              int64_t window_ms = kReadWaitWindowMs) {
  if (!on || !bytes || window_ms <= 0)
    return false;
  const int64_t age = now_ms - last_export_ms;
  return age >= 0 && age <= window_ms;
}

}
