#pragma once
#include <cstring>

#include "../feedingfrenzy2_hot_common.h"

namespace feedingfrenzy2::hot::n_820B00B8 {

inline bool Native(PPCContext& ctx, uint8_t* base) {
  const uint32_t a = ctx.r3.u32, b = ctx.r4.u32, n = ctx.r5.u32;
  if (n == 0) {
    ctx.r3.u64 = 0;
    return true;
  }
  const uint64_t bytes = uint64_t(n) * 2;
  for (const uint32_t p : {a, b}) {
    if (uint64_t(p) + bytes > 0x100000000ull) return false;
    if (p < 0xE0000000u && uint64_t(p) + bytes > 0xE0000000ull) return false;
  }
  const int r = std::memcmp(Raw(base, a), Raw(base, b), size_t(bytes));
  ctx.r3.u64 = r == 0 ? 0 : (r > 0 ? 1 : 0xFFFFFFFFull);
  return true;
}

inline void Writes(const PPCContext&, const uint8_t*, feedingfrenzy2::hot::Writes&) {}

}
