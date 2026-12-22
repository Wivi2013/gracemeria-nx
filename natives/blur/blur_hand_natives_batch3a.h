namespace blur_b3a {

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
[[gnu::always_inline]] inline bool Blk(uint32_t ea) { return ::banjo::hand::detail::Straight(ea & ~15u, 16); }

using V = simde__m128i;
using F = simde__m128;
[[gnu::always_inline]] inline F ToF(V v) { return simde_mm_castsi128_ps(v); }
[[gnu::always_inline]] inline V ToI(F v) { return simde_mm_castps_si128(v); }
[[gnu::always_inline]] inline V LdV(uint8_t* base, uint32_t ea) {
  return REX_BSWAP128(simde_mm_load_si128((simde__m128i*)REX_RAW_ADDR(ea & ~0xFu)));
}
[[gnu::always_inline]] inline void StV(uint8_t* base, uint32_t ea, V v) {
  simde_mm_store_si128((simde__m128i*)REX_RAW_ADDR(ea & ~0xFu), REX_BSWAP128(v));
}
[[gnu::always_inline]] inline V LvlxV(uint8_t* base, uint32_t ea) {
  return REX_SHUFFLE_TABLE(simde_mm_load_si128((simde__m128i*)REX_RAW_ADDR(ea & ~0xFu)), &VectorMaskL[(ea & 0xFu) * 16]);
}
[[gnu::always_inline]] inline V Sp0(V v) { return simde_mm_shuffle_epi32(v, 0xFF); }
[[gnu::always_inline]] inline V Sp1(V v) { return simde_mm_shuffle_epi32(v, 0xAA); }
[[gnu::always_inline]] inline V Sp2(V v) { return simde_mm_shuffle_epi32(v, 0x55); }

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

namespace n_82500AC0 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  using namespace blur_b3a;
  if (!On(kN82500AC0)) [[unlikely]] return false;
  const uint32_t sp0 = ctx.r1.u32, rows = ctx.r3.u32, axis = ctx.r4.u32;
  if ((sp0 & 15u) != 0) [[unlikely]] return false;
  const uint32_t frame = sp0 - 192u;
  const uint32_t rlo = rows & ~15u;
  constexpr uint32_t kConst = 0x82027BF0u;
  if (!detail::Straight(frame, 192) || !detail::Straight(rlo, 48 + 16) || !Blk(axis) || !Blk(kConst)) [[unlikely]]
    return false;
  const uint32_t alo = axis & ~15u;
  if (Hit(rlo, 64, alo, 16) || Hit(rlo, 64, frame, 192) || Hit(rlo, 64, kConst, 16) || Hit(alo, 16, frame, 192) ||
      Hit(kConst, 16, frame, 192)) [[unlikely]]
    return false;
  s.Hand(kN82500AC0, 0);

  const SinK k = LoadSinK(base);
  uint64_t ab1, tr1, ab2, tr2;
  (void)ab1;
  (void)tr1;
  const V v1 = simde_mm_load_si128((const simde__m128i*)ctx.v1.u8);
  const uint32_t w80a = uint32_t(simde_mm_extract_epi32(v1, 3));
  const double s1 = SinEval(k, ::rex::ppc::SingleToDoubleAnyMode(w80a), ab1, tr1);
  const double f0 = ::rex::ppc::RoundToSingleAnyMode(s1);
  const uint32_t w84a = U32(::rex::ppc::DoubleToSingleAnyMode(f0));
  const V v63 = LvlxV(base, kConst);
  const V v61 = Sp0(v63);
  const V v127n = Sp0(simde_mm_set1_epi32(int(w84a)));
  ctx.fpscr.enableFlushMode();
  Fence();
  F v61p = ToF(v61), v126p = ToF(v1);
  Pin(v61p);
  Pin(v126p);
  const F v60 = simde_mm_sub_ps(v61p, v126p);
  const uint32_t w80b = uint32_t(simde_mm_extract_epi32(ToI(v60), 3));
  const double s2 = SinEval(k, ::rex::ppc::SingleToDoublePure(w80b), ab2, tr2);
  const double f13 = ::rex::ppc::RoundToSingleAnyMode(s2);
  const uint32_t w84b = U32(::rex::ppc::DoubleToSingleAnyMode(f13));
  const F cosv = ToF(simde_mm_set1_epi32(int(w84b)));
  const F sinv = ToF(v127n);
  const F zero = ToF(simde_mm_setzero_si128());
  const F one = ToF(simde_mm_set1_epi32(0x3F800000));
  const V sign = simde_mm_set1_epi32(int(0x80000000u));
  const F nsin = ToF(simde_mm_xor_si128(ToI(sinv), sign));
  const F v0 = simde_mm_sub_ps(one, cosv);
  V r52 = LdV(base, rows), r48 = LdV(base, rows + 16u), r47 = LdV(base, rows + 32u);
  const V ax = LdV(base, axis);
  const F xs = ToF(Sp0(ax)), ys = ToF(Sp1(ax)), zs = ToF(Sp2(ax));
  {
    const F v9 = simde_mm_mul_ps(xs, xs);
    const F v51 = simde_mm_mul_ps(ys, xs);
    const F v49 = simde_mm_mul_ps(zs, xs);
    F v8 = simde_mm_mul_ps(v51, v0);
    F v7 = simde_mm_mul_ps(v49, v0);
    F v55 = REX_VMADDFP(v9, v0, cosv);
    const F v10 = REX_VMADDFP(sinv, zs, v8);
    v7 = REX_VMADDFP(nsin, ys, v7);
    v55 = simde_mm_blend_ps(v55, simde_mm_permute_ps(v10, 228), 4);
    v7 = simde_mm_blend_ps(v7, simde_mm_permute_ps(zero, 228), 1);
    v55 = simde_mm_blend_ps(v55, simde_mm_permute_ps(v7, 228), 3);
    r52 = ToI(simde_mm_blend_ps(ToF(r52), simde_mm_permute_ps(v55, 228), 8));
    r48 = ToI(simde_mm_blend_ps(ToF(r48), simde_mm_permute_ps(v55, 147), 8));
    r47 = ToI(simde_mm_blend_ps(ToF(r47), simde_mm_permute_ps(v55, 78), 8));
    (void)v8;
  }
  {
    F v9 = simde_mm_mul_ps(ys, ys);
    const F v43 = simde_mm_mul_ps(xs, ys);
    const F v42 = simde_mm_mul_ps(zs, ys);
    v9 = REX_VMADDFP(v9, v0, cosv);
    F v8 = simde_mm_mul_ps(v43, v0);
    F v7 = simde_mm_mul_ps(v42, v0);
    v8 = REX_VMADDFP(nsin, zs, v8);
    v7 = REX_VMADDFP(sinv, xs, v7);
    v8 = simde_mm_blend_ps(v8, simde_mm_permute_ps(v9, 228), 4);
    v7 = simde_mm_blend_ps(v7, simde_mm_permute_ps(zero, 228), 1);
    v8 = simde_mm_blend_ps(v8, simde_mm_permute_ps(v7, 228), 3);
    r52 = ToI(simde_mm_blend_ps(ToF(r52), simde_mm_permute_ps(v8, 57), 4));
    r48 = ToI(simde_mm_blend_ps(ToF(r48), simde_mm_permute_ps(v8, 228), 4));
    r47 = ToI(simde_mm_blend_ps(ToF(r47), simde_mm_permute_ps(v8, 147), 4));
  }
  {
    F v9 = simde_mm_mul_ps(zs, zs);
    const F v38 = simde_mm_mul_ps(xs, zs);
    const F v37 = simde_mm_mul_ps(ys, zs);
    F v41 = REX_VMADDFP(v9, v0, cosv);
    v9 = simde_mm_mul_ps(v38, v0);
    const F v13 = simde_mm_mul_ps(v37, v0);
    v41 = simde_mm_blend_ps(v41, simde_mm_permute_ps(zero, 228), 1);
    v9 = REX_VMADDFP(sinv, ys, v9);
    const F v0n = REX_VMADDFP(nsin, xs, v13);
    v9 = simde_mm_blend_ps(v9, simde_mm_permute_ps(v0n, 228), 4);
    v9 = simde_mm_blend_ps(v9, simde_mm_permute_ps(v41, 228), 3);
    r52 = ToI(simde_mm_blend_ps(ToF(r52), simde_mm_permute_ps(v9, 78), 2));
    r48 = ToI(simde_mm_blend_ps(ToF(r48), simde_mm_permute_ps(v9, 57), 2));
    r47 = ToI(simde_mm_blend_ps(ToF(r47), simde_mm_permute_ps(v9, 228), 2));
  }
  Fence();

#if defined(REX_NV_SAVES_ELIDE)
  constexpr uint32_t kRed = 16;
#else
  constexpr uint32_t kRed = 32;
#endif
  if (!s.Note(frame, kRed)) [[unlikely]] return true;
#if !defined(REX_BACK_CHAIN_ELIDE)
  if (!s.Note(sp0 - 160u, 4)) [[unlikely]] return true;
#endif
  if (!s.Note(sp0 - 80u, 8) || !s.Note(sp0 - 64u, 32)) [[unlikely]] return true;
#if !defined(REX_NV_SAVES_ELIDE)
  if (!s.Note(sp0 - 24u, 16)) [[unlikely]] return true;
#endif
#if !defined(REX_LR_MOVES_ELIDE)
  if (!s.Note(sp0 - 8u, 4)) [[unlikely]] return true;
#endif
  if (!s.Note(rlo, 48)) [[unlikely]] return true;
  ::banjo::hot::Card(base, frame, 192);
  ::banjo::hot::Card(base, rlo, 48);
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
  St32(::banjo::hot::Raw(base, sp0 - 160u), sp0);
#endif
  {
    uint8_t* d = ::banjo::hot::Raw(base, sp0 - 80u);
    St32(d, w80b);
    St32(d + 4, w84b);
  }
  StV(base, sp0 - 64u, simde_mm_load_si128((const simde__m128i*)ctx.v126.u8));
  StV(base, sp0 - 48u, simde_mm_load_si128((const simde__m128i*)ctx.v127.u8));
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
  StV(base, rows, r52);
  StV(base, rows + 16u, r48);
  StV(base, rows + 32u, r47);
  return true;
}
}
