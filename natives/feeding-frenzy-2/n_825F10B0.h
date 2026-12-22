#pragma once

#include "../feedingfrenzy2_hot_common.h"

namespace feedingfrenzy2::hot::n_825F10B0 {

inline bool Native(PPCContext& ctx, uint8_t* base) {
  if (ctx.r5.u64 >> 32) return false;
  const uint32_t dst = ctx.r3.u32, n = ctx.r5.u32;
  if (n == 0) return true;
  if (uint64_t(dst) + n > 0x100000000ull) return false;
  std::memset(Raw(base, dst), int(ctx.r4.u8), n);
  return true;
}

inline void Writes(const PPCContext& ctx, const uint8_t*, feedingfrenzy2::hot::Writes& w) { w.Add(ctx.r3.u32, ctx.r5.u32); }

}
