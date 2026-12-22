namespace blur_jq012 {

[[gnu::always_inline]] inline uint32_t Ld32(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return __builtin_bswap32(v);
}
[[gnu::always_inline]] inline uint64_t Ld64(const uint8_t* p) {
  uint64_t v;
  std::memcpy(&v, p, 8);
  return __builtin_bswap64(v);
}
[[gnu::always_inline]] inline void St32(uint8_t* p, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(p, &v, 4);
}
[[gnu::always_inline]] inline void St64(uint8_t* p, uint64_t v) {
  v = __builtin_bswap64(v);
  std::memcpy(p, &v, 8);
}
[[gnu::always_inline]] inline double D64(uint64_t b) {
  double d;
  std::memcpy(&d, &b, 8);
  return d;
}
[[gnu::always_inline]] inline uint64_t U64(double d) {
  uint64_t b;
  std::memcpy(&b, &d, 8);
  return b;
}
[[gnu::always_inline]] inline float F32(uint32_t b) {
  float f;
  std::memcpy(&f, &b, 4);
  return f;
}
[[gnu::always_inline]] inline uint32_t U32(float f) {
  uint32_t b;
  std::memcpy(&b, &f, 4);
  return b;
}

[[gnu::always_inline]] inline void Fence() { __asm__ __volatile__("" ::: "memory"); }
template <class T>
[[gnu::always_inline]] inline void Pin(T& x) {
#if defined(__aarch64__)
  __asm__ __volatile__("" : "+w"(x));
#elif defined(__x86_64__) || defined(_M_X64)
  __asm__ __volatile__("" : "+x"(x));
#endif
}

[[gnu::always_inline]] inline bool Hit(uint32_t a, uint32_t an, uint32_t b, uint32_t bn) {
  return uint32_t(a - b) < bn || uint32_t(b - a) < an;
}

[[gnu::always_inline]] inline simde__m128i LdV(uint8_t* base, uint32_t ea) {
  return REX_BSWAP128(simde_mm_load_si128((simde__m128i*)REX_RAW_ADDR(ea & ~0xFu)));
}
[[gnu::always_inline]] inline simde__m128i LvlxV(uint8_t* base, uint32_t ea) {
  return REX_SHUFFLE_TABLE(simde_mm_load_si128((simde__m128i*)REX_RAW_ADDR(ea & ~0xFu)), &VectorMaskL[(ea & 0xFu) * 16]);
}

struct SinK {
  double c8, c16, c40, c48, c56, c64, c72, c80, c88, c96, c104, c112;
  double flo, fhi;
  double one;
  double big;
};
[[gnu::always_inline]] inline SinK LoadSinK(uint8_t* base) {
  const uint8_t* t = ::banjo::hot::Raw(base, 0x82C40200u);
  SinK k;
  k.c8 = D64(Ld64(t + 8));
  k.c16 = D64(Ld64(t + 16));
  k.c40 = D64(Ld64(t + 40));
  k.c48 = D64(Ld64(t + 48));
  k.c56 = D64(Ld64(t + 56));
  k.c64 = D64(Ld64(t + 64));
  k.c72 = D64(Ld64(t + 72));
  k.c80 = D64(Ld64(t + 80));
  k.c88 = D64(Ld64(t + 88));
  k.c96 = D64(Ld64(t + 96));
  k.c104 = D64(Ld64(t + 104));
  k.c112 = D64(Ld64(t + 112));
  k.flo = double(F32(Ld32(t + 32)));
  k.fhi = double(F32(Ld32(t + 28)));
  k.one = D64(Ld64(::banjo::hot::Raw(base, 0x82005090u)));
  k.big = D64(Ld64(::banjo::hot::Raw(base, 0x82C40908u)));
  return k;
}

[[gnu::always_inline]] inline double SinEval(const SinK& k, double x, uint64_t& abs_bits, uint64_t& trunc_bits) {
  abs_bits = U64(x) & 0x7FFFFFFFFFFFFFFFull;
  const double f0 = D64(abs_bits);
  const double scaled = k.c8 * f0;
  const int64_t rounded = ::rex::ppc::fctid(scaled);
  const double f12 = ::rex::ppc::GeZeroAnyMode(x) ? k.fhi : k.flo;
  const double n = double(rounded);
  const double r1 = -std::fma(k.c40, n, -f0);
  const int64_t z = ::rex::ppc::fctidz(n);
  trunc_bits = uint64_t(z);
  const bool odd = (z & 1) != 0;
  const double f9 = -std::fma(k.c48, n, -r1);
  const double sq = f9 * f9;
  double p = std::fma(k.c112, sq, k.c104);
  p = std::fma(p, sq, k.c96);
  p = std::fma(p, sq, k.c88);
  p = std::fma(p, sq, k.c80);
  p = std::fma(p, sq, k.c72);
  p = std::fma(p, sq, k.c64);
  p = std::fma(p, sq, k.c56);
  p = std::fma(p, sq, k.one);
  double v = p * f9;
  if (odd) v = -v;
  v = v * f12;
  if (abs_bits == 0) return x;
  const double diff = f0 - k.c16;
  return ::rex::ppc::GeZeroAnyMode(diff) ? k.big : v;
}

}

namespace n_82954478 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kN82954478)) [[unlikely]] return false;
  const uint32_t sp = ctx.r1.u32;
  if (!detail::Straight(sp - 32u, 32) || uint32_t(sp - 0x82000000u) < 0x01000020u) [[unlikely]] return false;
  s.Hand(kN82954478, 0);
  const double x = ctx.f1.f64;
  ctx.fpscr.disableFlushMode();
  blur_jq012::Fence();
  const blur_jq012::SinK k = blur_jq012::LoadSinK(base);
  uint64_t abs_bits, trunc_bits;
  double result = blur_jq012::SinEval(k, x, abs_bits, trunc_bits);
  blur_jq012::Pin(result);
#if defined(REX_NV_SAVES_ELIDE)
  constexpr uint32_t kBytes = 16;
#else
  constexpr uint32_t kBytes = 32;
#endif
  if (!s.Note(sp - 32u, kBytes)) [[unlikely]] return true;
  ::banjo::hot::Card(base, sp - 32u, kBytes);
  uint8_t* d = ::banjo::hot::Raw(base, sp - 32u);
  blur_jq012::St64(d, trunc_bits);
  blur_jq012::St64(d + 8, abs_bits);
#if !defined(REX_NV_SAVES_ELIDE)
  blur_jq012::St64(d + 16, 0);
  blur_jq012::St64(d + 24, 0);
#endif
  ctx.f1.f64 = result;
  return true;
}
}

namespace n_82521E68 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  using namespace blur_jq012;
  if (!On(kN82521E68)) [[unlikely]] return false;
  const uint32_t sp0 = ctx.r1.u32, dst = ctx.r3.u32, obj = ctx.r4.u32, src = ctx.r5.u32;
  if ((sp0 & 15u) != 0) [[unlikely]] return false;
  const uint32_t frame = sp0 - 224u;
  const uint32_t a59 = src & ~15u, a57 = (src + 16u) & ~15u, a56 = (src + 32u) & ~15u, adst = dst & ~15u;
  constexpr uint32_t kConst = 0x82027BF0u;
  if (!detail::Straight(frame, 224) || !detail::Straight(obj + 880u, 16) || !detail::Straight(a59, 16) ||
      !detail::Straight(a57, 16) || !detail::Straight(a56, 16) || !detail::Straight(adst, 16)) [[unlikely]]
    return false;
  const uint32_t w892 = Ld32(::banjo::hot::Raw(base, obj + 892u));
  const uint32_t w880 = Ld32(::banjo::hot::Raw(base, obj + 880u));
  const uint32_t ptr = w892 + 7044u;
  if (!detail::Straight(ptr, 4)) [[unlikely]] return false;
  uint32_t rec = Ld32(::banjo::hot::Raw(base, ptr)) + 76u;
  if (int32_t(w880) >= 2) rec += 40u;
  const uint32_t arec = rec & ~15u;
  if (!detail::Straight(arec, 16)) [[unlikely]] return false;
  if (Hit(frame, 224, obj + 880u, 16) || Hit(frame, 224, ptr, 4) || Hit(frame, 224, arec, 16) ||
      Hit(frame, 224, a59, 16) || Hit(frame, 224, a57, 16) || Hit(frame, 224, a56, 16) ||
      Hit(frame, 224, kConst, 16)) [[unlikely]]
    return false;
  s.Hand(kN82521E68, 0);

  const simde__m128i zero = simde_mm_setzero_si128();
  const simde__m128i sign = simde_mm_set1_epi32(int(0x80000000u));
  const simde__m128i v62 = LvlxV(base, rec);
  const simde__m128i v60 = simde_mm_shuffle_epi32(v62, 0xFF);
  const simde__m128i v59 = LdV(base, src);
  const simde__m128i v56 = LdV(base, src + 32u);
  const simde__m128i v57 = LdV(base, src + 16u);
  const simde__m128i v54 = simde_mm_unpackhi_epi32(v56, v59);
  const simde__m128i v126 = simde_mm_xor_si128(v60, sign);
  const simde__m128i v55 = simde_mm_unpackhi_epi32(zero, v57);
  const simde__m128i v53 = simde_mm_unpackhi_epi32(v55, v54);
  const simde__m128i v125 = simde_mm_unpacklo_epi32(v55, v54);
  const simde__m128i v124 = simde_mm_xor_si128(v53, sign);
  const uint32_t w80a = uint32_t(simde_mm_cvtsi128_si32(v126));
  const SinK k = LoadSinK(base);
  uint64_t ab1, tr1, ab2, tr2;
  const double s1 = SinEval(k, ::rex::ppc::SingleToDoubleAnyMode(w80a), ab1, tr1);
  (void)ab1;
  (void)tr1;
  const double f0 = ::rex::ppc::RoundToSingleAnyMode(s1);
  const uint32_t w84 = U32(::rex::ppc::DoubleToSingleAnyMode(f0));
  const simde__m128i v52 = LvlxV(base, kConst);
  const simde__m128i v51 = simde_mm_shuffle_epi32(v52, 0xFF);
  ctx.fpscr.enableFlushMode();
  Fence();
  simde__m128 v51p = simde_mm_castsi128_ps(v51), v126p = simde_mm_castsi128_ps(v126);
  simde__m128 v124p = simde_mm_castsi128_ps(v124), v125p = simde_mm_castsi128_ps(v125);
  Pin(v51p);
  Pin(v126p);
  Pin(v124p);
  Pin(v125p);
  const simde__m128 v50 = simde_mm_sub_ps(v51p, v126p);
  const uint32_t w80b = uint32_t(simde_mm_cvtsi128_si32(simde_mm_castps_si128(v50)));
  const double s2 = SinEval(k, ::rex::ppc::SingleToDoublePure(w80b), ab2, tr2);
  const double f13 = ::rex::ppc::RoundToSingleAnyMode(s2);
  const uint32_t w80c = U32(::rex::ppc::DoubleToSingleAnyMode(f13));
  const simde__m128 v48 = simde_mm_castsi128_ps(simde_mm_set1_epi32(int(w80c)));
  const simde__m128 v40 = simde_mm_castsi128_ps(simde_mm_set1_epi32(int(w84)));
  const simde__m128 v47 = simde_mm_castsi128_ps(simde_mm_set1_epi32(0x3F800000));
  const simde__m128 v46 = simde_mm_dp_ps(v124p, v125p, 0xEF);
  const simde__m128 v45 = simde_mm_castsi128_ps(simde_mm_shuffle_epi32(simde_mm_castps_si128(v124p), 0x78));
  const simde__m128 v44 = simde_mm_castsi128_ps(simde_mm_shuffle_epi32(simde_mm_castps_si128(v125p), 0x9C));
  const simde__m128 v13 = simde_mm_castsi128_ps(simde_mm_shuffle_epi32(simde_mm_castps_si128(v124p), 0x9C));
  const simde__m128 v42 = simde_mm_sub_ps(v47, v48);
  const simde__m128 v0 = simde_mm_castsi128_ps(simde_mm_shuffle_epi32(simde_mm_castps_si128(v125p), 0x78));
  simde__m128 v12 = simde_mm_mul_ps(v44, v45);
  const simde__m128 v39 = simde_mm_mul_ps(v46, v42);
  v12 = REX_VNMSUBFP(v0, v13, v12);
  simde__m128 v35 = simde_mm_mul_ps(v124p, v39);
  v35 = REX_VMADDFP(v125p, v48, v35);
  v35 = REX_VMADDFP(v12, v40, v35);
  Pin(v35);
  const simde__m128i result = REX_BSWAP128(simde_mm_castps_si128(v35));

#if defined(REX_NV_SAVES_ELIDE)
  constexpr uint32_t kRed = 16;
#else
  constexpr uint32_t kRed = 32;
#endif
  if (!s.Note(frame, kRed)) [[unlikely]] return true;
#if !defined(REX_BACK_CHAIN_ELIDE)
  if (!s.Note(sp0 - 192u, 4)) [[unlikely]] return true;
#endif
  if (!s.Note(sp0 - 112u, 8) || !s.Note(sp0 - 96u, 64)) [[unlikely]] return true;
#if !defined(REX_NV_SAVES_ELIDE)
  if (!s.Note(sp0 - 24u, 16)) [[unlikely]] return true;
#endif
#if !defined(REX_LR_MOVES_ELIDE)
  if (!s.Note(sp0 - 8u, 4)) [[unlikely]] return true;
#endif
  if (!s.Note(adst, 16)) [[unlikely]] return true;
  ::banjo::hot::Card(base, frame, 224);
  ::banjo::hot::Card(base, adst, 16);
  {
    uint8_t* d = ::banjo::hot::Raw(base, frame);
    St64(d, tr2);
    St64(d + 8, ab2);
#if !defined(REX_NV_SAVES_ELIDE)
    St64(d + 16, 0);
    St64(d + 24, 0);
#endif
  }
#if !defined(REX_BACK_CHAIN_ELIDE)
  St32(::banjo::hot::Raw(base, sp0 - 192u), sp0);
#endif
  {
    uint8_t* d = ::banjo::hot::Raw(base, sp0 - 112u);
    St32(d, w80c);
    St32(d + 4, w84);
  }
  {
    uint8_t* d = ::banjo::hot::Raw(base, sp0 - 96u);
    simde_mm_storeu_si128((simde__m128i*)d, REX_BSWAP128(simde_mm_load_si128((simde__m128i*)ctx.v124.u8)));
    simde_mm_storeu_si128((simde__m128i*)(d + 16), REX_BSWAP128(simde_mm_load_si128((simde__m128i*)ctx.v125.u8)));
    simde_mm_storeu_si128((simde__m128i*)(d + 32), REX_BSWAP128(simde_mm_load_si128((simde__m128i*)ctx.v126.u8)));
    simde_mm_storeu_si128((simde__m128i*)(d + 48), REX_BSWAP128(simde_mm_load_si128((simde__m128i*)ctx.v127.u8)));
  }
#if !defined(REX_NV_SAVES_ELIDE)
  {
    uint8_t* d = ::banjo::hot::Raw(base, sp0 - 24u);
    St64(d, 0);
    St64(d + 8, 0);
  }
#endif
#if !defined(REX_LR_MOVES_ELIDE)
  St32(::banjo::hot::Raw(base, sp0 - 8u), uint32_t(ctx.lr));
  ctx.lr = uint32_t(ctx.lr);
#endif
  simde_mm_store_si128((simde__m128i*)::banjo::hot::Raw(base, adst), result);
  return true;
}
}

namespace n_8251D238 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  using namespace blur_jq012;
  if (!On(kN8251D238)) [[unlikely]] return false;
  constexpr int kMax = 32;
  const int32_t n = ctx.r5.s32;
  if (n < 1 || n > kMax) [[unlikely]] return false;
  const uint32_t pa = ctx.r3.u32, px = ctx.r4.u32, sp = ctx.r1.u32;
  const uint32_t stride = uint32_t(n) + 1u, words = uint32_t(n) * stride, abytes = words * 4u, xbytes = uint32_t(n) * 4u;
  if (!detail::Straight(pa, abytes) || !detail::Straight(px, xbytes) || !detail::Straight(sp - 176u, 24)) [[unlikely]]
    return false;
  if (Hit(pa, abytes, px, xbytes) || Hit(pa, abytes, sp - 176u, 24) || Hit(px, xbytes, sp - 176u, 24)) [[unlikely]]
    return false;
  s.Hand(kN8251D238, abytes);
  ctx.fpscr.disableFlushMode();
  Fence();
  const int sn = int(stride);
  uint32_t a[kMax * (kMax + 1)];
  uint32_t x[kMax];
  {
    const uint8_t* src = ::banjo::hot::Raw(base, pa);
    for (uint32_t w = 0; w < words; ++w) a[w] = Ld32(src + 4u * w);
  }
  const auto fv = [](uint32_t b) { return double(F32(b)); };
  const auto absd = [](double v) { return D64(U64(v) & 0x7FFFFFFFFFFFFFFFull); };
  int64_t last_fctiwz = 0;
  for (int k = 0; k < n; ++k) {
    int best = k;
    double best_val = absd(fv(a[k * sn + k]));
    for (int i = k + 1; i < n; ++i) {
      const double av = absd(fv(a[i * sn + k]));
      const double d = REX_FSUBS(av, best_val);
      if (::rex::ppc::GeZeroAnyMode(d)) {
        best = i;
        best_val = av;
      }
    }
    last_fctiwz = ::rex::ppc::fctiwz(REX_FADDS(double(best), 0.5));
    for (int j = 0; j < sn; ++j) {
      const uint32_t u = a[k * sn + j], v = a[best * sn + j];
      a[k * sn + j] = ::rex::ppc::QuietSingleBits(v);
      a[best * sn + j] = ::rex::ppc::QuietSingleBits(u);
    }
    const double inv = REX_FDIVS(1.0, fv(a[k * sn + k]));
    if (k + 1 < n) {
      const int cols = n - k + 1;
      const int grouped = (cols / 4) * 4;
      for (int i = k + 1; i < n; ++i) {
        for (int c = 0; c < cols; ++c) {
          const int j = n - c;
          const double m = fv(a[i * sn + k]);
          const double ak = fv(a[k * sn + j]);
          const bool first_of_group = c < grouped && (c & 3) == 0;
          const double prod = first_of_group ? REX_FMULS(m, ak) : REX_FMULS(ak, m);
          const double old = fv(a[i * sn + j]);
          a[i * sn + j] = U32(float(-std::fma(prod, inv, -old)));
        }
      }
    }
  }
  for (int i = n - 1; i >= 0; --i) {
    double f0 = 0.0, f13 = 0.0, f11 = 0.0;
    const int count = n - 1 - i;
    if (count > 0) {
      int j = n - 1;
      if (count >= 2) {
        do {
          const double a0 = fv(a[i * sn + j]), x0 = fv(x[j]);
          const double a1 = fv(a[i * sn + j - 1]), x1 = fv(x[j - 1]);
          f0 = REX_FMADDS(a0, x0, f0);
          f13 = REX_FMADDS(a1, x1, f13);
          j -= 2;
        } while (j > i + 1);
      }
      if (j > i) f11 = REX_FMULS(fv(a[i * sn + j]), fv(x[j]));
      f0 = REX_FADDS(f13, f0);
      f11 = REX_FADDS(f0, f11);
    }
    const double diff = REX_FSUBS(fv(a[i * sn + n]), f11);
    x[i] = U32(float(REX_FDIVS(diff, fv(a[i * sn + i]))));
  }
  Fence();
#if defined(REX_NV_SAVES_ELIDE)
  constexpr bool kSave = false;
#else
  constexpr bool kSave = true;
#endif
  if (!s.Note(pa, abytes) || !s.Note(px, xbytes) || !s.Note(sp - 176u, 8) || (kSave && !s.Note(sp - 160u, 8))) [[unlikely]]
    return true;
  ::banjo::hot::Card(base, pa, abytes);
  ::banjo::hot::Card(base, px, xbytes);
  ::banjo::hot::Card(base, sp - 176u, 24);
  {
    uint8_t* d = ::banjo::hot::Raw(base, pa);
    for (uint32_t w = 0; w < words; ++w) St32(d + 4u * w, a[w]);
    uint8_t* e = ::banjo::hot::Raw(base, px);
    for (int i = 0; i < n; ++i) St32(e + 4 * i, x[i]);
    St64(::banjo::hot::Raw(base, sp - 176u), uint64_t(last_fctiwz));
    if (kSave) St64(::banjo::hot::Raw(base, sp - 160u), 0);
  }
  ctx.r3.u64 = 1;
  return true;
}
}
