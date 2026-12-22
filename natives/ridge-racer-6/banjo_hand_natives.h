namespace banjo::hand {

enum : uint32_t {
  kMemcpy = 0,
  kMatMul = 1,
  kMatTranspose = 2,
  kVecMat = 3,
  kNatives = 4
};
extern uint8_t g_state[kNatives];
uint8_t Init(uint32_t which);
[[gnu::always_inline]] inline bool On(uint32_t which) {
  const uint8_t state = g_state[which];
  if (state == 2) [[likely]] return true;
  return state == 0 && Init(which) == 2;
}

namespace n_82309770 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kMemcpy)) [[unlikely]] return false;
  const uint32_t dst = ctx.r3.u32, src = ctx.r4.u32, n = ctx.r5.u32, slot = ctx.r1.u32 - 8u;
  s.Hand(kMemcpy, n);
  if (n) {
    if (uint32_t(dst - src - 1u) < n - 1u) [[unlikely]] return false;
    if (!detail::Straight(dst, n) || !detail::Straight(src, n)) [[unlikely]] return false;
    if (uint64_t(uint32_t(slot + 7u - dst)) < uint64_t(n) + 7u) [[unlikely]] return false;
  }
  if (!s.Note(slot, 8)) [[unlikely]] return true;
  const uint64_t saved = __builtin_bswap64(ctx.r3.u64);
  std::memcpy(::banjo::hot::Raw(base, slot), &saved, 8);
  if (n == 0) return true;
  if (!s.Note(dst, n)) [[unlikely]] return true;
  ::banjo::hot::Card(base, dst, n);
  uint8_t* d = ::banjo::hot::Raw(base, dst);
  const uint8_t* p = ::banjo::hot::Raw(base, src);
  if (n <= 64) {
    detail::CopySmall(d, p, n);
  } else if (n <= 128) {
    detail::CopyMedium(d, p, n);
  } else if (uint32_t(src - dst) < n) {
    std::memmove(d, p, n);
  } else {
    std::memcpy(d, p, n);
  }
  return true;
}

}

namespace rr6 {

[[gnu::always_inline]] inline simde__m128i Reverse16(simde__m128i v) {
  return simde_mm_shuffle_epi8(v, simde_mm_set_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15));
}
[[gnu::always_inline]] inline simde__m128i LoadV(const uint8_t* p) {
  return Reverse16(simde_mm_loadu_si128(reinterpret_cast<const simde__m128i*>(p)));
}
[[gnu::always_inline]] inline void StoreV(uint8_t* p, simde__m128i v) {
  simde_mm_storeu_si128(reinterpret_cast<simde__m128i*>(p), Reverse16(v));
}
[[gnu::always_inline]] inline simde__m128i Dp(simde__m128i a, simde__m128i b) {
  return simde_mm_castps_si128(simde_mm_dp_ps(simde_mm_castsi128_ps(a), simde_mm_castsi128_ps(b), 0xFF));
}
[[gnu::always_inline]] inline simde__m128i Hi(simde__m128i b, simde__m128i a) { return simde_mm_unpackhi_epi32(b, a); }
[[gnu::always_inline]] inline simde__m128i Lo(simde__m128i b, simde__m128i a) { return simde_mm_unpacklo_epi32(b, a); }
[[gnu::always_inline]] inline void PutV(PPCVRegister& r, simde__m128i v) {
  simde_mm_store_si128(reinterpret_cast<simde__m128i*>(r.u8), v);
}
[[gnu::always_inline]] inline bool Apart(uint32_t a, uint32_t an, uint32_t b, uint32_t bn) {
  return uint64_t(a) + an <= b || uint64_t(b) + bn <= a;
}

}

namespace n_820E33B0 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!On(kMatMul)) [[unlikely]] return false;
  const uint32_t sp = ctx.r1.u32, a = ctx.r4.u32, b = ctx.r5.u32, out = ctx.r3.u32 & ~15u, red = sp - 128u;
  if (sp & 15u) [[unlikely]] return false;
  if (!detail::Straight(red, 128) || !detail::Straight(a, 64) || !detail::Straight(b, 64) ||
      !detail::Straight(out, 64)) [[unlikely]]
    return false;
  if (!rr6::Apart(a, 64, red, 128) || !rr6::Apart(b, 64, red, 128)) [[unlikely]] return false;
  s.Hand(kMatMul, 64);
  const uint8_t* pa = ::banjo::hot::Raw(base, a);
  const uint8_t* pb = ::banjo::hot::Raw(base, b);
  if (!s.Note(red, 128)) [[unlikely]] return true;
  ::banjo::hot::Card(base, red, 128);
  uint8_t* r = ::banjo::hot::Raw(base, red);
  std::memcpy(r, pb, 64);
  std::memcpy(r + 64, pa, 64);
  using namespace rr6;
  simde__m128i v0 = LoadV(pb + 32);
  simde__m128i v11 = LoadV(pb);
  simde__m128i v13 = Hi(v0, v11);
  v11 = Lo(v0, v11);
  simde__m128i v9 = LoadV(pb + 48);
  simde__m128i v8 = LoadV(pb + 16);
  simde__m128i v12 = Hi(v9, v8);
  simde__m128i v7 = Lo(v9, v8);
  simde__m128i v10 = LoadV(pa);
  v0 = Hi(v12, v13);
  v13 = Lo(v12, v13);
  v12 = Hi(v7, v11);
  v11 = Lo(v7, v11);
  v9 = LoadV(pa + 16);
  ctx.fpscr.enableFlushMode();
  v7 = Dp(v10, v0);
  simde__m128i v3 = Dp(v10, v12);
  simde__m128i v2 = Dp(v10, v11);
  simde__m128i v6 = Dp(v10, v13);
  v10 = LoadV(pa + 48);
  simde__m128i v5 = Dp(v9, v0);
  v8 = LoadV(pa + 32);
  simde__m128i v4 = Dp(v9, v13);
  simde__m128i v1 = Dp(v9, v12);
  v9 = Dp(v9, v11);
  const simde__m128i v30 = Dp(v8, v12);
  const simde__m128i v28 = Dp(v10, v0);
  v12 = Dp(v10, v12);
  const simde__m128i v31 = Dp(v8, v0);
  const simde__m128i v29 = Dp(v8, v13);
  const simde__m128i v27 = Dp(v10, v13);
  const simde__m128i v26 = Dp(v10, v11);
  v8 = Dp(v8, v11);
  v0 = Hi(v3, v7);
  v13 = Hi(v2, v6);
  v11 = Hi(v1, v5);
  v10 = Hi(v9, v4);
  v0 = Hi(v13, v0);
  v13 = Hi(v12, v28);
  v12 = Hi(v10, v11);
  v9 = Hi(v30, v31);
  v11 = Hi(v26, v27);
  v8 = Hi(v8, v29);
  const simde__m128i row0 = v0;
  v0 = Hi(v11, v13);
  v10 = Hi(v8, v9);
  if (!s.Note(out, 64)) [[unlikely]] return true;
  ::banjo::hot::Card(base, out, 64);
  uint8_t* d = ::banjo::hot::Raw(base, out);
  StoreV(d, row0);
  StoreV(d + 16, v12);
  StoreV(d + 48, v0);
  StoreV(d + 32, v10);
  ctx.r5.s64 = ctx.r5.s64 + 64;
  ctx.r9.s64 = ctx.r3.s64 + 48;
  ctx.r10.s64 = ctx.r3.s64 + 32;
  PutV(ctx.v0, v0);
  PutV(ctx.v1, v1);
  PutV(ctx.v2, v2);
  PutV(ctx.v3, v3);
  PutV(ctx.v4, v4);
  PutV(ctx.v5, v5);
  PutV(ctx.v6, v6);
  PutV(ctx.v7, v7);
  PutV(ctx.v8, v8);
  PutV(ctx.v9, v9);
  PutV(ctx.v10, v10);
  PutV(ctx.v11, v11);
  PutV(ctx.v12, v12);
  PutV(ctx.v13, v13);
  return true;
}

}

namespace n_82153688 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!On(kMatTranspose)) [[unlikely]] return false;
  const uint32_t sp = ctx.r1.u32, m = ctx.r4.u32, out = ctx.r3.u32 & ~15u, red = sp - 64u;
  if (sp & 15u) [[unlikely]] return false;
  if (!detail::Straight(red, 64) || !detail::Straight(m, 64) || !detail::Straight(out, 64)) [[unlikely]] return false;
  if (!rr6::Apart(m, 64, red, 64)) [[unlikely]] return false;
  s.Hand(kMatTranspose, 64);
  const uint8_t* pm = ::banjo::hot::Raw(base, m);
  if (!s.Note(red, 64)) [[unlikely]] return true;
  ::banjo::hot::Card(base, red, 64);
  std::memcpy(::banjo::hot::Raw(base, red), pm, 64);
  using namespace rr6;
  simde__m128i v12 = LoadV(pm + 32);
  simde__m128i v10 = LoadV(pm + 48);
  simde__m128i v9 = LoadV(pm + 16);
  simde__m128i v13 = Hi(v10, v9);
  simde__m128i v11 = LoadV(pm);
  simde__m128i v0 = Hi(v12, v11);
  v12 = Lo(v12, v11);
  v11 = Lo(v10, v9);
  v10 = Hi(v13, v0);
  v0 = Lo(v13, v0);
  v13 = Hi(v11, v12);
  v12 = Lo(v11, v12);
  if (!s.Note(out, 64)) [[unlikely]] return true;
  ::banjo::hot::Card(base, out, 64);
  uint8_t* d = ::banjo::hot::Raw(base, out);
  StoreV(d, v10);
  StoreV(d + 16, v0);
  StoreV(d + 32, v13);
  StoreV(d + 48, v12);
  ctx.r9.s64 = ctx.r3.s64 + 48;
  ctx.r10.s64 = ctx.r3.s64 + 32;
  PutV(ctx.v0, v0);
  PutV(ctx.v9, v9);
  PutV(ctx.v10, v10);
  PutV(ctx.v11, v11);
  PutV(ctx.v12, v12);
  PutV(ctx.v13, v13);
  return true;
}

}

namespace n_8213EAB0 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!On(kVecMat)) [[unlikely]] return false;
  const uint32_t sp = ctx.r1.u32, vec = ctx.r4.u32 & ~15u, m = ctx.r5.u32, out = ctx.r3.u32 & ~15u, red = sp - 64u;
  if (sp & 15u) [[unlikely]] return false;
  if (!detail::Straight(red, 64) || !detail::Straight(m, 64) || !detail::Straight(vec, 16) ||
      !detail::Straight(out, 16)) [[unlikely]]
    return false;
  if (!rr6::Apart(m, 64, red, 64) || !rr6::Apart(vec, 16, red, 64)) [[unlikely]] return false;
  s.Hand(kVecMat, 16);
  const uint8_t* pm = ::banjo::hot::Raw(base, m);
  if (!s.Note(red, 64)) [[unlikely]] return true;
  ::banjo::hot::Card(base, red, 64);
  std::memcpy(::banjo::hot::Raw(base, red), pm, 64);
  uint64_t last;
  std::memcpy(&last, pm + 56, 8);
  using namespace rr6;
  simde__m128i v0 = LoadV(::banjo::hot::Raw(base, vec));
  simde__m128i v11 = LoadV(pm + 32);
  simde__m128i v10 = LoadV(pm);
  simde__m128i v13 = Hi(v11, v10);
  v11 = Lo(v11, v10);
  simde__m128i v9 = LoadV(pm + 48);
  simde__m128i v8 = LoadV(pm + 16);
  simde__m128i v12 = Hi(v9, v8);
  v10 = Lo(v9, v8);
  v9 = Hi(v12, v13);
  v13 = Lo(v12, v13);
  v12 = Hi(v10, v11);
  v11 = Lo(v10, v11);
  ctx.fpscr.enableFlushMode();
  v10 = Dp(v0, v9);
  v13 = Dp(v0, v13);
  v12 = Dp(v0, v12);
  v0 = Dp(v0, v11);
  v12 = Hi(v12, v10);
  v0 = Hi(v0, v13);
  v0 = Hi(v0, v12);
  if (!s.Note(out, 16)) [[unlikely]] return true;
  ::banjo::hot::Card(base, out, 16);
  StoreV(::banjo::hot::Raw(base, out), v0);
  ctx.r9.u64 = __builtin_bswap64(last);
  ctx.r10.s64 = ctx.r1.s64;
  PutV(ctx.v0, v0);
  PutV(ctx.v8, v8);
  PutV(ctx.v9, v9);
  PutV(ctx.v10, v10);
  PutV(ctx.v11, v11);
  PutV(ctx.v12, v12);
  PutV(ctx.v13, v13);
  return true;
}

}

}
