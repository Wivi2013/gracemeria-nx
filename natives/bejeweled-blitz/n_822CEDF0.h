#pragma once
#include <cstring>

#include "../bejeweledblitz_hot_common.h"

namespace bejeweledblitz::hot::n_822CEDF0 {

inline bool Native(PPCContext& ctx, uint8_t* base) {
  const uint32_t dst = ctx.r3.u32, src = ctx.r4.u32, n = ctx.r5.u32;
  if (n == 0 || dst == src) return true;
  if (uint64_t(dst) + n > 0x100000000ull || uint64_t(src) + n > 0x100000000ull) return false;
  if (((dst ^ src) & 0x80000000u) && (uint32_t(dst - src) < n || uint32_t(src - dst) < n)) return false;
  std::memmove(Raw(base, dst), Raw(base, src), n);
  return true;
}

inline void Writes(const PPCContext& ctx, const uint8_t*, bejeweledblitz::hot::Writes& w) {
  w.Add(ctx.r3.u32, ctx.r5.u32);
}

}
