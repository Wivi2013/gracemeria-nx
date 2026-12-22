#pragma once

#include "../sa2_hot_common.h"

namespace sa2::hot::n_alpha_rescale {

inline void Native(PPCContext& ctx, uint8_t* base) {
  ctx.fpscr.disableFlushMode();
  PPCRegister temp{};
  temp.u32 = REX_RO_U32(0x82001630, 0x00000000);
  const double zero = double(temp.f32);
  temp.u32 = REX_RO_U32(0x820018B8, 0x3F800000);
  const double one = double(temp.f32);
  double f11 = ctx.f11.f64, f12 = ctx.f12.f64, f13 = ctx.f13.f64;
  uint32_t rec = ctx.r3.u32 + 12;
  for (int k = 0; k < 16; ++k, rec += 16) {
    f13 = double(REX_LOAD_D_F32(rec, 0));
    if (f13 == zero) {
      temp.f32 = float(zero);
      REX_STORE_D_U32(rec, -12, temp.u32);
      REX_STORE_D_U32(rec, -8, temp.u32);
      REX_STORE_D_U32(rec, -4, temp.u32);
    } else if (f13 < one) {
      const double c0 = double(REX_LOAD_D_F32(rec, -12));
      f11 = REX_FDIVS(one, f13);
      const double p0 = REX_FMULS(c0, f11);
      f12 = c0 < f13 ? p0 : one;
      const double c1 = double(REX_LOAD_D_F32(rec, -8));
      temp.f32 = float(f12);
      REX_STORE_D_U32(rec, -12, temp.u32);
      const double p1 = REX_FMULS(c1, f11);
      f12 = c1 < f13 ? p1 : one;
      const double c2 = double(REX_LOAD_D_F32(rec, -4));
      temp.f32 = float(f12);
      REX_STORE_D_U32(rec, -8, temp.u32);
      const double p2 = REX_FMULS(c2, f11);
      temp.f32 = float(c2 < f13 ? p2 : one);
      REX_STORE_D_U32(rec, -4, temp.u32);
    } else {
      continue;
    }
#if !defined(REX_STORE_CARDS_OFF)
    Card(base, rec - 12, 9);
#endif
  }
  ctx.f9.f64 = zero;
  ctx.f10.f64 = one;
  ctx.f11.f64 = f11;
  ctx.f12.f64 = f12;
  ctx.f13.f64 = f13;
  ctx.r3.s64 = 0;
  ctx.r9.s64 = -2113929216;
  ctx.r10.s64 = -2113929216;
}

}
