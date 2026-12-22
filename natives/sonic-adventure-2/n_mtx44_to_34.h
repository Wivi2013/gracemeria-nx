#pragma once

#include "../sa2_hot_common.h"
#include "../../../generated/hot/n_82146DD8.h"

namespace sa2::hot::n_mtx44_to_34 {

inline void Native(PPCContext& ctx, uint8_t* base) {
  const uint32_t src = ctx.r3.u32, dst = ctx.r4.u32;
  if (dst == 0) return;
  const uint64_t s = src, d = dst;
  if (d < s + 60 && s < d + 48) {
    ::sa2::hot::n_82146DD8::Native(ctx, base);
    return;
  }
  uint32_t w[12];
  for (int k = 0; k < 12; ++k) w[k] = Ld32(base, src + 16 * (k % 4) + 4 * (k / 4));
  uint8_t* p = Raw(base, dst);
  for (int k = 0; k < 12; ++k) {
    const uint32_t v = __builtin_bswap32(rex::ppc::QuietSingleBits(w[k]));
    std::memcpy(p + 4 * k, &v, 4);
  }
  Card(base, dst, 48);
  ctx.f13.f64 = rex::ppc::SingleToDoublePure(w[1]);
  ctx.f12.f64 = rex::ppc::SingleToDoublePure(w[2]);
  ctx.f11.f64 = rex::ppc::SingleToDoublePure(w[3]);
  ctx.f10.f64 = rex::ppc::SingleToDoublePure(w[4]);
  ctx.f9.f64 = rex::ppc::SingleToDoublePure(w[5]);
  ctx.f8.f64 = rex::ppc::SingleToDoublePure(w[6]);
  ctx.f7.f64 = rex::ppc::SingleToDoublePure(w[7]);
  ctx.f6.f64 = rex::ppc::SingleToDoublePure(w[8]);
  ctx.f5.f64 = rex::ppc::SingleToDoublePure(w[9]);
  ctx.f4.f64 = rex::ppc::SingleToDoublePure(w[10]);
  ctx.f3.f64 = rex::ppc::SingleToDoublePure(w[11]);
}

}
