namespace n_822E4698 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kN822E4698)) [[unlikely]] return false;
  const uint32_t count = ctx.r4.u32;
  if (count == 0) {
    ctx.r10.s64 = 0;
    return true;
  }
  if (count >= (1u << 22)) [[unlikely]] return false;
  const uint32_t start = ctx.r3.u32 & ~127u, len = count << 10;
  if (!detail::Straight(start, len)) [[unlikely]] return false;
  s.Hand(kN822E4698, len);
  if (!s.Note(start, len)) [[unlikely]] return true;
  ::banjo::hot::Card(base, start, len);
  std::memset(::banjo::hot::Raw(base, start), 0, len);
  ctx.r5.s64 = 640;
  ctx.r6.s64 = 512;
  ctx.r7.s64 = 384;
  ctx.r8.s64 = 896;
  ctx.r9.s64 = 768;
  ctx.r10.s64 = count;
  return true;
}

}

namespace n_822EA3C0 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kN822EA3C0)) [[unlikely]] return false;
  const uint32_t dst = ctx.r3.u32 & ~15u, src = ctx.r4.u32 & ~15u;
  const uint32_t lead = ctx.r3.u32 & 16u;
  const uint32_t w0 = dst - lead, wlen = 1024u + lead;
  if (uint32_t(src - w0) < wlen || uint32_t(w0 - src) < 1024u) [[unlikely]] return false;
  if (!detail::Straight(w0, wlen) || !detail::Straight(src, 1024u)) [[unlikely]] return false;
  s.Hand(kN822EA3C0, 1024);
  if (!s.Note(w0, wlen)) [[unlikely]] return true;
  ::banjo::hot::Card(base, w0, wlen);
  blur_copy::Copy64s(::banjo::hot::Raw(base, dst), ::banjo::hot::Raw(base, src), 1024);
  if (lead) std::memset(::banjo::hot::Raw(base, w0), 0, 16);
  const int64_t r3 = ctx.r3.s64;
  ctx.r3.s64 = 96;
  ctx.r4.s64 = 112;
  ctx.r5.s64 = 144;
  ctx.r6.s64 = 160;
  ctx.r7.s64 = 176;
  ctx.r8.s64 = 192;
  ctx.r9.s64 = 208;
  ctx.r10.s64 = r3 + 1056;
  return true;
}

}

namespace n_822EA500 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kN822EA500)) [[unlikely]] return false;
  const uint32_t sp = ctx.r6.u32;
  if ((sp & 15u) > 12u) [[unlikely]] return false;
  const uint64_t r3 = ctx.r3.u64, r4 = ctx.r4.u64, r5 = ctx.r5.u64;
  const bool zero = (r4 - r3) != 0 && (r5 - r3) != 0;
  const uint32_t d = uint32_t(r3) & ~15u, pa = uint32_t(r4) & ~15u, pb = uint32_t(r5) & ~15u;
  const uint32_t lead = zero ? (uint32_t(r3) & 16u) : 0u;
  const uint32_t w0 = d - lead, wlen = 1024u + lead;
  const auto apart = [w0, wlen](uint32_t p) { return !(uint32_t(p - w0) < wlen || uint32_t(w0 - p) < 1024u); };
  if ((r4 != r3 && !apart(pa)) || (r5 != r3 && !apart(pb))) [[unlikely]] return false;
  if (!detail::Straight(w0, wlen) || !detail::Straight(pa, 1024u) || !detail::Straight(pb, 1024u)) [[unlikely]]
    return false;
  const uint8_t* q = ::banjo::hot::Raw(base, sp);
  const uint32_t sbits = uint32_t(q[0]) << 24 | uint32_t(q[1]) << 16 | uint32_t(q[2]) << 8 | uint32_t(q[3]);
  s.Hand(kN822EA500, 1024);
  if (!s.Note(w0, wlen)) [[unlikely]] return true;
  ::banjo::hot::Card(base, w0, wlen);
  if (lead) std::memset(::banjo::hot::Raw(base, w0), 0, 16);
  ctx.fpscr.enableFlushMode();
  const simde__m128 sv = simde_mm_castsi128_ps(simde_mm_set1_epi32(int32_t(sbits)));
  const uint8_t* ap = ::banjo::hot::Raw(base, pa);
  const uint8_t* bp = ::banjo::hot::Raw(base, pb);
  uint8_t* dp = ::banjo::hot::Raw(base, d);
  using blur_swap::LaneRev;
  simde__m128 av[16], bv[16], rv[16];
  for (uint32_t blk = 0; blk < 4; ++blk) {
    const uint32_t o = blk * 256u;
    for (uint32_t j = 0; j < 16; ++j) {
      av[j] = blur_swap::LoadWords(ap + o + 16 * j);
      bv[j] = blur_swap::LoadWords(bp + o + 16 * j);
    }
    for (uint32_t j = 0; j < 16; ++j) rv[j] = REX_VMADDFP(sv, bv[j], av[j]);
    for (uint32_t j = 0; j < 16; ++j) blur_swap::StoreWords(dp + o + 16 * j, rv[j]);
  }
  simde_mm_store_ps(ctx.v0.f32, sv);
  simde_mm_store_ps(ctx.v1.f32, LaneRev(av[12]));
  simde_mm_store_ps(ctx.v2.f32, LaneRev(av[11]));
  simde_mm_store_ps(ctx.v3.f32, LaneRev(av[10]));
  simde_mm_store_ps(ctx.v4.f32, LaneRev(av[9]));
  simde_mm_store_ps(ctx.v5.f32, LaneRev(rv[8]));
  simde_mm_store_ps(ctx.v6.f32, LaneRev(rv[9]));
  simde_mm_store_ps(ctx.v7.f32, LaneRev(rv[10]));
  simde_mm_store_ps(ctx.v8.f32, LaneRev(bv[11]));
  simde_mm_store_ps(ctx.v9.f32, LaneRev(rv[11]));
  simde_mm_store_ps(ctx.v10.f32, LaneRev(rv[12]));
  simde_mm_store_ps(ctx.v11.f32, LaneRev(rv[13]));
  simde_mm_store_ps(ctx.v12.f32, LaneRev(rv[14]));
  simde_mm_store_ps(ctx.v13.f32, LaneRev(rv[15]));
  ctx.r3.s64 = 112;
  ctx.r4.s64 = 144;
  ctx.r5.s64 = 160;
  ctx.r6.s64 = 176;
  ctx.r7.s64 = 192;
  ctx.r8.s64 = 208;
  ctx.r9.s64 = int64_t(r5) + 1056;
  ctx.r10.s64 = int64_t(r3) + 1056;
  return true;
}

}

namespace n_822EE628 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kN822EE628)) [[unlikely]] return false;
  const auto word = [base](uint32_t a) {
    const uint8_t* p = ::banjo::hot::Raw(base, a);
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | uint32_t(p[3]);
  };
  const uint32_t job = ctx.r3.u32;
  uint32_t n = word(job + 20u);
  if (n == 0) return true;
  const uint32_t table = word(job + 16u);
  uint32_t dst = 0, b = 0;
  s.Hand(kN822EE628, 0);
  for (uint32_t i = 0; i < n; ++i) {
    const uint32_t e = table + 16u * i;
    dst = word(e);
    const uint32_t a = word(e + 4u);
    b = word(e + 8u);
    const uint32_t d16 = dst & ~15u, a16 = a & ~15u, b16 = b & ~15u;
    const bool zero = b != dst && a != dst;
    const uint32_t lead = zero ? (dst & 16u) : 0u;
    if (!s.Note(d16 - lead, 1024u + lead)) [[unlikely]] return true;
    ::banjo::hot::Card(base, d16 - lead, 1024u + lead);
    if (zero)
      for (uint32_t k = 0; k < 8; ++k) std::memset(::banjo::hot::Raw(base, (dst + 128u * k) & ~31u), 0, 32);
    ctx.fpscr.enableFlushMode();
    for (uint32_t blk = 0; blk < 4; ++blk) {
      const uint32_t o = blk * 256u;
      simde__m128 av[16], bv[16];
      for (uint32_t j = 0; j < 16; ++j) {
        av[j] = blur_swap::LoadWords(::banjo::hot::Raw(base, a16 + o + 16u * j));
        bv[j] = blur_swap::LoadWords(::banjo::hot::Raw(base, b16 + o + 16u * j));
      }
      for (uint32_t j = 0; j < 16; ++j)
        blur_swap::StoreWords(::banjo::hot::Raw(base, d16 + o + 16u * j), simde_mm_add_ps(av[j], bv[j]));
    }
    n = word(job + 20u);
  }
  ctx.r4.s64 = 160;
  ctx.r5.s64 = 176;
  ctx.r6.s64 = 192;
  ctx.r7.s64 = 208;
  ctx.r8.s64 = 128;
  ctx.r9.u64 = uint64_t(b) + 1056u;
  ctx.r10.u64 = uint64_t(dst) + 1056u;
  return true;
}

}

namespace blur_jq34 {
[[gnu::always_inline]] inline uint32_t LoadW(uint8_t* base, uint32_t ea) {
  const uint8_t* p = ::banjo::hot::Raw(base, ea);
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | uint32_t(p[3]);
}
[[gnu::always_inline]] inline float LoadF(uint8_t* base, uint32_t ea) {
  const uint32_t w = LoadW(base, ea);
  float f;
  std::memcpy(&f, &w, 4);
  return f;
}
[[gnu::always_inline]] inline void StoreW(uint8_t* base, uint32_t ea, uint32_t w) {
  uint8_t* p = ::banjo::hot::Raw(base, ea);
  p[0] = uint8_t(w >> 24);
  p[1] = uint8_t(w >> 16);
  p[2] = uint8_t(w >> 8);
  p[3] = uint8_t(w);
}
[[gnu::always_inline]] inline void StoreD(uint8_t* base, uint32_t ea, uint64_t d) {
  StoreW(base, ea, uint32_t(d >> 32));
  StoreW(base, ea + 4u, uint32_t(d));
}
}
