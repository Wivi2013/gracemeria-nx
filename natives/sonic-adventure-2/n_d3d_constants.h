#pragma once

#include "../sa2_hot_common.h"

namespace sa2::hot::d3d_constants {

struct Plan {
  uint32_t dst, src, mask;
  uint64_t bytes;
};

inline Plan PlanOf(const PPCContext& c, uint32_t first, uint32_t mask_offset) {
  return {(((c.r4.u32 + first) << 4) + c.r3.u32) & ~15u, c.r5.u32, c.r3.u32 + mask_offset, uint64_t(c.r6.u32) * 16};
}

inline bool Upload(PPCContext& ctx, uint8_t* base, uint32_t first, uint32_t mask_offset) {
  if (ctx.r6.u64 >> 32) return false;
  const Plan p = PlanOf(ctx, first, mask_offset);
  if (p.bytes) {
    if (uint64_t(p.dst) + p.bytes > 0x100000000ull || uint64_t(p.src) + p.bytes > 0x100000000ull) return false;
    if (PhysOff(p.dst) != PhysOff(uint32_t(p.dst + p.bytes - 1)) ||
        PhysOff(p.src) != PhysOff(uint32_t(p.src + p.bytes - 1)))
      return false;
    if (p.src < p.dst + p.bytes && p.dst < p.src + p.bytes) return false;
    std::memcpy(Raw(base, p.dst), Raw(base, p.src), size_t(p.bytes));
    Card(base, p.dst, uint32_t(p.bytes));
  }
  uint64_t m;
  std::memcpy(&m, Raw(base, p.mask), 8);
  m = __builtin_bswap64(__builtin_bswap64(m) | ctx.r7.u64);
  std::memcpy(Raw(base, p.mask), &m, 8);
  Card(base, p.mask, 8);
  return true;
}

inline void WritesOf(const PPCContext& c, Writes& w, uint32_t first, uint32_t mask_offset) {
  const Plan p = PlanOf(c, first, mask_offset);
  if (p.bytes) {
    if (p.bytes > Writes::kMaxBytes) {
      w.overflow = true;
      return;
    }
    w.Add(p.dst, uint32_t(p.bytes));
  }
  w.Add(p.mask, 8);
}

}

namespace sa2::hot::n_8255D990 {
inline bool Native(PPCContext& ctx, uint8_t* base) { return d3d_constants::Upload(ctx, base, 376, 8); }
inline void Writes(const PPCContext& c, const uint8_t*, sa2::hot::Writes& w) {
  d3d_constants::WritesOf(c, w, 376, 8);
}
}

namespace sa2::hot::n_8255D8B8 {
inline bool Native(PPCContext& ctx, uint8_t* base) { return d3d_constants::Upload(ctx, base, 120, 0); }
inline void Writes(const PPCContext& c, const uint8_t*, sa2::hot::Writes& w) {
  d3d_constants::WritesOf(c, w, 120, 0);
}
}
