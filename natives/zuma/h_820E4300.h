#pragma once

#include <bit>

namespace zuma::hot::h_820E4300 {

inline bool Overlaps(uint32_t a, uint32_t b) { return a < b + 36u && b < a + 36u; }

template <bool kLog>
inline void Body(PPCContext& ctx, uint8_t* base) {
  const uint32_t o = ctx.r3.u32, pa = ctx.r4.u32, pb = ctx.r5.u32;
  if (Overlaps(o, pa) || Overlaps(o, pb) || o > 0xDFFFFFDBu || pa > 0xDFFFFFDBu ||
      pb > 0xDFFFFFDBu) [[unlikely]] {
    if constexpr (kLog) n_820E4300::NativeLogged(ctx, base); else n_820E4300::Native(ctx, base);
    return;
  }
  ctx.fpscr.disableFlushMode();
  uint32_t wa[9], wb[9];
  std::memcpy(wa, REX_RAW_ADDR(pa), 36);
  std::memcpy(wb, REX_RAW_ADDR(pb), 36);
  double a[9], b[9];
  for (int i = 0; i < 9; ++i) {
    a[i] = double(std::bit_cast<float>(__builtin_bswap32(wa[i])));
    b[i] = double(std::bit_cast<float>(__builtin_bswap32(wb[i])));
  }
  uint32_t wo[9];
  double f9 = 0, f7 = 0, f6 = 0;
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) {
      f9 = REX_FMULS(b[3 + j], a[3 * i + 1]);
      f7 = double(float(std::fma(b[j], a[3 * i], f9)));
      f6 = double(float(std::fma(b[6 + j], a[3 * i + 2], f7)));
      wo[3 * i + j] = __builtin_bswap32(std::bit_cast<uint32_t>(float(f6)));
    }
  }
  if constexpr (kLog) ::zuma::hot::LogBefore(base, o, 36);
  std::memcpy(REX_RAW_ADDR(o), wo, 36);
  ctx.f0.f64 = a[6];
  ctx.f13.f64 = a[7];
  ctx.f12.f64 = a[8];
  ctx.f11.f64 = b[5];
  ctx.f10.f64 = b[2];
  ctx.f8.f64 = b[8];
  ctx.f9.f64 = f9;
  ctx.f7.f64 = f7;
  ctx.f6.f64 = f6;
  ctx.r6.s64 = ctx.r5.s64 + 24;
  ctx.r7.s64 = 0;
  ctx.r8.s64 = 0;
  ctx.r9.s64 = ctx.r4.s64 + 44;
  ctx.r10.u64 = ctx.r3.u64 + 36;
  ctx.r11.s64 = ctx.r5.s64 + 36;
}

inline void Native(PPCContext& ctx, uint8_t* base) { Body<false>(ctx, base); }
inline void NativeLogged(PPCContext& ctx, uint8_t* base) { Body<true>(ctx, base); }

}
