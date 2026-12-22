#pragma once

namespace zumasrevenge::hot::h_826067D8 {

constexpr uint32_t kStrideVa = 0x82981FB4;

template <bool kLog>
inline void Body(PPCContext& ctx, uint8_t* base) {
  const uint32_t dst = ctx.r3.u32, n = ctx.r5.u32;
  const bool wraps = uint64_t(dst) + n > 0x100000000ull;
  const bool splits = n && ((dst >= 0xE0000000u) != (dst + n - 1 >= 0xE0000000u));
  if (wraps || splits || (n >= 16 && Ld32(base, kStrideVa) != 16)) [[unlikely]] {
    if constexpr (kLog) n_826067D8::NativeLogged(ctx, base); else n_826067D8::Native(ctx, base);
    return;
  }
  REX_FUNC_PROLOGUE();
  const uint64_t lr = ctx.lr;
  ctx.lr = 0x826067E0;
  if (n < 16) {
    ctx.r12.u64 = lr;
    if (n == 0) {
      ctx.r10.u64 = ctx.r3.u64;
      ctx.r11.s64 = 0;
      return;
    }
    if constexpr (kLog) ::zumasrevenge::hot::LogBefore(base, dst, n);
    std::memset(Raw(base, dst), ctx.r4.u8, n);
    ctx.r10.s64 = ctx.r4.s8;
    ctx.r11.s64 = n;
    return;
  }
  PPCVRegister v0, v12, v13;
  simde_mm_store_si128((simde__m128i*)v0.u8, simde_mm_set1_epi8(char(0x4)));
  simde_mm_store_si128((simde__m128i*)v13.u8,
                       simde_mm_load_si128((simde__m128i*)&VectorShiftTableL[(ctx.r4.u32 & 0xF) * 16]));
  PPCRegister r8, r9, r10, r11, r5, r4, r6, r7;
  r8.s64 = ctx.r4.s32 >> 4;
  simde_mm_store_si128((simde__m128i*)v12.u8,
                       simde_mm_load_si128((simde__m128i*)&VectorShiftTableL[(r8.u32 & 0xF) * 16]));
  {
    simde__m128i a = simde_mm_load_si128((simde__m128i*)v12.u8);
    simde__m128i b = simde_mm_load_si128((simde__m128i*)v0.u8);
    simde__m128i shift = simde_mm_and_si128(b, simde_mm_set1_epi8(0x7));
    simde_mm_store_si128((simde__m128i*)v0.u8, rex::ppc::simde_mm_sllv_epi8(a, shift));
  }
  simde_mm_store_si128((simde__m128i*)v0.u8, simde_mm_or_si128(simde_mm_load_si128((simde__m128i*)v13.u8),
                                                                simde_mm_load_si128((simde__m128i*)v0.u8)));
  simde_mm_store_si128((simde__m128i*)v0.u8,
                       simde_mm_shuffle_epi8(simde_mm_load_si128((simde__m128i*)v0.u8), simde_mm_set1_epi8(char(0xF))));
  r4 = ctx.r4;
  r5 = ctx.r5;
  r10 = ctx.r3;
  r11.s64 = static_cast<int64_t>(-ctx.r3.u64);
  r9.s64 = r11.s32 >> 4;
  r9.u64 = r9.u32 & 0x7;
  r11.u64 = r11.u32 & 0xF;
  if (r11.u32 != 0) {
    r5.u64 = r5.u64 - r11.u64;
    r10.u64 = r11.u64 + ctx.r3.u64;
  }
  r11.u64 = r5.u32 >> 4;
  if (r11.u32 < r9.u32) r9.u64 = r11.u64;
  r6.u64 = 16;
  r10.u64 = r10.u64 + r6.u64 * r9.u32;
  r11.u64 = uint32_t(r9.u32 << 4);
  r9.u64 = r4.u32 & 0xFF;
  r7.u64 = r5.u64 - r11.u64;
  r11.u64 = r7.u32 >> 7;
  if (r9.s32 == 0) {
    r10.s64 = r10.s64 + int64_t(128) * r11.u32;
  } else {
    const uint32_t ahead = r11.u32 < 4 ? r11.u32 : 4;
    r8.u64 = ahead ? uint32_t((ahead - 1) << 7) : ahead;
    r9.s64 = 0;
    if (r11.u32 != 0) {
      r8.s64 = 112;
      r5.s64 = 32;
      r4.s64 = 48;
      r9.s64 = r11.u32;
      r10.s64 = r10.s64 + int64_t(128) * r11.u32;
    }
  }
  r11.u64 = uint32_t(r11.u32 << 7);
  r11.u64 = r7.u64 - r11.u64;
  if (r11.u32 >= 16) {
    r9.u64 = r11.u32 >> 4;
    r10.u64 = r10.u64 + r6.u64 * r9.u32;
    r11.s64 = r11.s64 - int64_t(16) * r9.u32;
  }
  if constexpr (kLog) ::zumasrevenge::hot::LogBefore(base, dst, n);
  std::memset(Raw(base, dst), ctx.r4.u8, n);
  ctx.r4 = r4;
  ctx.r5 = r5;
  ctx.r6 = r6;
  ctx.r7 = r7;
  ctx.r8 = r8;
  ctx.r9 = r9;
  ctx.r10 = r10;
  ctx.r11 = r11;
  ctx.r12.u64 = lr;
  ctx.v0 = v0;
  ctx.v12 = v12;
  ctx.v13 = v13;
}

inline void Native(PPCContext& ctx, uint8_t* base) { Body<false>(ctx, base); }
inline void NativeLogged(PPCContext& ctx, uint8_t* base) { Body<true>(ctx, base); }

}
