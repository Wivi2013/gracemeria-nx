#pragma once

#include "../sa2_hot_common.h"
#include "../../../generated/hot/n_82146E48.h"

namespace sa2::hot::n_mtx34_to_44 {

inline void Native(PPCContext& ctx, uint8_t* base) {
  const uint32_t src = ctx.r4.u32, dst = ctx.r3.u32;
  if (src == 0) return;
  const uint64_t s = src, d = dst;
  if (d < s + 48 && s < d + 64) {
    ::sa2::hot::n_82146E48::Native(ctx, base);
    return;
  }
  uint32_t m[12];
  for (int i = 0; i < 12; ++i) m[i] = Ld32(base, src + 4 * i);
  uint32_t out[16];
  for (int c = 0; c < 4; ++c) {
    for (int r = 0; r < 3; ++r) out[4 * c + r] = rex::ppc::QuietSingleBits(m[4 * r + c]);
    out[4 * c + 3] = rex::ppc::QuietSingleBits(c == 3 ? 0x3F800000u : 0u);
  }
  uint8_t* p = Raw(base, dst);
  for (int i = 0; i < 16; ++i) {
    const uint32_t v = __builtin_bswap32(out[i]);
    std::memcpy(p + 4 * i, &v, 4);
  }
  Card(base, dst, 64);
  ctx.f12.f64 = rex::ppc::SingleToDoublePure(m[2]);
  ctx.f11.f64 = rex::ppc::SingleToDoublePure(m[3]);
  ctx.f10.f64 = rex::ppc::SingleToDoublePure(m[4]);
  ctx.f9.f64 = rex::ppc::SingleToDoublePure(m[5]);
  ctx.f8.f64 = rex::ppc::SingleToDoublePure(m[6]);
  ctx.f7.f64 = rex::ppc::SingleToDoublePure(m[7]);
  ctx.f6.f64 = rex::ppc::SingleToDoublePure(m[8]);
  ctx.f5.f64 = rex::ppc::SingleToDoublePure(m[9]);
  ctx.f4.f64 = rex::ppc::SingleToDoublePure(m[10]);
  ctx.f3.f64 = rex::ppc::SingleToDoublePure(m[11]);
  ctx.f13.f64 = rex::ppc::SingleToDoublePure(0x3F800000u);
  ctx.r10.s64 = int64_t(-2112946176) + -21952;
}

}
