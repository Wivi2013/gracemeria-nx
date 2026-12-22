namespace pgr4a {

[[gnu::always_inline]] inline float F32(uint32_t w) {
  float f;
  std::memcpy(&f, &w, 4);
  return f;
}
[[gnu::always_inline]] inline uint32_t U32(float f) {
  uint32_t w;
  std::memcpy(&w, &f, 4);
  return w;
}
[[gnu::always_inline]] inline float LdF(uint8_t* base, uint32_t a) { return F32(pgr4::GetW(base, a)); }
[[gnu::always_inline]] inline void StF(uint8_t* base, uint32_t a, float f) { pgr4::PutW(base, a, U32(f)); }
[[gnu::always_inline]] inline void PutD(uint8_t* base, uint32_t a, uint64_t v) {
  const uint64_t be = __builtin_bswap64(v);
  std::memcpy(::banjo::hot::Raw(base, a), &be, 8);
}
[[gnu::always_inline]] inline uint64_t GetD(uint8_t* base, uint32_t a) {
  uint64_t v;
  std::memcpy(&v, ::banjo::hot::Raw(base, a), 8);
  return __builtin_bswap64(v);
}
[[gnu::always_inline]] inline void CardV(uint8_t* base, uint32_t a, uint32_t n) {
#if !defined(BLUR_CARD_RUN_ALL_PAGES)
  if (!n) return;
  const uint32_t last = uint32_t((uint64_t(a) + n - 1) >> 12);
  for (uint32_t page = a >> 12; page <= last; ++page) ::banjo::hot::CardPage(base, page);
#else
  ::banjo::hot::Card(base, a, n);
#endif
}
[[gnu::always_inline]] inline bool NaN(uint32_t w) { return (w & 0x7FFFFFFFu) > 0x7F800000u; }
[[gnu::always_inline]] inline bool SameF(uint32_t a, uint32_t b) {
  if (((a | b) << 1) == 0) return true;
  return a == b && (a & 0x7FFFFFFFu) <= 0x7F800000u;
}

}

namespace n_827E35D0 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  using namespace pgr4a;
  if (!katamari::KOn(kP4ZeroKBlocks)) [[unlikely]] return false;
  const uint32_t dst = ctx.r3.u32, count = ctx.r4.u32, sp = ctx.r1.u32;
  if (count > 4096u || !detail::Straight(sp - 16u, 8)) [[unlikely]] return false;
  const uint32_t z0 = dst & ~127u, zlen = count * 1024u;
  if (count && (!detail::Straight(z0, zlen) || pgr4::Overlap(z0, zlen, sp - 16u, 8))) [[unlikely]] return false;
  s.Hand(kP4ZeroKBlocks, zlen);
  if (!s.Note(sp - 12u, 4)) [[unlikely]] return true;
  pgr4::PutW(base, sp - 12u, count);
  if (count == 0) return true;
  if (!s.Note(sp - 16u, 4) || !s.Note(z0, zlen)) [[unlikely]] return true;
  pgr4::PutW(base, sp - 16u, dst + (count - 1u) * 1024u);
  std::memset(::banjo::hot::Raw(base, z0), 0, zlen);
  CardV(base, z0, zlen);
  ctx.r10.s64 = 896;
  return true;
}

}

namespace n_827E3D10 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  using namespace pgr4a;
  if (!katamari::KOn(kP4Ramp)) [[unlikely]] return false;
  const uint32_t dst = ctx.r3.u32, src = ctx.r4.u32, sp = ctx.r1.u32;
  const bool zero = dst != src;
  const uint32_t zlo = dst & ~31u, zlen = (dst - zlo) + 1024u;
  if (!detail::Straight(zlo, zlen) || !detail::Straight(src, 1024) || !detail::Straight(sp - 112u, 112)) [[unlikely]]
    return false;
  if (zero && pgr4::Overlap(src, 1024, zlo, zlen)) [[unlikely]] return false;
  if (pgr4::Overlap(sp - 112u, 112, zlo, zlen) || pgr4::Overlap(sp - 112u, 112, src, 1024)) [[unlikely]] return false;
  s.Hand(kP4Ramp, 1024);
  if (!s.Note(sp - 112u, 112)) [[unlikely]] return true;
  if (zero) {
    for (uint32_t k = 0; k < 8; ++k)
      if (!s.Note((dst + 128u * k) & ~31u, 32)) [[unlikely]] return true;
  }
  if (!s.Note(dst, 1024)) [[unlikely]] return true;
  PutD(base, sp - 16u, 0);
  PutD(base, sp - 8u, 0);
  PutD(base, sp - 40u, 0);
  PutD(base, sp - 32u, 0);
  PutD(base, sp - 24u, 0);
  if (zero) {
    for (uint32_t k = 0; k < 8; ++k) {
      const uint32_t z = (dst + 128u * k) & ~31u;
      std::memset(::banjo::hot::Raw(base, z), 0, 32);
      CardV(base, z, 32);
    }
  }
  ctx.fpscr.disableFlushMode();
  const double f1 = ctx.f1.f64;
  PPCRegister temp{};
  temp.u32 = REX_RO_U32(0x821AA730, 0x3B800000);
  const double f13a = REX_FSUBS_L(ctx.f2.f64, f1);
  const double f0 = REX_FMULS(f13a, double(temp.f32));
  const uint8_t* const p = ::banjo::hot::Raw(base, src);
  uint8_t* const q = ::banjo::hot::Raw(base, dst);
  double f2 = 0, f3 = 0, f4 = 0, f5 = 0, f6 = 0, f7 = 0, f8 = 0, f9 = 0, f10 = 0, f11 = 0, f12 = 0, f13 = 0;
  for (uint32_t i = 0; i < 256; i += 8) {
    const uint8_t* a = p + 4u * i;
    uint8_t* d = q + 4u * i;
    f13 = double(F32(katamari::LoadW(a)));
    f12 = double(F32(katamari::LoadW(a + 4)));
    f11 = double(F32(katamari::LoadW(a + 8)));
    f10 = double(F32(katamari::LoadW(a + 12)));
    f9 = double(F32(katamari::LoadW(a + 16)));
    f8 = double(F32(katamari::LoadW(a + 20)));
    f7 = double(F32(katamari::LoadW(a + 24)));
    f6 = REX_FMADDS(double(float(double(int64_t(i)))), f0, f1);
    f5 = REX_FMADDS(double(float(double(int64_t(i + 1)))), f0, f1);
    f4 = REX_FMADDS(double(float(double(int64_t(i + 2)))), f0, f1);
    f3 = REX_FMADDS(double(float(double(int64_t(i + 3)))), f0, f1);
    f2 = REX_FMADDS(double(float(double(int64_t(i + 4)))), f0, f1);
    const double f31 = REX_FMADDS(double(float(double(int64_t(i + 5)))), f0, f1);
    const double f30 = REX_FMADDS(double(float(double(int64_t(i + 6)))), f0, f1);
    StF(base, dst + 4u * i, float(REX_FMULS(f6, f13)));
    StF(base, dst + 4u * i + 4u, float(REX_FMULS(f5, f12)));
    StF(base, dst + 4u * i + 8u, float(REX_FMULS(f4, f11)));
    f12 = double(F32(katamari::LoadW(a + 28)));
    StF(base, dst + 4u * i + 12u, float(REX_FMULS(f3, f10)));
    StF(base, dst + 4u * i + 16u, float(REX_FMULS(f2, f9)));
    StF(base, dst + 4u * i + 20u, float(REX_FMULS(f31, f8)));
    StF(base, dst + 4u * i + 24u, float(REX_FMULS(f30, f7)));
    const double f29 = REX_FMADDS(double(float(double(int64_t(i + 7)))), f0, f1);
    f13 = REX_FMULS(f29, f12);
    StF(base, dst + 4u * i + 28u, float(f13));
    (void)d;
  }
  CardV(base, dst, 1024);
  for (uint32_t k = 0; k < 8; ++k) PutD(base, sp - 112u + 8u * k, 248u + k);
  ctx.f2.f64 = f2;
  ctx.f3.f64 = f3;
  ctx.f4.f64 = f4;
  ctx.f5.f64 = f5;
  ctx.f6.f64 = f6;
  ctx.f7.f64 = f7;
  ctx.f8.f64 = f8;
  ctx.f9.f64 = f9;
  ctx.f10.f64 = f10;
  ctx.f11.f64 = f11;
  ctx.f12.f64 = f12;
  ctx.f13.f64 = f13;
  ctx.r8.u64 = ctx.r4.u64 - ctx.r3.u64;
  ctx.r9.s64 = ctx.r4.s64 + 12 + 1024;
  ctx.r10.s64 = ctx.r3.s64 + 4 + 1024;
  ctx.r3.u64 = 253;
  ctx.r4.u64 = 252;
  ctx.r5.u64 = 251;
  ctx.r6.u64 = 255;
  ctx.r7.u64 = 256;
  return true;
}

}

namespace n_8280C500 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  using namespace pgr4a;
  if (!katamari::KOn(kP4BlockCheck)) [[unlikely]] return false;
  const uint32_t p = ctx.r3.u32, sp = ctx.r1.u32;
  if (!detail::Straight(p, 1024) || !detail::Straight(sp - 112u, 112) || pgr4::Overlap(p, 1024, sp - 112u, 112))
      [[unlikely]]
    return false;
  s.Hand(kP4BlockCheck, 1024);
  if (!s.Note(sp - 112u, 112)) [[unlikely]] return true;
  PPCRegister r12{};
  REX_LR_READ(r12);
  REX_DEAD_LR_SAVE(pgr4::PutW(base, sp - 8u, r12.u32));
  REX_DEAD_SAVE(PutD(base, sp - 24u, 0));
  REX_DEAD_SAVE(PutD(base, sp - 16u, 0));
  REX_DEAD_SAVE(PutD(base, sp - 32u, 0));
  REX_CHAIN_STORE(pgr4::PutW(base, sp - 112u, sp));
  const uint8_t* q = ::banjo::hot::Raw(base, p);
  uint32_t i = 0, w = 0, ok = 1;
  for (; i < 256; ++i) {
    w = katamari::LoadW(q + 4u * i);
    if ((w & 0x7F800000u) == 0x7F800000u || (w & 0x7FFFFFFFu) > 0x42C80000u) {
      ok = 0;
      break;
    }
  }
  if (i == 256) w = katamari::LoadW(q + 1020);
  const double f1 = rex::ppc::SingleToDoubleAnyMode(w);
  PutD(base, sp - 96u, std::bit_cast<uint64_t>(f1));
  ctx.f1.f64 = f1;
  ctx.r3.u64 = ok;
  return true;
}

}

namespace n_828D8C78 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  using namespace pgr4a;
  if (!katamari::KOn(kP4Finite)) [[unlikely]] return false;
  const uint32_t a = ctx.r1.u32 + 16u;
  if (!detail::Straight(a, 8)) [[unlikely]] return false;
  s.Hand(kP4Finite, 0);
  if (!s.Note(a, 8)) [[unlikely]] return true;
  const uint64_t d = ctx.f1.u64;
  PutD(base, a, d);
  ctx.r3.u64 = (uint32_t(d >> 48) & 0x7FF0u) == 0x7FF0u ? 0u : 1u;
  return true;
}

}
