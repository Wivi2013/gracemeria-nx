#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>

namespace renut::gpu {

struct KickRange {
  uint32_t physical = 0, size = 0;
  size_t offset = 0;
};

inline size_t KickRangeOffset(const KickRange *ranges, size_t n, uint32_t physical, size_t bytes) {
  if (!ranges || !n)
    return SIZE_MAX;
  size_t lo = 0, hi = n;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    if (ranges[mid].physical <= physical)
      lo = mid + 1;
    else
      hi = mid;
  }
  if (lo == 0)
    return SIZE_MAX;
  const KickRange &r = ranges[lo - 1];
  const uint32_t into = physical - r.physical;
  if (into > r.size || bytes > size_t(r.size - into))
    return SIZE_MAX;
  return r.offset + into;
}

inline uint64_t EvictTargetBytes(uint64_t cache_bytes, uint64_t cap) {
  const uint64_t eighth = cap / 8;
  const uint64_t under_cap = cap - eighth;
  if (cache_bytes > under_cap)
    return under_cap;
  return cache_bytes > eighth ? cache_bytes - eighth : 0;
}

inline bool CoversHalf(uintptr_t lo, uintptr_t hi, uintptr_t a_lo, uintptr_t a_hi) {
  if (hi <= lo || a_hi <= a_lo)
    return false;
  const uintptr_t a = a_lo > lo ? a_lo : lo, b = a_hi < hi ? a_hi : hi;
  if (b <= a)
    return false;
  return uint64_t(b - a) >= uint64_t(hi - lo) / 2;
}

inline bool RefusedRecently(uint64_t refused_frame, uint64_t frame, uint64_t window) {
  return refused_frame != UINT64_MAX && frame >= refused_frame && frame - refused_frame < window;
}

inline uint64_t WrittenBackoffFrames(uint32_t streak, uint32_t min_streak, uint64_t first, uint64_t max) {
  if (streak < min_streak || first == 0 || max == 0)
    return 0;
  uint64_t frames = first;
  for (uint32_t i = min_streak; i < streak && frames < max; ++i)
    frames *= 2;
  return frames < max ? frames : max;
}

inline bool OverlapCheckWanted(uint64_t bytes, uint64_t min_bytes, uint64_t cache_bytes, uint64_t cap, uint64_t pct,
                               uint64_t frame, uint64_t evict_last_frame, int64_t pressure_frames) {
  if (bytes >= min_bytes || cache_bytes + bytes > cap)
    return true;
  const bool evicting = pressure_frames < 0 || (evict_last_frame != 0 && frame >= evict_last_frame &&
                                                frame - evict_last_frame < uint64_t(pressure_frames));
  return evicting && cache_bytes * 100 >= cap * pct;
}

template <typename List, typename T>
inline void AppendUnseen(List &list, const T *found, size_t n, size_t lookback) {
  if (!found)
    return;
  const size_t tail = list.size() > lookback ? list.size() - lookback : 0;
  for (size_t i = 0; i < n; ++i) {
    bool seen = false;
    for (size_t j = tail; j < list.size() && !seen; ++j)
      seen = list[j] == found[i];
    if (!seen)
      list.push_back(found[i]);
  }
}

inline bool KickFetchRange(uint32_t index, uint32_t first_stream, uint32_t w0, uint32_t w1, uint32_t lead,
                           std::pair<uint32_t, uint32_t> &out) {
  if (index < first_stream && (w0 & 3u) != 3u)
    return false;
  uint32_t va = w0 & ~3u, size = w1 & 0x3FFFFFCu;
  if (!va || !size || va >= 0x20000000u)
    return false;
  if (va >= lead) {
    va -= lead;
    size += lead;
  }
  out = {va, size};
  return true;
}

template <typename List, typename T>
inline bool AppendUnseenCapped(List &list, const T *found, size_t n, size_t lookback, size_t cap) {
  if (list.size() >= cap)
    return !found || n == 0;
  AppendUnseen(list, found, n, lookback);
  if (list.size() <= cap)
    return true;
  list.resize(cap);
  return false;
}

}

namespace renut::gpu {

constexpr uint32_t kVolatileChanges = 8, kVolatileProbe = 16;

inline bool VolatileStreamSkip(bool on, uint32_t changes, uint32_t seen) {
  return on && changes >= kVolatileChanges && seen % kVolatileProbe != 0;
}

inline uint32_t VolatileChangesAfter(uint32_t changes, bool held) {
  return held ? 0u : (changes < 255u ? changes + 1u : changes);
}

inline bool HandOverSizeEnough(uint32_t width, uint32_t height, int64_t min_texels) {
  return min_texels <= 0 || uint64_t(width) * uint64_t(height) >= uint64_t(min_texels);
}

}
