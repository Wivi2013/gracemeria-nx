#pragma once

#include "../sa2_hot_common.h"

namespace sa2::hot::n_827EF8B0 {

inline bool Native(PPCContext& ctx, uint8_t* base) {
  if (ctx.r5.u64 >> 32) return false;
  const uint32_t dst = ctx.r3.u32, src = ctx.r4.u32, n = ctx.r5.u32;
  if (dst == src || n == 0) return true;
  if (uint64_t(dst) + n > 0x100000000ull || uint64_t(src) + n > 0x100000000ull) return false;
  const bool overlap = dst < src ? src - dst < n : dst - src < n;
  if (overlap) {
    const bool forward = int32_t(dst) < int32_t(src);
    if (forward != (dst < src)) return false;
  }
  std::memmove(Raw(base, dst), Raw(base, src), n);
  Card(base, dst, n);
  return true;
}

inline void Writes(const PPCContext& ctx, const uint8_t*, sa2::hot::Writes& w) { w.Add(ctx.r3.u32, ctx.r5.u32); }

}
