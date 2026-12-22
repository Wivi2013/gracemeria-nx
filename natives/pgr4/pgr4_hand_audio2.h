namespace pgr4a2 {

[[gnu::always_inline]] inline simde__m128 LdV(uint8_t* base, uint32_t a) {
  return simde_mm_castsi128_ps(REX_BSWAP128(simde_mm_load_si128((simde__m128i*)::banjo::hot::Raw(base, a))));
}
[[gnu::always_inline]] inline void StV(uint8_t* base, uint32_t a, simde__m128 v) {
  simde_mm_store_si128((simde__m128i*)::banjo::hot::Raw(base, a), REX_BSWAP128(simde_mm_castps_si128(v)));
}
[[gnu::always_inline]] inline void SetV(PPCVRegister& r, simde__m128 v) { simde_mm_store_ps(r.f32, v); }

}

namespace n_82912960 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  using namespace pgr4a2;
  if (!katamari::KOn(kP4RampMix)) [[unlikely]] return false;
  const uint32_t dst = ctx.r3.u32, src = ctx.r4.u32, gp = ctx.r5.u32 & ~15u, stp = ctx.r6.u32 & ~15u;
  const uint32_t n = ctx.r7.u32, sp = ctx.r1.u32;
  const uint32_t lines = (n >> 5) & 0x1FFFFFFu, quads = n >> 2;
  const uint32_t blocks = quads ? ((quads - 1u) >> 2) + 1u : 0u;
  const uint32_t len = 64u * blocks;
  if (((dst | src) & 15u) || !detail::Straight(gp, 16) || !detail::Straight(stp, 16) ||
      !detail::Straight(sp - 8u, 8)) [[unlikely]]
    return false;
  if (len && (!detail::Straight(dst, len) || !detail::Straight(src, len) || pgr4::Overlap(dst, len, sp - 8u, 8)))
      [[unlikely]]
    return false;
  if (lines && !detail::Straight(dst, 128u * lines)) [[unlikely]] return false;
  s.Hand(kP4RampMix, n);
  if (!s.Note(sp - 8u, 8)) [[unlikely]] return true;
  if (len && !s.Note(dst, len)) [[unlikely]] return true;
  REX_DEAD_SAVE(pgr4a::PutD(base, sp - 8u, 0));
  uint64_t r9 = ctx.r9.u64;
  const uint64_t lines64 = lines;
  for (uint32_t i = 0; i < lines; ++i) {
    r9 = uint32_t(i << 7);
    REX_PREFETCH(uint32_t(r9) + dst, 0);
  }
  simde__m128 v0 = LdV(base, stp);
  ctx.fpscr.enableFlushMode();
  simde__m128 v11 = simde_mm_add_ps(v0, v0);
  simde__m128 v13 = LdV(base, gp);
  simde__m128 v12 = simde_mm_add_ps(v13, v0);
  simde__m128 v10 = simde_mm_add_ps(v11, v0);
  v0 = simde_mm_add_ps(v11, v11);
  v11 = simde_mm_add_ps(v13, v11);
  v10 = simde_mm_add_ps(v13, v10);
  if (!quads) {
    ctx.r9.u64 = r9;
    ctx.r10.u64 = lines64;
    SetV(ctx.v0, v0);
    SetV(ctx.v10, v10);
    SetV(ctx.v11, v11);
    SetV(ctx.v12, v12);
    SetV(ctx.v13, v13);
    return true;
  }
  simde__m128 v1{}, v2{}, v3{}, v4{}, v5{}, v6{}, v7{}, v8{}, v9{};
  uint32_t d = dst, q = src;
  for (uint32_t b = 0; b < blocks; ++b, d += 64u, q += 64u) {
    v8 = v13;
    v9 = LdV(base, d + 48);
    v4 = LdV(base, q + 48);
    v3 = LdV(base, q);
    v7 = v12;
    v6 = v11;
    v9 = REX_VMADDFP(v4, v10, v9);
    v2 = LdV(base, d);
    v8 = REX_VMADDFP(v3, v8, v2);
    v5 = LdV(base, q + 32);
    v4 = LdV(base, q + 16);
    v13 = simde_mm_add_ps(v13, v0);
    v1 = LdV(base, d + 16);
    v3 = LdV(base, d + 32);
    v7 = REX_VMADDFP(v4, v7, v1);
    v6 = REX_VMADDFP(v5, v6, v3);
    v12 = simde_mm_add_ps(v12, v0);
    v11 = simde_mm_add_ps(v11, v0);
    v10 = simde_mm_add_ps(v10, v0);
    StV(base, d + 48, v9);
    StV(base, d, v8);
    StV(base, d + 16, v7);
    StV(base, d + 32, v6);
  }
  pgr4a::CardV(base, dst, len);
  const uint64_t r5 = ctx.r3.u64 - ctx.r4.u64;
  const uint64_t r11 = ctx.r4.u64 + 32u + 64u * uint64_t(blocks - 1u);
  const uint64_t r10e = ctx.r3.u64 + 48u + 64u * uint64_t(blocks - 1u);
  ctx.r3.s64 = -32;
  ctx.r4.s64 = -16;
  ctx.r5.u64 = r5;
  ctx.r6.u64 = r5 + r11;
  ctx.r7.u64 = r10e - 32u;
  ctx.r8.u64 = r10e - 48u;
  ctx.r9.u64 = 0;
  ctx.r10.u64 = r10e + 64u;
  SetV(ctx.v0, v0);
  SetV(ctx.v1, v1);
  SetV(ctx.v2, v2);
  SetV(ctx.v3, v3);
  SetV(ctx.v4, v4);
  SetV(ctx.v5, v5);
  SetV(ctx.v6, v6);
  SetV(ctx.v7, v7);
  SetV(ctx.v8, v8);
  SetV(ctx.v9, v9);
  SetV(ctx.v10, v10);
  SetV(ctx.v11, v11);
  SetV(ctx.v12, v12);
  SetV(ctx.v13, v13);
  return true;
}

}

namespace n_826A4B88 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4XMemCpy)) [[unlikely]] return false;
  const uint32_t dst = ctx.r3.u32, src = ctx.r4.u32, n = ctx.r5.u32, sp = ctx.r1.u32;
  const uint32_t F = sp - 176u;
  if (!n || !detail::Straight(dst, n) || !detail::Straight(src, n) || pgr4::Overlap(dst, n, src, n) ||
      !detail::Straight(F, 128) || pgr4::Overlap(dst, n, F, 128) || pgr4::Overlap(src, n, F, 128)) [[unlikely]]
    return false;
  if (n < 16) {
    uint32_t left = n, at = src;
    if (left >= 8 && !(at & 7u)) left -= 8, at += 8;
    if (!(at & 3u) && left >= 4) left &= 3u;
    if (left && pgr4::GetW(base, 0x82A639D0u) != 1u) [[unlikely]] return false;
  }
  s.Hand(kP4XMemCpy, n);
  if (!s.Note(F, 128) || !s.Note(dst, n)) [[unlikely]] return true;
  pgr4::PutW(base, F, sp);
  if (n >= 16) {
    const uint32_t head = (0u - dst) & 15u;
    const uint32_t rest = n - head;
    uint32_t r8 = ((0u - dst) >> 4) & 7u;
    if ((rest >> 4) < r8) r8 = rest >> 4;
    const uint32_t r28 = (rest - (r8 << 4)) & 0xFFFFFF80u;
    const uint32_t r10 = r28 < 128u ? r28 : 128u;
    pgr4::PutW(base, F + 88, r8);
    pgr4::PutW(base, F + 92, r28);
    pgr4::PutW(base, F + 84, r10);
    pgr4::PutW(base, F + 80, r10 ? 128u : 0u);
    const uint32_t r31 = src + head;
    simde_mm_store_si128((simde__m128i*)::banjo::hot::Raw(base, (F + 96u) & ~15u),
                         REX_BSWAP128(simde_mm_load_si128((simde__m128i*)&VectorShiftTableL[(r31 & 0xF) * 16])));
  }
  std::memmove(::banjo::hot::Raw(base, dst), ::banjo::hot::Raw(base, src), n);
  pgr4a::CardV(base, dst, n);
  return true;
}

}

namespace n_82818178 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4Pcm16)) [[unlikely]] return false;
  const uint32_t n = ctx.r3.u32, in = ctx.r4.u32, out = ctx.r5.u32, sp = ctx.r1.u32;
  const uint32_t F = sp - 192u;
  if (n > 1024u || (out & 3u) || !detail::Straight(F, 112) || !detail::Straight(in, 2u * n + 2u) ||
      !detail::Straight(out, 4u * n + 4u) || pgr4::Overlap(out, 4u * n, in, 2u * n) ||
      pgr4::Overlap(out, 4u * n, F, 112) || pgr4::Overlap(in, 2u * n, F, 112)) [[unlikely]]
    return false;
  uint32_t i = 0;
  uint32_t head = 0;
  if (out & 15u)
    for (uint32_t r8 = out & 15u; r8 < 16u && head < n; r8 += 4u) ++head;
  i = head;
  uint32_t e = (((n - i) & ~31u) + i) & ~31u;
  if (i < e) i += 32u * (((e - i - 1u) >> 5) + 1u);
  e = (((n - i) & ~7u) + i) & ~7u;
  if (i < e) i += 8u * (((e - i - 1u) >> 3) + 1u);
  const uint32_t quad_from = i;
  uint32_t quads = 0;
  if (int32_t(n - i) >= 4) quads = ((n - i - 4u) >> 2) + 1u;
  i += 4u * quads;
  if (i > n) [[unlikely]] return false;
  s.Hand(kP4Pcm16, n);
  if (!s.Note(F, 112) || !s.Note(out, 4u * n)) [[unlikely]] return true;
  pgr4::PutW(base, F, sp);
  const uint8_t* p = ::banjo::hot::Raw(base, in);
  uint8_t* q = ::banjo::hot::Raw(base, out);
  for (uint32_t k = 0; k < n; ++k) {
    uint16_t h;
    std::memcpy(&h, p + 2u * k, 2);
    const float f = float(int16_t(__builtin_bswap16(h))) * 0x1p-15f;
    const uint32_t w = __builtin_bswap32(std::bit_cast<uint32_t>(f));
    std::memcpy(q + 4u * k, &w, 4);
  }
  pgr4a::CardV(base, out, 4u * n);
  auto sample = [&](uint32_t k) {
    uint16_t h;
    std::memcpy(&h, p + 2u * k, 2);
    return uint64_t(int64_t(int16_t(__builtin_bswap16(h))));
  };
  if (head) pgr4a::PutD(base, F + 80, sample(head - 1u));
  if (quads) {
    const uint32_t k = quad_from + 4u * (quads - 1u);
    for (uint32_t j = 0; j < 4; ++j) pgr4a::PutD(base, F + 80 + 8 * j, sample(k + j));
  }
  if (i < n) pgr4a::PutD(base, F + 104, sample(n - 1u));
  ctx.fpscr.disableFlushMode();
  ctx.r3.u64 = i;
  return true;
}

}
