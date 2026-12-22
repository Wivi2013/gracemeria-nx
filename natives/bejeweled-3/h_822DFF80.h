#pragma once

namespace bejeweled3::hot::h_822DFF80 {

inline bool Overlaps(uint32_t a, uint32_t b) { return a < b + 36u && b < a + 36u; }

template <bool kLog>
inline void Body(PPCContext& ctx, uint8_t* base) {
  const uint32_t o = ctx.r3.u32, pa = ctx.r4.u32, pb = ctx.r5.u32;
  if (Overlaps(o, pa) || Overlaps(o, pb) || o > 0xDFFFFFDBu || pa > 0xDFFFFFDBu ||
      pb > 0xDFFFFFDBu) [[unlikely]] {
    if constexpr (kLog) n_822DFF80::NativeLogged(ctx, base); else n_822DFF80::Native(ctx, base);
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
  auto fm = [](double x, double y, double z) { return double(float(std::fma(x, y, z))); };
  const double m0 = REX_FMULS(a[0], b[0]);
  const double e0 = fm(b[6], a[2], fm(a[1], b[3], m0));
  const double m1 = REX_FMULS(b[7], a[2]);
  const double e1 = fm(b[1], a[0], fm(a[1], b[4], m1));
  const double m2 = REX_FMULS(b[8], a[2]);
  const double i2 = fm(a[1], b[5], m2);
  const double e2 = fm(b[2], a[0], i2);
  const double m3 = REX_FMULS(a[5], b[6]);
  const double e3 = fm(a[3], b[0], fm(a[4], b[3], m3));
  const double m4 = REX_FMULS(a[4], b[4]);
  const double e4 = fm(a[3], b[1], fm(a[5], b[7], m4));
  const double m5 = REX_FMULS(a[4], b[5]);
  const double e5 = fm(a[3], b[2], fm(a[5], b[8], m5));
  const double m6 = REX_FMULS(b[6], a[8]);
  const double e6 = fm(a[7], b[3], fm(a[6], b[0], m6));
  const double m7 = REX_FMULS(b[4], a[7]);
  const double i7 = fm(b[7], a[8], m7);
  const double e7 = fm(b[1], a[6], i7);
  const double m8 = REX_FMULS(b[5], a[7]);
  const double i8 = fm(b[8], a[8], m8);
  const double e8 = fm(b[2], a[6], i8);
  (void)e2;
  (void)i2;
  const double out[9] = {e0, e1, e2, e3, e4, e5, e6, e7, e8};
  uint32_t wo[9];
  for (int i = 0; i < 9; ++i) wo[i] = __builtin_bswap32(std::bit_cast<uint32_t>(float(out[i])));
  if constexpr (kLog) ::bejeweled3::hot::LogBefore(base, o, 36);
  std::memcpy(REX_RAW_ADDR(o), wo, 36);
  ctx.f0.f64 = i7;
  ctx.f1.f64 = m7;
  ctx.f2.f64 = a[7];
  ctx.f3.f64 = b[4];
  ctx.f4.f64 = e8;
  ctx.f5.f64 = i8;
  ctx.f6.f64 = a[6];
  ctx.f7.f64 = b[2];
  ctx.f8.f64 = a[8];
  ctx.f9.f64 = m8;
  ctx.f10.f64 = a[7];
  ctx.f11.f64 = b[5];
  ctx.f12.f64 = b[8];
  ctx.f13.f64 = e7;
}

inline void Native(PPCContext& ctx, uint8_t* base) { Body<false>(ctx, base); }
inline void NativeLogged(PPCContext& ctx, uint8_t* base) { Body<true>(ctx, base); }

}
