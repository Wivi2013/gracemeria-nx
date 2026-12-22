#pragma once

namespace bejeweledblitz::hot::h_8232AA58 {

inline bool Overlaps(uint32_t a, uint32_t b) { return a < b + 36u && b < a + 36u; }

template <bool kLog>
inline void Body(PPCContext& ctx, uint8_t* base) {
  const uint32_t o = ctx.r3.u32, pa = ctx.r4.u32, pb = ctx.r5.u32;
  if (Overlaps(o, pa) || Overlaps(o, pb) || o > 0xDFFFFFDBu || pa > 0xDFFFFFDBu || pb > 0xDFFFFFDBu) [[unlikely]] {
    if constexpr (kLog) n_8232AA58::NativeLogged(ctx, base); else n_8232AA58::Native(ctx, base);
    return;
  }
  if constexpr (kLog) {
    REX_DEAD_SAVE(BEJEWELEDBLITZ_LOG_STORE_D_U64(ctx.r1.u32, -8, uint64_t(0)));
  } else {
    REX_DEAD_SAVE(REX_STORE_D_U64(ctx.r1.u32, -8, uint64_t(0)));
  }
  ctx.fpscr.disableFlushMode();
  PPCRegister zero;
  zero.u32 = REX_RO_U32(0x820ECFE0, 0x00000000);
  const double f12 = double(zero.f32);
  uint32_t wa[9], wb[9];
  std::memcpy(wa, REX_RAW_ADDR(pa), 36);
  std::memcpy(wb, REX_RAW_ADDR(pb), 36);
  double a[9], b[9];
  for (int i = 0; i < 9; ++i) {
    a[i] = double(std::bit_cast<float>(__builtin_bswap32(wa[i])));
    b[i] = double(std::bit_cast<float>(__builtin_bswap32(wb[i])));
  }
  uint32_t wo[9];
  double sum = 0.0, product = 0.0;
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) {
      sum = f12;
      for (int k = 0; k < 3; ++k) {
        product = REX_FMULS(a[3 * i + k], b[3 * k + j]);
        sum = REX_FADDS(product, sum);
      }
      wo[3 * i + j] = __builtin_bswap32(std::bit_cast<uint32_t>(float(sum)));
    }
  }
  if constexpr (kLog) ::bejeweledblitz::hot::LogBefore(base, o, 36);
  std::memcpy(REX_RAW_ADDR(o), wo, 36);
  ctx.f0.f64 = sum;
  ctx.f11.f64 = a[8];
  ctx.f12.f64 = f12;
  ctx.f13.f64 = product;
  PPCRegister r9;
  r9.s64 = (ctx.r5.s64 + 8) + -12;
  r9.u32 = r9.u32 + 36u;
  ctx.r6.s64 = 0;
  ctx.r7.u64 = ctx.r3.u64 + 36;
  ctx.r11.u64 = ctx.r7.u64;
  ctx.r8.u64 = 32;
  ctx.r9 = r9;
  ctx.r10.s64 = ctx.r5.s64 + 12;
}

inline void Native(PPCContext& ctx, uint8_t* base) { Body<false>(ctx, base); }
inline void NativeLogged(PPCContext& ctx, uint8_t* base) { Body<true>(ctx, base); }

}
