#pragma once
#include "../bejeweledblitz_hot_common.h"

namespace bejeweledblitz::hot::n_822CFFE0 {

inline bool Native(PPCContext& ctx, uint8_t* base) {
  const uint8_t* a = Raw(base, ctx.r3.u32);
  const uint8_t* b = Raw(base, ctx.r4.u32);
  for (uint32_t i = 0;; ++i) {
    int64_t ca = a[i], cb = b[i];
    if (cb == 0) {
      ctx.r3.s64 = ca;
      return true;
    }
    if (ca == cb) continue;
    if (cb >= 'A' && cb <= 'Z') cb |= 0x20;
    if (ca >= 'A' && ca <= 'Z') ca |= 0x20;
    if (ca != cb) {
      ctx.r3.s64 = ca - cb;
      return true;
    }
  }
}

inline void Writes(const PPCContext&, const uint8_t*, bejeweledblitz::hot::Writes&) {}

}
