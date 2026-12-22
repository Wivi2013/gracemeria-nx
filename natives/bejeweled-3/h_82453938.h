#pragma once

namespace bejeweled3::hot::h_82453938 {

inline void Native(PPCContext& ctx, uint8_t* base) {
  REX_FUNC_PROLOGUE();
  const uint32_t r31 = ctx.r3.u32;
  REX_CHAIN_STORE(REX_STORE_U32(ctx.r1.u32 - 240u, ctx.r1.u32));
  ctx.fpscr.disableFlushMode();
  const double t = ctx.f1.f64;
  const double f11 = double(REX_LOAD_D_F32(r31, 60));
  auto leave = [&]() {
    PPCRegister r1 = ctx.r1;
    r1.u32 = r1.u32 - 240u;
    r1.s64 = r1.s64 + 240;
    ctx.r1 = r1;
    ctx.r12.s64 = r1.s64 + -40;
    ctx.lr = 0x82453C7C;
  };
  if (f11 == t) {
    ctx.f11.f64 = f11;
    ctx.f1.f64 = double(REX_LOAD_D_F32(r31, 64));
    leave();
    return;
  }
  const uint64_t keys = REX_LOAD_D_U32(r31, 16);
  const uint64_t keys_end = REX_LOAD_D_U32(r31, 20);
  PPCRegister r11;
  r11.u64 = keys_end - keys;
  PPCRegister r8;
  r8.s64 = r11.s32 >> 3;
  const uint64_t mode = REX_LOAD_D_U32(r31, 44);
  if (r8.s32 != 1 && int32_t(uint32_t(mode)) > 0) {
    n_82453938::Native(ctx, base);
    return;
  }
  {
    PPCRegister v;
    v.f32 = float(t);
    REX_STORE_D_U32(r31, 60, v.u32);
  }
  ctx.f11.f64 = f11;
  ctx.r8 = r8;
  ctx.r10.u64 = keys;
  double f1;
  if (r8.s32 == 1) {
    ctx.r11.u64 = keys;
    f1 = double(REX_LOAD_D_F32(uint32_t(keys), 4));
  } else {
    ctx.r9.s64 = 1;
    r11.u64 = mode;
    if (!(r8.s32 > 1)) {
      ctx.r11 = r11;
      f1 = ctx.f2.f64;
    } else {
      double f0 = ctx.f0.f64, f13 = ctx.f13.f64;
      PPCRegister r7 = ctx.r7, r9, r10;
      r9.s64 = 1;
      r10.s64 = 8;
      bool found = false;
      for (;;) {
        r11.u64 = keys + r10.u64;
        f13 = double(REX_LOAD_D_F32(r11.u32, -8));
        if (!(t < f13)) {
          f0 = double(REX_LOAD_D_F32(r11.u32, 0));
          if (!(t > f0)) {
            found = true;
            break;
          }
        }
        r7.s64 = r8.s64 + -1;
        if (r9.s32 == r7.s32) {
          found = true;
          break;
        }
        r9.s64 = r9.s64 + 1;
        r10.s64 = r10.s64 + 8;
        if (!(r9.s32 < r8.s32)) break;
      }
      ctx.r7 = r7;
      ctx.r9 = r9;
      ctx.r11 = r11;
      if (!found) {
        ctx.f0.f64 = f0;
        ctx.f13.f64 = f13;
        ctx.r10 = r10;
        f1 = ctx.f2.f64;
      } else {
        double f12 = double(REX_LOAD_D_F32(r11.u32, 0));
        f0 = double(float(t - f13));
        f13 = REX_FSUBS(f12, f13);
        ctx.r10.s64 = -2113929216;
        f12 = double(std::bit_cast<float>(uint32_t(REX_RO_U32(0x820014F0, 0x3F800000))));
        const double q = REX_FDIVS(f0, f13);
        ctx.f11.f64 = q;
        if (!(q > f12)) f12 = REX_FDIVS(f0, f13);
        f0 = double(REX_LOAD_D_F32(r11.u32, -4));
        f13 = double(REX_LOAD_D_F32(r11.u32, 4));
        f13 = REX_FSUBS(f13, f0);
        f1 = double(float(std::fma(f13, f12, f0)));
        ctx.f0.f64 = f0;
        ctx.f12.f64 = f12;
        ctx.f13.f64 = f13;
      }
    }
  }
  ctx.f1.f64 = f1;
  {
    PPCRegister v;
    v.f32 = float(f1);
    REX_STORE_D_U32(r31, 64, v.u32);
  }
  leave();
}

}
