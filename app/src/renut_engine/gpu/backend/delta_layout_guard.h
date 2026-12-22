#pragma once

#include <bit>
#include <cstdint>
#include <cstring>

namespace renut::gpu::layout_guard {

constexpr uint32_t kGroups = 64;
constexpr uint32_t kGroupBytes = 64;
constexpr uint32_t kStageBytes = kGroups * kGroupBytes;
constexpr uint32_t kRegionBytes = 2 * kStageBytes;
constexpr uint64_t kNeverChangesAfter = 16384;

inline uint64_t ChangedGroups(const uint8_t *now, const uint8_t *was) {
  uint64_t mask = 0;
  for (uint32_t g = 0; g < kGroups; ++g)
    if (std::memcmp(now + g * kGroupBytes, was + g * kGroupBytes, kGroupBytes) != 0)
      mask |= uint64_t(1) << (63 - g);
  return mask;
}

enum class Result { kNone, kTripped, kNeverChanges, kRetired };

struct Guard {
  uint32_t period = 0;
  uint32_t retire_after = 0;
  const void *device = nullptr;
  bool armed = false;
  uint32_t since = 0;
  uint64_t vs = 0, ps = 0;
  uint64_t marked = 0, changed = 0, looks = 0;
  bool tripped = false, warned = false, retired = false;
  uint64_t unmarked_vs = 0, unmarked_ps = 0;
  alignas(64) uint8_t snap[kRegionBytes];

  Result Note(const void *dev, const uint8_t *region, uint64_t vs_marks, uint64_t ps_marks) {
    if (period == 0 || tripped)
      return Result::kNone;
    if (dev != device || !armed) {
      device = dev;
      armed = true;
      std::memcpy(snap, region, kRegionBytes);
      vs = ps = 0;
      since = 0;
      return Result::kNone;
    }
    vs |= vs_marks;
    ps |= ps_marks;
    if (++since < period)
      return Result::kNone;
    since = 0;
    ++looks;
    const uint64_t cv = ChangedGroups(region, snap), cp = ChangedGroups(region + kStageBytes, snap + kStageBytes);
    marked += uint64_t(std::popcount(vs) + std::popcount(ps));
    changed += uint64_t(std::popcount(cv) + std::popcount(cp));
    const uint64_t uv = cv & ~vs, up = cp & ~ps;
    std::memcpy(snap, region, kRegionBytes);
    vs = ps = 0;
    if (uv | up) {
      tripped = true;
      unmarked_vs = uv;
      unmarked_ps = up;
      return Result::kTripped;
    }
    if (!warned && changed == 0 && marked >= kNeverChangesAfter) {
      warned = true;
      return Result::kNeverChanges;
    }
    if (retire_after != 0 && looks >= retire_after && changed != 0) {
      retired = true;
      period = 0;
      return Result::kRetired;
    }
    return Result::kNone;
  }
  void Fold(const void *dev, uint64_t vs_marks, uint64_t ps_marks) {
    if (period != 0 && armed && dev == device) {
      vs |= vs_marks;
      ps |= ps_marks;
    }
  }
  void Restart(const void *dev) {
    if (dev == device)
      armed = false;
  }
};

}
