#include <atomic>
#if defined(SSASR_NO_AB)
#include "renut_engine/gpu/ssasr_no_ab.h"
#else
namespace banjo::renut_gpu {
extern std::atomic<int> g_ab_off;
}
#endif

namespace banjo::hand {

enum : uint32_t {
  kMemcpy = 0,
  kMemset = 1,
  kConstants = 2,
  kFlush = 3,
  kAudioFilter = 4,
  kXAudioMix = 5,
  kMatCopy = 6,
  kMatMul = 7,
  kMatTranslation = 8,
  kMatIdentity = 9,
  kMatCompare = 10,
  kCopyWords = 11,
  kStringHash = 12,
  kVec4Update = 13,
  kMatProduct = 14,
  kVecSet = 15,
  kSphereBox = 16,
  kRotate = 17,
  kTransform = 18,
  kIntegrate = 19,
  kSine = 20,
  kXformChain = 21,
  kBoxTest = 22,
  kXlateMul = 23,
  kReverb = 24,
  kGameMemcpy = 25,
  kTrail = 26,
  kTreeFind = 27,
  kInverseArray = 28,
  kNative_82508480 = 29,
  kNative_825405D8 = 30,
  kNative_82468C28 = 31,
  kNative_824507D8 = 32,
  kNative_8244F008 = 33,
  kNative_82469D78 = 34,
  kNative_82456A70 = 35,
  kNative_8263C5A0 = 36,
  kNatives = 37
};
extern uint8_t g_state[kNatives];
uint8_t Init(uint32_t which);
[[gnu::always_inline]] inline bool On(uint32_t which) {
#if defined(REX_SSASR_NATIVES_FIXED)
  (void)which;
  return true;
#endif
  const uint8_t state = g_state[which];
  if (state == 2) [[likely]] return true;
  return state == 0 && Init(which) == 2;
}

}

namespace banjo::hand {

namespace n_8216F670 {

constexpr uint32_t kStepVa = 0x826603E4u;

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kGameMemcpy)) [[unlikely]] return false;
  const uint32_t dst = ctx.r3.u32, src = ctx.r4.u32, n = ctx.r5.u32, sp = ctx.r1.u32, frame = sp - 176u;
  if (sp < 176u) [[unlikely]] return false;
  if (n) {
    const uint64_t d = dst, p = src, f = frame, e = sp;
    if (d < p + n && p < d + n) [[unlikely]] return false;
    if (!detail::Straight(dst, n) || !detail::Straight(src, n)) [[unlikely]] return false;
    if ((d < e && f < d + n) || (p < e && f < p + n)) [[unlikely]] return false;
    if (n < 16) {
      uint32_t at = src, left = n;
      if (left >= 8 && (at & 7u) == 0) {
        at += 8;
        left -= 8;
      }
      if ((at & 3u) == 0 && left >= 4) left &= 3u;
      if (left) {
        uint32_t step;
        std::memcpy(&step, ::banjo::hot::Raw(base, kStepVa), 4);
        if (__builtin_bswap32(step) != 1u) [[unlikely]] return false;
      }
    }
  }
  s.Hand(kGameMemcpy, n);
#if !defined(REX_BACK_CHAIN_ELIDE)
  if (!s.Note(frame, 4)) [[unlikely]] return true;
  {
    const uint32_t chain = __builtin_bswap32(sp);
    std::memcpy(::banjo::hot::Raw(base, frame), &chain, 4);
  }
#endif
  if (n >= 16) {
    const uint32_t shifted = src + ((0u - dst) & 0xFu);
    const uint32_t ea = (frame + 96u) & ~0xFu;
    if (!s.Note(ea, 16)) [[unlikely]] return true;
    simde_mm_store_si128((simde__m128i*)::banjo::hot::Raw(base, ea),
                         REX_BSWAP128(simde_mm_load_si128((const simde__m128i*)&VectorShiftTableL[(shifted & 0xFu) * 16])));
  }
  if (n == 0) return true;
  if (!s.Note(dst, n)) [[unlikely]] return true;
  ::banjo::hot::Card(base, dst, n);
  uint8_t* const to = ::banjo::hot::Raw(base, dst);
  const uint8_t* const from = ::banjo::hot::Raw(base, src);
  if (n <= 64) {
    detail::CopySmall(to, from, n);
  } else if (n <= 128) {
    detail::CopyMedium(to, from, n);
  } else if (n <= 512) {
    uint32_t k = 0;
    for (; k + 64 <= n; k += 64)
      std::memcpy(to + k, from + k, 64);
    if (k < n)
      detail::CopySmall(to + k, from + k, n - k);
  } else {
    std::memcpy(to, from, n);
  }
  return true;
}

}

}

REX_EXTERN(__imp__sub_82456D90);

namespace banjo::hand {

namespace n_82456D90 {

using V = simde__m128;
using VI = simde__m128i;

[[gnu::always_inline]] inline V LoadV(uint8_t* base, uint32_t ea) {
  return simde_mm_castsi128_ps(REX_BSWAP128(simde_mm_load_si128((simde__m128i*)REX_RAW_ADDR(ea & ~0xFu))));
}
[[gnu::always_inline]] inline void StoreV(uint8_t* base, uint32_t ea, V v) {
  simde_mm_store_si128((simde__m128i*)REX_RAW_ADDR(ea & ~0xFu), REX_BSWAP128(simde_mm_castps_si128(v)));
}
struct Consts {
  V v0, v1, v2, v3, v63;
};

[[gnu::always_inline]] inline V Vnmsub(V a, V b, V c) {
#if (defined(__aarch64__) || defined(_M_ARM64)) && defined(REX_VMX_FUSED_MADD)
  const float32x4_t t = vfmaq_f32(vnegq_f32(simde__m128_to_neon_f32(c)), simde__m128_to_neon_f32(a),
                                  simde__m128_to_neon_f32(b));
  const uint32x4_t nan = vmvnq_u32(vceqq_f32(t, t));
  return simde__m128_from_neon_f32(vbslq_f32(nan, t, vnegq_f32(t)));
#else
  return REX_VNMSUBFP(a, b, c);
#endif
}

[[gnu::always_inline]] inline void Invert(const Consts& c, V v61, V v60, V v59, V v46, V out[4]) {
#define SH(v, imm) simde_mm_castsi128_ps(simde_mm_shuffle_epi32(simde_mm_castps_si128(v), imm))
  const V v8a = SH(v61, 0x78);
  const V v11a = SH(v60, 0x9C);
  const V v9a = SH(v59, 0x9C);
  const V v58 = SH(v60, 0x78);
  const V v57 = SH(v61, 0x9C);
  V v7 = simde_mm_mul_ps(v11a, v8a);
  const V v56 = SH(v59, 0x78);
  V v6 = simde_mm_mul_ps(v9a, v58);
  V v12 = v58;
  V v13 = v57;
  V v10 = v56;
  V v5 = simde_mm_mul_ps(v57, v56);
  v7 = Vnmsub(v13, v12, v7);
  v13 = Vnmsub(v11a, v10, v6);
  v12 = Vnmsub(v9a, v8a, v5);
  v10 = SH(v7, 0xFF);
  v6 = v7;
  const V v4 = SH(v7, 0x55);
  const V v55 = v13;
  v13 = v12;
  V v11 = SH(v12, 0xFF);
  v12 = SH(v12, 0xAA);
  const V v54 = simde_mm_dp_ps(v61, v55, 0xEF);
  V v8 = v55;
  V v9 = SH(v55, 0x55);
  v5 = SH(v55, 0xAA);
#define SEL(m, a, b) simde_mm_castsi128_ps(REX_VSEL(simde_mm_castps_si128(m), simde_mm_castps_si128(a), simde_mm_castps_si128(b)))
  v7 = SEL(c.v2, v10, v8);
  v10 = SEL(c.v2, v4, v9);
  v8 = SEL(c.v2, v6, v5);
  v6 = SEL(c.v3, v7, v11);
  v9 = SEL(c.v3, v10, v13);
  v7 = SEL(c.v3, v8, v12);
  v13 = REX_VREFP(v54);
  v12 = v54;
  v10 = Vnmsub(v13, v12, c.v1);
  v13 = REX_VMADDFP(v10, v13, v13);
  const V v53 = v13;
  const V v52 = simde_mm_mul_ps(v6, v53);
  const V v51 = simde_mm_mul_ps(v7, v53);
  const V v50 = simde_mm_mul_ps(v9, v53);
  out[0] = simde_mm_and_ps(c.v0, v52);
  out[1] = simde_mm_and_ps(c.v0, v51);
  out[2] = simde_mm_and_ps(c.v0, v50);
  const V v45 = simde_mm_sub_ps(c.v63, v46);
  const V v44 = SH(v45, 0xFF);
  v13 = SH(v45, 0xAA);
  v12 = simde_mm_mul_ps(v6, v44);
  v11 = REX_VMADDFP(v7, v13, v12);
  v13 = SH(v45, 0x55);
  v13 = REX_VMADDFP(v9, v13, v11);
  v13 = simde_mm_mul_ps(v13, v53);
  out[3] = SEL(c.v0, c.v1, v13);
#undef SEL
#undef SH
}

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kInverseArray)) [[unlikely]] return false;
  const uint32_t n = REX_LOAD_D_U32(REX_LOAD_D_U32(ctx.r4.u32, 36), 8);
  if (n == 0) return true;
  const uint32_t out = REX_LOAD_D_U32(ctx.r3.u32, 8), in = REX_LOAD_D_U32(ctx.r4.u32, 48);
  const uint64_t bytes = uint64_t(n) * 64u;
  if (n > 0x100000u || ((out | in) & 0xFu) != 0 || !detail::Straight(out, uint32_t(bytes)) ||
      !detail::Straight(in, uint32_t(bytes)))
    [[unlikely]] return false;
  if (out != in && uint64_t(out) < uint64_t(in) + bytes && uint64_t(in) < uint64_t(out) + bytes) [[unlikely]]
    return false;
  s.Hand(kInverseArray, n);
  VI ones = simde_mm_set1_epi32(1);
  VI zeros = simde_mm_set1_epi32(0);
  __asm__ volatile("" : "+m"(ones));
  __asm__ volatile("" : "+m"(zeros));
  Consts c;
  c.v63 = simde_mm_castsi128_ps(zeros);
  c.v1 = rex::ppc::simde_mm_cvtepu32_ps_(ones);
  const V v62 = LoadV(base, 0x828B0000u + 14448u);
  c.v3 = simde_mm_castsi128_ps(simde_mm_shuffle_epi32(simde_mm_castps_si128(v62), 0xF7));
  c.v2 = simde_mm_castsi128_ps(simde_mm_shuffle_epi32(simde_mm_castps_si128(v62), 0x7F));
  c.v0 = simde_mm_castsi128_ps(simde_mm_shuffle_epi32(simde_mm_castps_si128(v62), 0x57));
  ctx.fpscr.enableFlushMode();
  constexpr uint32_t kMax = 128;
  if (n > kMax) {
    if (s.Open()) return true;
    __imp__sub_82456D90(ctx, base);
    return true;
  }
  alignas(16) V res[4 * kMax];
  simde__m128 bad = simde_mm_setzero_ps();
  uint32_t i = 0;
  for (; i + 2 <= n; i += 2) {
    const uint32_t a = in + 64u * i, b = a + 64u;
    const V a0 = LoadV(base, a), a2 = LoadV(base, a + 32), a1 = LoadV(base, a + 16), a3 = LoadV(base, a + 48);
    const V b0 = LoadV(base, b), b2 = LoadV(base, b + 32), b1 = LoadV(base, b + 16), b3 = LoadV(base, b + 48);
    Invert(c, a0, a2, a1, a3, &res[4 * i]);
    Invert(c, b0, b2, b1, b3, &res[4 * i + 4]);
  }
  if (i < n) {
    const uint32_t a = in + 64u * i;
    const V a0 = LoadV(base, a), a2 = LoadV(base, a + 32), a1 = LoadV(base, a + 16), a3 = LoadV(base, a + 48);
    Invert(c, a0, a2, a1, a3, &res[4 * i]);
  }
#if !defined(REX_SSASR_NAN_SIGN_FREE)
  for (uint32_t k = 0; k < 4 * n; ++k) bad = simde_mm_or_ps(bad, simde_mm_cmpunord_ps(res[k], res[k]));
  if (simde_mm_movemask_ps(bad) != 0) {
    if (s.Open()) return true;
    __imp__sub_82456D90(ctx, base);
    return true;
  }
#else
  (void)bad;
#endif
  if (!s.Note(out, uint32_t(bytes))) [[unlikely]] return true;
  for (uint32_t k = 0; k < 4 * n; ++k) StoreV(base, out + 16u * k, res[k]);
  ::banjo::hot::Card(base, out, uint32_t(bytes));
  return true;
}

}

}

#include "hot/ssasr_reverb.h"
#include "hot/ssasr_trail.h"
#if __has_include("hot/ssasr_natives_all.h")
#include "hot/ssasr_natives_all.h"
#endif

#include <type_traits>
#include "cpu/ssasr_memo_hook.h"

namespace banjo::hand {

namespace n_8246AC00 {
template <class C, class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if constexpr (!std::is_same_v<S, ::banjo::hot::Fast>) {
    return false;
  } else {
    ::ssasr::memo::Site* site = ::ssasr::memo::MaterialSiteOrNull();
    if (!site) [[likely]] return false;
    switch (::ssasr::memo::Front(site, ctx, base)) {
      case 0:
        return true;
      case 1: {
        ::ssasr::memo::Recording rs;
        C::sub_8246AC00(ctx, base, rs);
        ::ssasr::memo::Back(site, ctx);
        return true;
      }
      default:
        break;
    }
    return false;
  }
}
}

}
