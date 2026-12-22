#pragma once

#include <cstdint>

namespace renut::gpu {

inline uint32_t ContainedOffsetOf(uintptr_t copy_src, uintptr_t copy_end, uint32_t copy_offset, uintptr_t src,
                                  uint32_t size, uint32_t align_mask = 15u) {
  if (align_mask != 3u && align_mask != 7u)
    align_mask = 15u;
  if (!src || !copy_src || copy_end != src + size || copy_src > src || ((src - copy_src) & align_mask) != 0)
    return UINT32_MAX;
  const uintptr_t into = src - copy_src;
  if (into > uintptr_t(UINT32_MAX - copy_offset))
    return UINT32_MAX;
  return copy_offset + uint32_t(into);
}

struct ConstCompareRate {
  uint32_t seen = 0, same = 0, tick = 0;
  bool skip = false;
};
inline bool ConstCompareSkip(ConstCompareRate &r) {
  return r.skip && (++r.tick & 31u) != 0;
}
inline void ConstCompareNote(ConstCompareRate &r, bool same) {
  ++r.seen;
  r.same += same ? 1u : 0u;
  if (r.seen >= 1024u) {
    r.skip = r.same * 10u < r.seen;
    r.seen = r.same = 0;
  }
}

inline bool MeshFillOther(bool first_free, bool other_free, uint64_t first_proven, uint64_t other_proven) {
  return !first_free && (other_free || other_proven < first_proven);
}

}
