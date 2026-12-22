#include "cpu/banjo_hot_common.h"
#ifndef REX_FMADDS
#include <rex/ppc/fma_single.h>
#define REX_FMADDS(a, b, c) rex::ppc::FmaddsSingle((a), (b), (c))
#endif
#include <rex/ppc/diet_ops.h>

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
  kP4Fill = 24,
  kP4ZeroBlocks = 25,
  kP4Copy1K = 26,
  kP4Deinterleave = 27,
  kP4Planes6 = 28,
  kP4Planes12 = 29,
  kP4ParticlesA = 30,
  kP4ParticlesB = 31,
  kP4MatUnaligned = 32,
  kP4VecEstimates = 33,
  kP4BitTables = 34,
  kP4VecAdd1K = 35,
  kP4Constraints = 36,
  kP4VecMadd1K = 37,
  kP4Constants = 38,
  kP4Transpose = 39,
  kP4Filter = 40,
  kP4TreeNext = 41,
  kP4MatConvert = 42,
  kP4Sampler = 43,
  kP4Memset = 44,
  kP4Project = 45,
  kP4FrustumBuild = 46,
  kP4WordCopy = 47,
  kP4Biquad = 48,
  kP4ZeroKBlocks = 49,
  kP4Ramp = 50,
  kP4Upmix = 51,
  kP4BlockCheck = 52,
  kP4Finite = 53,
  kP4Reverb = 54,
  kP4RampMix = 55,
  kP4XMemCpy = 56,
  kP4Pcm16 = 57,
  kP4Clear5K = 58,
  kP4VoicePos = 59,
  kP4PitchClamp = 60,
  kNatives = 61
};
extern uint8_t g_state[kNatives];
uint8_t Init(uint32_t which);
[[gnu::always_inline]] inline bool On(uint32_t which) {
  const uint8_t state = g_state[which];
  if (state == 2) [[likely]] return true;
  return state == 0 && Init(which) == 2;
}

}

namespace banjo::hand {

namespace pgr4 {

[[gnu::always_inline]] inline void PutW(uint8_t* base, uint32_t a, uint32_t v) {
  const uint32_t be = __builtin_bswap32(v);
  std::memcpy(::banjo::hot::Raw(base, a), &be, 4);
}
[[gnu::always_inline]] inline uint32_t GetW(uint8_t* base, uint32_t a) { return katamari::LoadW(::banjo::hot::Raw(base, a)); }
[[gnu::always_inline]] inline uint16_t GetH(uint8_t* base, uint32_t a) {
  uint16_t h;
  std::memcpy(&h, ::banjo::hot::Raw(base, a), 2);
  return __builtin_bswap16(h);
}
[[gnu::always_inline]] inline bool Overlap(uint32_t a, uint32_t n, uint32_t b, uint32_t m) {
  return uint32_t(b - a) < n || uint32_t(a - b) < m;
}

}

namespace n_828D8CA0 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4Fill)) [[unlikely]] return false;
  const uint32_t dst = ctx.r3.u32, n = ctx.r5.u32;
  if (n > (64u << 20)) [[unlikely]] return false;
  if (n && !detail::Straight(dst, n)) [[unlikely]] return false;
  const uint32_t align = (4u - (dst & 3u)) & 3u;
  const uint32_t head = n < align ? n : align;
  const uint32_t rest = n - head;
  const uint8_t b = ctx.r4.u8;
  s.Hand(kP4Fill, n);
  if (n) {
    if (!s.Note(dst, n)) [[unlikely]] return true;
    std::memset(::banjo::hot::Raw(base, dst), b, n);
    ::banjo::hot::Card(base, dst, n);
  }
  const uint64_t lo16 = uint64_t(b) * 0x0101u;
  ctx.r4.u64 = (ctx.r4.u64 & 0xFFFFFFFF00000000ull) | (lo16 << 16) | lo16;
  ctx.r5.u64 = ctx.r5.u64 - head;
  ctx.r6.u64 = ctx.r3.u64 + head + uint64_t(rest >> 4) * 16u + uint64_t((rest >> 2) & 3u) * 4u;
  return true;
}

}

namespace n_8280F230 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4ZeroBlocks)) [[unlikely]] return false;
  const uint32_t obj = ctx.r3.u32, sp = ctx.r1.u32;
  if (!detail::Straight(obj, 52) || !detail::Straight(sp - 16u, 8)) [[unlikely]] return false;
  const uint32_t buf = pgr4::GetW(base, obj + 48);
  if (buf == 0) {
    s.Hand(kP4ZeroBlocks, 0);
    if (!s.Note(obj + 13, 1)) [[unlikely]] return true;
    *::banjo::hot::Raw(base, obj + 13) = 0;
    ::banjo::hot::Card(base, obj + 13, 1);
    return true;
  }
  const uint32_t count = pgr4::GetW(base, obj + 24);
  if (count > 4096u) [[unlikely]] return false;
  const uint32_t z0 = buf & ~127u, zlen = count * 1024u;
  if (count) {
    if (!detail::Straight(z0, zlen)) [[unlikely]] return false;
    if (pgr4::Overlap(z0, zlen, obj + 48, 4) || pgr4::Overlap(z0, zlen, obj + 24, 4) ||
        pgr4::Overlap(z0, zlen, sp - 16u, 8)) [[unlikely]]
      return false;
  }
  s.Hand(kP4ZeroBlocks, zlen);
  if (!s.Note(sp - 12u, 4)) [[unlikely]] return true;
  pgr4::PutW(base, sp - 12u, count);
  if (count) {
    if (!s.Note(sp - 16u, 4)) [[unlikely]] return true;
    pgr4::PutW(base, sp - 16u, buf + (count - 1u) * 1024u);
    if (!s.Note(z0, zlen)) [[unlikely]] return true;
    std::memset(::banjo::hot::Raw(base, z0), 0, zlen);
    ::banjo::hot::Card(base, z0, zlen);
  }
  if (!s.Note(obj + 13, 1)) [[unlikely]] return true;
  *::banjo::hot::Raw(base, obj + 13) = 0;
  ::banjo::hot::Card(base, obj + 13, 1);
  ctx.r9.s64 = 0;
  ctx.r10.u64 = count;
  return true;
}

}

namespace n_827FF840 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4Copy1K)) [[unlikely]] return false;
  const uint32_t dst = ctx.r3.u32, src = ctx.r4.u32;
  if (((dst | src) & 15u) != 0) [[unlikely]] return false;
  const uint32_t w0 = dst & ~31u, wlen = dst + 1024u - w0;
  if (!detail::Straight(w0, wlen) || !detail::Straight(src, 1024)) [[unlikely]] return false;
  if (pgr4::Overlap(w0, wlen, src, 1024)) [[unlikely]] return false;
  s.Hand(kP4Copy1K, 1024);
  if (!s.Note(w0, wlen)) [[unlikely]] return true;
  const uint8_t* const p = ::banjo::hot::Raw(base, src);
  if (w0 != dst) std::memset(::banjo::hot::Raw(base, w0), 0, dst - w0);
  std::memcpy(::banjo::hot::Raw(base, dst), p, 1024);
  ::banjo::hot::Card(base, w0, wlen);
  ctx.r3.s64 = ctx.r3.s64 + 1024;
  ctx.r4.s64 = ctx.r4.s64 + 1024;
  ctx.r6.s64 = 176;
  ctx.r7.s64 = 192;
  ctx.r8.s64 = 208;
  ctx.r9.s64 = 224;
  using katamari::LoadV;
  using katamari::PutV;
  const uint8_t* const q = p + 768;
  PutV(ctx.v0, LoadV(q));
  PutV(ctx.v13, LoadV(q + 16));
  PutV(ctx.v12, LoadV(q + 32));
  PutV(ctx.v11, LoadV(q + 48));
  PutV(ctx.v10, LoadV(q + 64));
  PutV(ctx.v9, LoadV(q + 80));
  PutV(ctx.v8, LoadV(q + 96));
  PutV(ctx.v7, LoadV(q + 112));
  PutV(ctx.v6, LoadV(q + 128));
  PutV(ctx.v5, LoadV(q + 144));
  PutV(ctx.v4, LoadV(q + 160));
  PutV(ctx.v3, LoadV(q + 176));
  PutV(ctx.v2, LoadV(q + 192));
  PutV(ctx.v1, LoadV(q + 208));
  return true;
}

}

namespace n_82929768 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4Deinterleave)) [[unlikely]] return false;
  const uint32_t obj = ctx.r3.u32, sp = ctx.r1.u32;
  if (!detail::Straight(obj, 44) || !detail::Straight(sp - 16u, 8)) [[unlikely]] return false;
  if (pgr4::Overlap(obj, 44, sp - 16u, 8)) [[unlikely]] return false;
  const uint32_t w0 = pgr4::GetW(base, obj), w4 = pgr4::GetW(base, obj + 4), w8 = pgr4::GetW(base, obj + 8);
  const uint8_t b13 = *::banjo::hot::Raw(base, obj + 13);
  const uint32_t w20 = pgr4::GetW(base, obj + 20), w24 = pgr4::GetW(base, obj + 24), w28 = pgr4::GetW(base, obj + 28);
  if (b13 == 0) [[unlikely]] return false;
  const uint64_t avail = uint64_t(w4) - uint64_t(w8), room = uint64_t(w24) - uint64_t(w28);
  const uint64_t cnt = int32_t(uint32_t(avail)) < int32_t(uint32_t(room)) ? avail : room;
  const int32_t n = int32_t(uint32_t(cnt));
  if (n < 1 || n > (1 << 20)) [[unlikely]] return false;
  const uint32_t in0 = (uint32_t(int64_t(int32_t(uint32_t(b13))) * int64_t(int32_t(w8))) << 2) + w0;
  const uint32_t out0 = (w28 << 2) + w20;
  const uint32_t in_len = uint32_t(n) * 16u, out_len = 3072u + uint32_t(n) * 4u;
  if (!detail::Straight(in0, in_len) || !detail::Straight(out0, out_len)) [[unlikely]] return false;
  if (pgr4::Overlap(out0, out_len, in0, in_len) || pgr4::Overlap(out0, out_len, obj, 44) ||
      pgr4::Overlap(out0, out_len, sp - 16u, 8) || pgr4::Overlap(in0, in_len, sp - 16u, 8)) [[unlikely]]
    return false;
  s.Hand(kP4Deinterleave, uint32_t(n));
  auto f32 = [&](uint32_t a) {
    const uint32_t w = pgr4::GetW(base, a);
    float f;
    std::memcpy(&f, &w, 4);
    return f;
  };
  auto put = [&](uint32_t a, double v) {
    const float f = float(v);
    uint32_t w;
    std::memcpy(&w, &f, 4);
    pgr4::PutW(base, a, w);
  };
  ctx.fpscr.disableFlushMode();
  double f0 = double(f32(obj + 36));
  const int64_t frames = int64_t(int32_t(uint32_t(room)));
  double f13 = double(f32(obj + 40));
  f13 = REX_FSUBS(f13, f0);
  if (!s.Note(sp - 16u, 8)) [[unlikely]] return true;
  pgr4::PutW(base, sp - 16u, uint32_t(uint64_t(frames) >> 32));
  pgr4::PutW(base, sp - 12u, uint32_t(uint64_t(frames)));
  double f12 = double(frames);
  f12 = double(float(f12));
  f13 = REX_FDIVS(f13, f12);
  for (uint32_t k = 0; k < 4; ++k)
    if (!s.Note(out0 + 1024u * k, uint32_t(n) * 4u)) [[unlikely]] return true;
  uint32_t ip = in0, op = out0;
  for (int32_t i = 0; i < n; ++i) {
    double v = REX_FMULS(double(f32(ip + 12)), f0);
    put(op + 3072, v);
    v = REX_FMULS(double(f32(ip + 8)), f0);
    put(op + 2048, v);
    v = REX_FMULS(double(f32(ip + 4)), f0);
    put(op + 1024, v);
    v = REX_FMULS(double(f32(ip)), f0);
    put(op, v);
    ip += 16;
    op += 4;
    f0 = REX_FADDS(f13, f0);
  }
  ::banjo::hot::Card(base, out0, out_len);
  const uint32_t used = rex::ppc::divwu(ip - w0, uint32_t(b13) << 2);
  const uint32_t new8 = used < w4 ? used : w4;
  const uint32_t filled = (op - w20) >> 2;
  const uint32_t new28 = filled < w24 ? filled : w24;
  if (!s.Note(obj + 8, 4)) [[unlikely]] return true;
  pgr4::PutW(base, obj + 8, new8);
  if (!s.Note(obj + 36, 4)) [[unlikely]] return true;
  put(obj + 36, f0);
  if (!s.Note(obj + 28, 4)) [[unlikely]] return true;
  pgr4::PutW(base, obj + 28, new28);
  ::banjo::hot::Card(base, obj + 8, 32);
  return true;
}

}

namespace pgr4 {

[[gnu::always_inline]] inline simde__m128 LoadPs(uint8_t* base, uint32_t a) {
  return simde_mm_castsi128_ps(katamari::LoadV(::banjo::hot::Raw(base, a & ~15u)));
}
[[gnu::always_inline]] inline void PutPs(PPCVRegister& r, simde__m128 v) { simde_mm_store_ps(r.f32, v); }
[[gnu::always_inline]] inline uint64_t NotAllTrue(simde__m128 v) {
  PPCCRRegister cr6{};
  cr6.setFromMask(v, 0xF);
  const uint64_t r11 = ~((uint64_t(cr6.lt) << 7) | (uint64_t(cr6.gt) << 6) | (uint64_t(cr6.eq) << 5) |
                         (uint64_t(cr6.so) << 4));
  return (uint32_t(r11) >> 7) & 0x1u;
}

}

namespace n_822C2278 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4Planes6)) [[unlikely]] return false;
  const uint32_t sp = ctx.r1.u32;
  if (!detail::Straight(sp - 16u, 4) || pgr4::Overlap(sp - 16u, 4, 0x82A80F80u, 0xC0u)) [[unlikely]] return false;
  s.Hand(kP4Planes6, 0);
  using pgr4::LoadPs;
  constexpr uint32_t t1 = 0x82A80FE0u, t2 = 0x82A80F80u;
  const simde__m128 a1 = simde_mm_load_ps(ctx.v1.f32), a2 = simde_mm_load_ps(ctx.v2.f32);
  const simde__m128 l48 = LoadPs(base, t1 + 48), l0 = LoadPs(base, t1);
  ctx.fpscr.enableFlushMode();
  const simde__m128 v10 = simde_mm_dp_ps(l48, a1, 0xFF);
  simde__m128 v7 = simde_mm_dp_ps(l0, a1, 0xFF);
  if (!s.Note(sp - 16u, 4)) [[unlikely]] return true;
  pgr4::PutW(base, sp - 16u, 0);
  simde__m128 v9 = simde_mm_dp_ps(LoadPs(base, t1 + 32), a1, 0xFF);
  const simde__m128 v8 = simde_mm_dp_ps(LoadPs(base, t1 + 16), a1, 0xFF);
  const simde__m128 v6 = simde_mm_dp_ps(LoadPs(base, t2 + 48), a2, 0xEF);
  simde__m128 v3 = simde_mm_dp_ps(LoadPs(base, t2), a2, 0xEF);
  simde__m128 v5 = simde_mm_dp_ps(LoadPs(base, t2 + 32), a2, 0xEF);
  v9 = simde_mm_blend_ps(v9, simde_mm_permute_ps(v10, 57), 4);
  const simde__m128 v4 = simde_mm_dp_ps(LoadPs(base, t2 + 16), a2, 0xEF);
  v7 = simde_mm_blend_ps(v7, simde_mm_permute_ps(v8, 57), 4);
  const simde__m128 v31 = simde_mm_dp_ps(LoadPs(base, t1 + 80), a1, 0xFF);
  v7 = simde_mm_blend_ps(v7, simde_mm_permute_ps(v9, 78), 3);
  simde__m128 v13 = simde_mm_dp_ps(LoadPs(base, t1 + 64), a1, 0xFF);
  v5 = simde_mm_blend_ps(v5, simde_mm_permute_ps(v6, 57), 4);
  const simde__m128 v12 = simde_mm_dp_ps(LoadPs(base, t2 + 80), a2, 0xEF);
  v3 = simde_mm_blend_ps(v3, simde_mm_permute_ps(v4, 57), 4);
  simde__m128 v0 = simde_mm_dp_ps(LoadPs(base, t2 + 64), a2, 0xEF);
  v3 = simde_mm_blend_ps(v3, simde_mm_permute_ps(v5, 78), 3);
  v13 = simde_mm_blend_ps(v13, simde_mm_permute_ps(v31, 57), 4);
  v0 = simde_mm_blend_ps(v0, simde_mm_permute_ps(v12, 57), 4);
  v0 = simde_mm_cmpgt_ps(v0, v13);
  v13 = simde_mm_cmpgt_ps(v3, v7);
  v0 = simde_mm_castsi128_ps(simde_mm_or_si128(simde_mm_castps_si128(v13), simde_mm_castps_si128(v0)));
  const simde__m128 v11 = simde_mm_castsi128_ps(simde_mm_set1_epi32(0));
  v0 = simde_mm_cmpeq_ps(v0, v11);
  ctx.r3.u64 = pgr4::NotAllTrue(v0);
  ctx.r9.s64 = 64;
  ctx.r10.s64 = int64_t(-2102919168) + 3968;
  using pgr4::PutPs;
  PutPs(ctx.v0, v0);
  PutPs(ctx.v3, v3);
  PutPs(ctx.v4, v4);
  PutPs(ctx.v5, v5);
  PutPs(ctx.v6, v6);
  PutPs(ctx.v7, v7);
  PutPs(ctx.v8, v8);
  PutPs(ctx.v9, v9);
  PutPs(ctx.v10, v10);
  PutPs(ctx.v11, v11);
  PutPs(ctx.v12, v12);
  PutPs(ctx.v13, v13);
  return true;
}

}

namespace n_822C2198 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4Planes12)) [[unlikely]] return false;
  const uint32_t o = ctx.r3.u32, sp = ctx.r1.u32;
  const uint32_t lo = (o + 80u) & ~15u, hi = ((o + 256u) & ~15u) + 16u;
  if (!detail::Straight(lo, hi - lo) || !detail::Straight(sp - 16u, 4)) [[unlikely]] return false;
  s.Hand(kP4Planes12, 0);
  using pgr4::LoadPs;
  const simde__m128 a1 = simde_mm_load_ps(ctx.v1.f32), a2 = simde_mm_load_ps(ctx.v2.f32);
  simde__m128 v0 = LoadPs(base, o + 128), v13 = LoadPs(base, o + 112), v12 = LoadPs(base, o + 96);
  simde__m128 v11 = LoadPs(base, o + 80), v10 = LoadPs(base, o + 224), v9 = LoadPs(base, o + 208);
  simde__m128 v8 = LoadPs(base, o + 192), v7 = LoadPs(base, o + 176);
  ctx.fpscr.enableFlushMode();
  v0 = simde_mm_dp_ps(v0, a1, 0xFF);
  simde__m128 v6 = LoadPs(base, o + 160);
  v7 = simde_mm_dp_ps(v7, a2, 0xEF);
  simde__m128 v4 = LoadPs(base, o + 144);
  v13 = simde_mm_dp_ps(v13, a1, 0xFF);
  v11 = simde_mm_dp_ps(v11, a1, 0xFF);
  simde__m128 v3 = LoadPs(base, o + 256);
  v10 = simde_mm_dp_ps(v10, a2, 0xEF);
  v9 = simde_mm_dp_ps(v9, a2, 0xEF);
  v8 = simde_mm_dp_ps(v8, a2, 0xEF);
  v12 = simde_mm_dp_ps(v12, a1, 0xFF);
  v6 = simde_mm_dp_ps(v6, a1, 0xFF);
  v4 = simde_mm_dp_ps(v4, a1, 0xFF);
  const simde__m128 v1 = LoadPs(base, o + 240);
  v3 = simde_mm_dp_ps(v3, a2, 0xEF);
  if (!s.Note(sp - 16u, 4)) [[unlikely]] return true;
  pgr4::PutW(base, sp - 16u, 0);
  simde__m128 v2 = simde_mm_dp_ps(v1, a2, 0xEF);
  v13 = simde_mm_blend_ps(v13, simde_mm_permute_ps(v0, 57), 4);
  v9 = simde_mm_blend_ps(v9, simde_mm_permute_ps(v10, 57), 4);
  v7 = simde_mm_blend_ps(v7, simde_mm_permute_ps(v8, 57), 4);
  v11 = simde_mm_blend_ps(v11, simde_mm_permute_ps(v12, 57), 4);
  v4 = simde_mm_blend_ps(v4, simde_mm_permute_ps(v6, 57), 4);
  v7 = simde_mm_blend_ps(v7, simde_mm_permute_ps(v9, 78), 3);
  v11 = simde_mm_blend_ps(v11, simde_mm_permute_ps(v13, 78), 3);
  v2 = simde_mm_blend_ps(v2, simde_mm_permute_ps(v3, 57), 4);
  v13 = simde_mm_cmpgt_ps(v7, v11);
  v0 = simde_mm_cmpgt_ps(v2, v4);
  v0 = simde_mm_castsi128_ps(simde_mm_or_si128(simde_mm_castps_si128(v13), simde_mm_castps_si128(v0)));
  const simde__m128 v5 = simde_mm_castsi128_ps(simde_mm_set1_epi32(0));
  v0 = simde_mm_cmpeq_ps(v0, v5);
  ctx.r3.u64 = pgr4::NotAllTrue(v0);
  ctx.r4.s64 = 176;
  ctx.r5.s64 = 192;
  ctx.r6.s64 = 208;
  ctx.r7.s64 = 224;
  ctx.r8.s64 = 240;
  ctx.r9.s64 = 256;
  using pgr4::PutPs;
  PutPs(ctx.v0, v0);
  PutPs(ctx.v1, v1);
  PutPs(ctx.v2, v2);
  PutPs(ctx.v3, v3);
  PutPs(ctx.v4, v4);
  PutPs(ctx.v5, v5);
  PutPs(ctx.v6, v6);
  PutPs(ctx.v7, v7);
  PutPs(ctx.v8, v8);
  PutPs(ctx.v9, v9);
  PutPs(ctx.v10, v10);
  PutPs(ctx.v11, v11);
  PutPs(ctx.v12, v12);
  PutPs(ctx.v13, v13);
  return true;
}

}

namespace pgr4 {

#define PGR4_LVLX_SPLAT(t)                                                                                          \
  simde_mm_castsi128_ps(simde_mm_shuffle_epi32(                                                                     \
      REX_SHUFFLE_TABLE(simde_mm_load_si128((simde__m128i*)REX_RAW_ADDR((t) & ~0xFu)),                             \
                        &::rex::ppc::VectorMaskL[((t) & 0xFu) * 16]),                                               \
      0xFF))
#define PGR4_LVLX(t)                                                                                                \
  REX_SHUFFLE_TABLE(simde_mm_load_si128((simde__m128i*)REX_RAW_ADDR((t) & ~0xFu)),                                 \
                    &::rex::ppc::VectorMaskL[((t) & 0xFu) * 16])
[[gnu::always_inline]] inline void StorePs(uint8_t* base, uint32_t a, simde__m128 v) {
  katamari::StoreV(::banjo::hot::Raw(base, a & ~15u), simde_mm_castps_si128(v));
}
[[gnu::always_inline]] inline simde__m128 SignMask() { return simde_mm_castsi128_ps(simde_mm_set1_epi32(int(0x80000000u))); }
[[gnu::always_inline]] inline simde__m128 Zero() { return simde_mm_castsi128_ps(simde_mm_set1_epi32(0)); }

}

namespace n_82855030 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4ParticlesA)) [[unlikely]] return false;
  const uint32_t o = ctx.r3.u32;
  if (!detail::Straight(o + 8u, 4) || !detail::Straight(o + 16u, 4) || !detail::Straight((o + 192u) & ~15u, 48))
    [[unlikely]]
    return false;
  const uint32_t n = pgr4::GetW(base, o + 16);
  const uint32_t recs = pgr4::GetW(base, o + 8);
  if (n > 65536u) [[unlikely]] return false;
  if (n) {
    const uint32_t lo = recs & ~15u, len = 112u * (n - 1u) + 112u + 16u;
    if (!detail::Straight(lo, len) || pgr4::Overlap(lo, len, o + 8u, 4)) [[unlikely]] return false;
  }
  s.Hand(kP4ParticlesA, n);
  using pgr4::LoadPs;
  const simde__m128 v12 = pgr4::Zero();
  const simde__m128 neg = simde_mm_xor_ps(LoadPs(base, o + 208), pgr4::SignMask());
  const simde__m128 v9 = LoadPs(base, o + 224), v8 = LoadPs(base, o + 192);
  const simde__m128 v7 = simde_mm_blend_ps(v12, simde_mm_permute_ps(neg, 228), 4);
  using pgr4::PutPs;
  if (n == 0) {
    ctx.r8.s64 = 192;
    ctx.r9.s64 = 224;
    PutPs(ctx.v7, v7);
    PutPs(ctx.v8, v8);
    PutPs(ctx.v9, v9);
    PutPs(ctx.v11, v7);
    PutPs(ctx.v12, v12);
    PutPs(ctx.v13, v12);
    return true;
  }
  simde__m128 v10{}, v11{}, v13{};
  ctx.fpscr.enableFlushMode();
  uint32_t rec = recs;
  for (uint32_t i = 0; i < n; ++i, rec += 112u) {
    v11 = simde_mm_sub_ps(v9, LoadPs(base, rec + 48));
    simde__m128 v0 = LoadPs(base, rec + 32);
    const uint32_t t = rec + 96u;
    v13 = PGR4_LVLX_SPLAT(t);
    v10 = simde_mm_cmpgt_ps(v13, v12);
    v11 = simde_mm_mul_ps(v11, v8);
    v10 = simde_mm_castsi128_ps(simde_mm_or_si128(
        simde_mm_andnot_si128(simde_mm_castps_si128(v10), simde_mm_castps_si128(v12)),
        simde_mm_and_si128(simde_mm_castps_si128(v10), simde_mm_castps_si128(v7))));
    v11 = simde_mm_dp_ps(v11, v0, 0xEF);
    v0 = simde_mm_mul_ps(v0, v11);
    v0 = simde_mm_mul_ps(v0, v13);
    v0 = simde_mm_add_ps(v10, v0);
    const uint32_t ea = (rec + 80u) & ~15u;
    if (!s.Note(ea, 16)) [[unlikely]] return true;
    pgr4::StorePs(base, ea, v0);
    ::banjo::hot::Card(base, ea, 16);
  }
  ctx.r5.s64 = 48;
  ctx.r6.s64 = 32;
  ctx.r7.s64 = 96;
  ctx.r8.s64 = 80;
  ctx.r9.s64 = int64_t(112) * int64_t(n);
  PutPs(ctx.v7, v7);
  PutPs(ctx.v8, v8);
  PutPs(ctx.v9, v9);
  PutPs(ctx.v10, v10);
  PutPs(ctx.v11, v11);
  PutPs(ctx.v12, v12);
  PutPs(ctx.v13, v13);
  return true;
}

}

namespace n_828550E8 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4ParticlesB)) [[unlikely]] return false;
  const uint32_t o = ctx.r3.u32, sp = ctx.r1.u32;
  const uint32_t w = sp - 16u;
  if (!detail::Straight(o + 8u, 12) || !detail::Straight(w & ~15u, 16)) [[unlikely]] return false;
  if (pgr4::Overlap(w & ~15u, 16, 0x82C97E60u, 16u)) [[unlikely]] return false;
  const uint32_t n = pgr4::GetW(base, o + 16);
  const uint32_t recs = pgr4::GetW(base, o + 8);
  if (n > 65536u) [[unlikely]] return false;
  if (n) {
    const uint32_t lo = recs & ~15u, len = 112u * n + 16u;
    if (!detail::Straight(lo, len) || pgr4::Overlap(lo, len, o + 8u, 4) || pgr4::Overlap(lo, len, w & ~15u, 16))
      [[unlikely]]
      return false;
  }
  s.Hand(kP4ParticlesB, n);
  auto stfs = [&](double v) {
    const float f = float(v);
    uint32_t bits;
    std::memcpy(&bits, &f, 4);
    pgr4::PutW(base, w, bits);
  };
  if (!s.Note(w, 4)) [[unlikely]] return true;
  const uint32_t a = 0x82C97E48u;
  ctx.fpscr.disableFlushMode();
  PPCRegister temp{};
  temp.u32 = REX_RO_U32(0x82258A24, 0x3F800000);
  double f0 = double(temp.f32);
  double f13 = double(REX_LOAD_D_F32(a, 32));
  f13 = REX_FADDS(f13, f0);
  stfs(f13);
  const simde__m128 v11 = PGR4_LVLX_SPLAT(w);
  const double f1 = ctx.f1.f64;
  f13 = REX_FMULS_L(f1, f1);
  f0 = REX_FDIVS_L(f0, f1);
  const simde__m128i raw_v0 = PGR4_LVLX(a + 32u);
  const simde__m128 v10 = simde_mm_castsi128_ps(simde_mm_shuffle_epi32(raw_v0, 0xFF));
  stfs(f13);
  const simde__m128i raw_v13 = PGR4_LVLX(w);
  const simde__m128 v9 = simde_mm_castsi128_ps(simde_mm_shuffle_epi32(raw_v13, 0xFF));
  stfs(f0);
  const simde__m128i raw_v12 = PGR4_LVLX(w);
  const simde__m128 v8 = simde_mm_castsi128_ps(simde_mm_shuffle_epi32(raw_v12, 0xFF));
  ctx.f13.f64 = f13;
  ctx.r6.s64 = ctx.r1.s64 + -16;
  ctx.r7.s64 = ctx.r1.s64 + -16;
  using pgr4::PutPs;
  using katamari::PutV;
  if (n == 0) {
    ctx.r8.s64 = ctx.r1.s64 + -16;
    ctx.r9.s64 = 32;
    PutV(ctx.v0, raw_v0);
    PutPs(ctx.v8, v8);
    PutPs(ctx.v9, v9);
    PutPs(ctx.v10, v10);
    PutPs(ctx.v11, v11);
    PutV(ctx.v12, raw_v12);
    PutV(ctx.v13, raw_v13);
    return true;
  }
  const simde__m128 v7 = pgr4::SignMask();
  simde__m128 v0{}, v12{}, v13{};
  uint64_t r8 = 0;
  for (uint32_t i = 0; i < n; ++i) {
    const uint64_t r11 = uint64_t(pgr4::GetW(base, o + 8)) + uint64_t(112) * i;
    r8 = r11 + 16;
    const uint32_t e = uint32_t(r11);
    const simde__m128i raw = simde_mm_loadu_si128((const simde__m128i*)::banjo::hot::Raw(base, e & ~15u));
    v0 = simde_mm_castsi128_ps(katamari::Reverse16(raw));
    v13 = pgr4::LoadPs(base, e + 80u);
    v12 = pgr4::LoadPs(base, uint32_t(r8));
    ctx.fpscr.enableFlushMode();
    v12 = simde_mm_mul_ps(v12, v10);
    if (!s.Note(uint32_t(r8) & ~15u, 16)) [[unlikely]] return true;
    simde_mm_storeu_si128((simde__m128i*)::banjo::hot::Raw(base, uint32_t(r8) & ~15u), raw);
    ::banjo::hot::Card(base, uint32_t(r8) & ~15u, 16);
    v12 = REX_VNMSUBFP(v0, v11, v12);
    v12 = simde_mm_castsi128_ps(simde_mm_xor_si128(simde_mm_castps_si128(v12), simde_mm_castps_si128(v7)));
    v13 = REX_VMADDFP(v13, v9, v12);
    v0 = simde_mm_sub_ps(v13, v0);
    if (!s.Note(e & ~15u, 16)) [[unlikely]] return true;
    pgr4::StorePs(base, e, v13);
    ::banjo::hot::Card(base, e & ~15u, 16);
    v0 = simde_mm_mul_ps(v0, v8);
    if (!s.Note((e + 48u) & ~15u, 16)) [[unlikely]] return true;
    pgr4::StorePs(base, e + 48u, v0);
    ::banjo::hot::Card(base, (e + 48u) & ~15u, 16);
  }
  ctx.r6.s64 = 80;
  ctx.r7.s64 = 48;
  ctx.r8.u64 = r8;
  ctx.r9.s64 = int64_t(112) * int64_t(n);
  PutPs(ctx.v0, v0);
  PutPs(ctx.v7, v7);
  PutPs(ctx.v8, v8);
  PutPs(ctx.v9, v9);
  PutPs(ctx.v10, v10);
  PutPs(ctx.v11, v11);
  PutPs(ctx.v12, v12);
  PutPs(ctx.v13, v13);
  return true;
}

}

namespace n_826E1EB8 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4MatUnaligned)) [[unlikely]] return false;
  const uint32_t d = ctx.r3.u32, a = ctx.r4.u32, b = ctx.r5.u32;
  if (!detail::Straight(a & ~15u, ((a + 63u) & ~15u) + 16u - (a & ~15u)) ||
      !detail::Straight(b & ~15u, ((b + 63u) & ~15u) + 16u - (b & ~15u)) ||
      !detail::Straight(d & ~3u, ((d + 60u) & ~3u) + 4u - (d & ~3u))) [[unlikely]]
    return false;
  s.Hand(kP4MatUnaligned, 64);
  using vi = simde__m128i;
  auto L = [&](uint32_t x) { return REX_BSWAP128(simde_mm_load_si128((const vi*)REX_RAW_ADDR(x & ~0xFu))); };
  auto P = [](vi x, vi y, vi c) { return rex::ppc::simde_mm_perm_epi8_(x, y, c); };
  using katamari::Dp;
  vi v6 = L(b);
  vi v0 = simde_mm_load_si128((const vi*)&::rex::ppc::VectorShiftTableL[(b & 0xFu) * 16]);
  vi v7 = simde_mm_load_si128((const vi*)&::rex::ppc::VectorShiftTableL[(a & 0xFu) * 16]);
  vi v2 = L(a);
  vi v13 = L(b + 16u);
  vi v12 = L(b + 32u);
  v6 = P(v6, v13, v0);
  vi v11 = L(b + 48u);
  vi v5 = P(v13, v12, v0);
  vi v3 = L(b + 63u);
  vi v4 = P(v12, v11, v0);
  v3 = P(v11, v3, v0);
  vi v10 = L(a + 16u);
  vi v9 = L(a + 32u);
  v0 = P(v2, v10, v7);
  vi v8 = L(a + 48u);
  v13 = P(v10, v9, v7);
  vi v1 = L(a + 63u);
  v12 = P(v9, v8, v7);
  v11 = P(v8, v1, v7);
  v9 = simde_mm_unpackhi_epi32(v4, v6);
  v8 = simde_mm_unpackhi_epi32(v3, v5);
  v7 = simde_mm_unpacklo_epi32(v4, v6);
  v6 = simde_mm_unpacklo_epi32(v3, v5);
  v10 = simde_mm_unpackhi_epi32(v8, v9);
  v9 = simde_mm_unpacklo_epi32(v8, v9);
  v8 = simde_mm_unpackhi_epi32(v6, v7);
  v7 = simde_mm_unpacklo_epi32(v6, v7);
  ctx.fpscr.enableFlushMode();
  v6 = Dp(v0, v10);
  v3 = Dp(v0, v9);
  const vi v31 = Dp(v0, v8);
  v0 = Dp(v0, v7);
  v5 = Dp(v13, v10);
  v2 = Dp(v13, v9);
  const vi v30 = Dp(v13, v7);
  v13 = Dp(v13, v8);
  v4 = Dp(v12, v10);
  v1 = Dp(v12, v9);
  const vi v29 = Dp(v12, v7);
  v10 = Dp(v11, v10);
  v9 = Dp(v11, v9);
  v12 = Dp(v12, v8);
  v7 = Dp(v11, v7);
  v11 = Dp(v11, v8);
  v8 = simde_mm_unpackhi_epi32(v31, v6);
  v0 = simde_mm_unpackhi_epi32(v0, v3);
  v6 = simde_mm_unpackhi_epi32(v30, v2);
  v5 = simde_mm_unpackhi_epi32(v13, v5);
  v13 = simde_mm_unpackhi_epi32(v0, v8);
  v0 = simde_mm_load_si128((const vi*)&::rex::ppc::VectorShiftTableR[(d & 0xFu) * 16]);
  v3 = simde_mm_unpackhi_epi32(v29, v1);
  v13 = REX_VPERM1(v13, v0);
  v4 = simde_mm_unpackhi_epi32(v12, v4);
  v9 = simde_mm_unpackhi_epi32(v7, v9);
  v10 = simde_mm_unpackhi_epi32(v11, v10);
  v12 = simde_mm_unpackhi_epi32(v6, v5);
  v11 = simde_mm_unpackhi_epi32(v3, v4);
  v10 = simde_mm_unpackhi_epi32(v9, v10);
  v12 = REX_VPERM1(v12, v0);
  v11 = REX_VPERM1(v11, v0);
  v0 = REX_VPERM1(v10, v0);
  PPCVRegister q13, q12, q11, q0;
  katamari::PutV(q13, v13);
  katamari::PutV(q12, v12);
  katamari::PutV(q11, v11);
  katamari::PutV(q0, v0);
  const PPCVRegister* const src[4] = {&q13, &q12, &q11, &q0};
  for (uint32_t k = 0; k < 16; ++k) {
    const uint32_t ea = (d + 4u * k) & ~0x3u;
    if (!s.Note(ea, 4)) [[unlikely]] return true;
    pgr4::PutW(base, ea, REX_LANE_U32(*src[k >> 2], 3 - ((ea & 0xF) >> 2)));
    ::banjo::hot::Card(base, ea, 4);
  }
  ctx.r4.s64 = ctx.r3.s64 + 32;
  ctx.r5.s64 = ctx.r3.s64 + 28;
  ctx.r6.s64 = ctx.r3.s64 + 24;
  ctx.r7.s64 = ctx.r3.s64 + 20;
  ctx.r8.s64 = ctx.r3.s64 + 16;
  ctx.r9.s64 = ctx.r3.s64 + 12;
  ctx.r10.s64 = ctx.r3.s64 + 8;
  using katamari::PutV;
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

namespace pgr4 {
[[gnu::always_inline]] inline simde__m128 F(simde__m128i v) { return simde_mm_castsi128_ps(v); }
[[gnu::always_inline]] inline simde__m128i I(simde__m128 v) { return simde_mm_castps_si128(v); }
[[gnu::always_inline]] inline simde__m128 Sel(simde__m128 a, simde__m128 b, simde__m128 m) {
  return F(simde_mm_or_si128(simde_mm_andnot_si128(I(m), I(a)), simde_mm_and_si128(I(m), I(b))));
}
#define PGR4_LVX(t) REX_BSWAP128(simde_mm_load_si128((const simde__m128i*)REX_RAW_ADDR((t) & ~0xFu)))
#define PGR4_STVX(t, v)                                                                                             \
  do {                                                                                                              \
    const uint32_t pgr4_ea_ = (t) & ~0xFu;                                                                          \
    if (!s.Note(pgr4_ea_, 16)) [[unlikely]] return true;                                                           \
    ::banjo::hot::Card(base, pgr4_ea_, 16);                                                                         \
    simde_mm_store_si128((simde__m128i*)REX_RAW_ADDR(pgr4_ea_), REX_BSWAP128(v));                                  \
  } while (0)
}

namespace n_828551B8 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4VecEstimates)) [[unlikely]] return false;
  if (ctx.r4.u32 == 0) return true;
  s.Hand(kP4VecEstimates, ctx.r4.u32);
  using pgr4::F;
  using pgr4::I;
  using pgr4::Sel;
  const uint32_t o = ctx.r3.u32;
  uint64_t passes = ctx.r4.u64;
  const uint32_t lim_hi = uint32_t(int32_t(-2111504384 - 3232)), lim_lo = uint32_t(int32_t(-2111504384 - 3248));
  PPCRegister r6 = ctx.r6, r7 = ctx.r7, r8 = ctx.r8, r9 = ctx.r9;
  simde__m128i v0 = simde_mm_load_si128((const simde__m128i*)ctx.v0.u8);
  simde__m128i v1 = simde_mm_load_si128((const simde__m128i*)ctx.v1.u8);
  simde__m128i v2 = simde_mm_load_si128((const simde__m128i*)ctx.v2.u8);
  simde__m128i v3 = simde_mm_load_si128((const simde__m128i*)ctx.v3.u8);
  simde__m128i v4 = simde_mm_load_si128((const simde__m128i*)ctx.v4.u8);
  simde__m128i v5 = simde_mm_load_si128((const simde__m128i*)ctx.v5.u8);
  simde__m128i v6 = simde_mm_load_si128((const simde__m128i*)ctx.v6.u8);
  simde__m128i v7 = simde_mm_load_si128((const simde__m128i*)ctx.v7.u8);
  simde__m128i v8 = simde_mm_load_si128((const simde__m128i*)ctx.v8.u8);
  simde__m128i v9 = simde_mm_load_si128((const simde__m128i*)ctx.v9.u8);
  simde__m128i v10 = simde_mm_load_si128((const simde__m128i*)ctx.v10.u8);
  simde__m128i v11 = simde_mm_load_si128((const simde__m128i*)ctx.v11.u8);
  simde__m128i v12 = simde_mm_load_si128((const simde__m128i*)ctx.v12.u8);
  simde__m128i v13 = simde_mm_load_si128((const simde__m128i*)ctx.v13.u8);
  do {
    r8.u64 = pgr4::GetW(base, o + 248);
    if (r8.u32 != 0) {
      v0 = simde_mm_set1_epi32(0x1);
      r7.s64 = 0;
      v13 = simde_mm_set1_epi32(0x0);
      v12 = simde_mm_set1_epi32(int(0xFFFFFFFF));
      v1 = simde_mm_set1_epi32(0x3F000000);
      v6 = simde_mm_set1_epi32(0x3F800000);
      v3 = simde_mm_set1_epi32(0x7FFFFFFF);
      do {
        const uint64_t r11 = r7.u64 + uint64_t(pgr4::GetW(base, o + 240));
        v9 = PGR4_LVX(lim_hi);
        r9.u64 = pgr4::GetW(base, o + 8);
        v2 = PGR4_LVX(lim_lo);
        r8.s64 = r8.s64 + -1;
        r7.s64 = r7.s64 + 12;
        uint64_t r10 = pgr4::GetH(base, uint32_t(r11));
        const uint32_t t31 = uint32_t(r11) + 4u;
        simde__m128i v31 = simde_mm_shuffle_epi32(PGR4_LVLX(t31), 0xFF);
        r6.u64 = pgr4::GetH(base, uint32_t(r11) + 2u);
        r10 = r10 * 112u;
        r6.u64 = r6.u64 * 112u;
        r10 = r10 + r9.u64;
        r9.u64 = r6.u64 + r9.u64;
        v5 = PGR4_LVX(uint32_t(r10));
        v4 = PGR4_LVX(r9.u32);
        ctx.fpscr.enableFlushMode();
        v8 = I(simde_mm_sub_ps(F(v4), F(v5)));
        const uint32_t t0 = uint32_t(r10) + 96u, t11 = r9.u32 + 96u;
        v0 = PGR4_LVLX(t0);
        v11 = PGR4_LVLX(t11);
        v12 = simde_mm_shuffle_epi32(v0, 0xFF);
        v11 = simde_mm_shuffle_epi32(v11, 0xFF);
        v10 = I(simde_mm_add_ps(F(v12), F(v11)));
        v12 = I(simde_mm_blend_ps(F(v12), simde_mm_permute_ps(F(v13), 228), 1));
        v11 = I(simde_mm_blend_ps(F(v11), simde_mm_permute_ps(F(v13), 228), 1));
        v0 = I(simde_mm_dp_ps(F(v8), F(v8), 0xEF));
        v7 = I(REX_VREFP(F(v10)));
        simde__m128i v29 = v10;
        v10 = simde_mm_and_si128(v10, v3);
        simde__m128i v28 = I(simde_mm_cmpgt_ps(F(v10), F(v9)));
        v10 = I(REX_VRSQRTEFP(F(v0)));
        v2 = I(simde_mm_cmpgt_ps(F(v2), F(v0)));
        v29 = I(REX_VNMSUBFP(F(v7), F(v29), F(v6)));
        const simde__m128i v25 = I(simde_mm_cmpgt_ps(F(v0), F(v9)));
        simde__m128i v30 = I(simde_mm_mul_ps(F(v10), F(v10)));
        v7 = I(REX_VMADDFP(F(v7), F(v29), F(v7)));
        v29 = I(simde_mm_mul_ps(F(v10), F(v1)));
        v2 = simde_mm_and_si128(v25, v2);
        v30 = I(REX_VNMSUBFP(F(v0), F(v30), F(v6)));
        v7 = I(Sel(F(v13), F(v7), F(v28)));
        v10 = I(REX_VMADDFP(F(v30), F(v29), F(v10)));
        const uint32_t t30 = uint32_t(r11) + 8u;
        v30 = simde_mm_shuffle_epi32(PGR4_LVLX(t30), 0xFF);
        v10 = I(Sel(F(v13), F(v10), F(v2)));
        v0 = I(simde_mm_mul_ps(F(v0), F(v10)));
        v2 = I(REX_VREFP(F(v0)));
        v10 = v0;
        v28 = simde_mm_and_si128(v0, v3);
        v31 = I(simde_mm_sub_ps(F(v0), F(v31)));
        v9 = I(simde_mm_cmpgt_ps(F(v28), F(v9)));
        v0 = v2;
        v2 = I(simde_mm_mul_ps(F(v30), F(v31)));
        v10 = I(REX_VNMSUBFP(F(v0), F(v10), F(v6)));
        v0 = I(REX_VMADDFP(F(v0), F(v10), F(v0)));
        v0 = I(Sel(F(v13), F(v0), F(v9)));
        v0 = I(simde_mm_mul_ps(F(v2), F(v0)));
        v0 = I(simde_mm_mul_ps(F(v8), F(v0)));
        v12 = I(simde_mm_mul_ps(F(v0), F(v12)));
        v0 = I(simde_mm_mul_ps(F(v0), F(v11)));
        v12 = I(simde_mm_mul_ps(F(v12), F(v7)));
        v0 = I(simde_mm_mul_ps(F(v0), F(v7)));
        v12 = I(simde_mm_add_ps(F(v5), F(v12)));
        v0 = I(simde_mm_sub_ps(F(v4), F(v0)));
        PGR4_STVX(uint32_t(r10), v12);
        PGR4_STVX(r9.u32, v0);
      } while (r8.u32 != 0);
    }
    passes = passes - 1;
  } while (uint32_t(passes) != 0);
  ctx.r4.s64 = int64_t(-2111504384) + -3248;
  ctx.r5.s64 = 96;
  ctx.r6 = r6;
  ctx.r7 = r7;
  ctx.r8 = r8;
  ctx.r9 = r9;
  using katamari::PutV;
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

namespace n_827E3AC0 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4VecMadd1K)) [[unlikely]] return false;
  const uint32_t d = ctx.r3.u32, a = ctx.r4.u32, b = ctx.r5.u32, sv = ctx.r6.u32;
  if (((d | a | b) & 15u) != 0) [[unlikely]] return false;
  const bool clear = a != d && b != d;
  const uint32_t w0 = clear ? (d & ~31u) : d, wlen = d + 1024u - w0;
  if (!detail::Straight(w0, wlen) || !detail::Straight(a, 1024) || !detail::Straight(b, 1024)) [[unlikely]]
    return false;
  if ((a != d && pgr4::Overlap(w0, wlen, a, 1024)) || (b != d && pgr4::Overlap(w0, wlen, b, 1024)) ||
      pgr4::Overlap(w0, wlen, sv & ~15u, 16)) [[unlikely]]
    return false;
  s.Hand(kP4VecMadd1K, 1024);
  if (!s.Note(w0, wlen)) [[unlikely]] return true;
  if (w0 != d) std::memset(::banjo::hot::Raw(base, w0), 0, d - w0);
  const simde__m128 sp = PGR4_LVLX_SPLAT(sv);
  ctx.fpscr.enableFlushMode();
  const uint8_t* const pa = ::banjo::hot::Raw(base, a);
  const uint8_t* const pb = ::banjo::hot::Raw(base, b);
  uint8_t* const pd = ::banjo::hot::Raw(base, d);
  simde__m128 last[16];
  for (uint32_t round = 0; round < 4; ++round) {
    simde__m128 r[16];
    for (uint32_t j = 0; j < 16; ++j) {
      const uint32_t off = round * 256u + j * 16u;
      const simde__m128 va = simde_mm_castsi128_ps(katamari::LoadV(pa + off));
      const simde__m128 vb = simde_mm_castsi128_ps(katamari::LoadV(pb + off));
      r[j] = REX_VMADDFP(sp, vb, va);
    }
    for (uint32_t j = 0; j < 16; ++j) katamari::StoreV(pd + round * 256u + j * 16u, simde_mm_castps_si128(r[j]));
    if (round == 3)
      for (uint32_t j = 0; j < 16; ++j) last[j] = r[j];
  }
  ::banjo::hot::Card(base, w0, wlen);
  ctx.r3.s64 = ctx.r3.s64 + 1024;
  ctx.r4.s64 = ctx.r4.s64 + 1024;
  ctx.r5.s64 = ctx.r5.s64 + 1024;
  ctx.r6.s64 = 160;
  ctx.r7.s64 = 176;
  ctx.r8.s64 = 192;
  ctx.r9.s64 = 208;
  using pgr4::PutPs;
  PutPs(ctx.v0, sp);
  PutPs(ctx.v1, last[13]);
  PutPs(ctx.v2, last[11]);
  PutPs(ctx.v3, last[10]);
  PutPs(ctx.v4, last[9]);
  PutPs(ctx.v5, last[8]);
  PutPs(ctx.v6, last[7]);
  PutPs(ctx.v7, last[6]);
  PutPs(ctx.v8, last[5]);
  PutPs(ctx.v9, last[4]);
  PutPs(ctx.v10, last[3]);
  PutPs(ctx.v11, last[2]);
  PutPs(ctx.v12, last[14]);
  PutPs(ctx.v13, last[12]);
  return true;
}

}

namespace n_827E3878 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4VecAdd1K)) [[unlikely]] return false;
  const uint32_t d = ctx.r3.u32, a = ctx.r4.u32, b = ctx.r5.u32;
  if (((d | a | b) & 15u) != 0) [[unlikely]] return false;
  const bool clear = a != d && b != d;
  const uint32_t w0 = clear ? (d & ~31u) : d, wlen = d + 1024u - w0;
  if (!detail::Straight(w0, wlen) || !detail::Straight(a, 1024) || !detail::Straight(b, 1024)) [[unlikely]]
    return false;
  if ((a != d && pgr4::Overlap(w0, wlen, a, 1024)) || (b != d && pgr4::Overlap(w0, wlen, b, 1024))) [[unlikely]]
    return false;
  s.Hand(kP4VecAdd1K, 1024);
  if (!s.Note(w0, wlen)) [[unlikely]] return true;
  if (w0 != d) std::memset(::banjo::hot::Raw(base, w0), 0, d - w0);
  ctx.fpscr.enableFlushMode();
  const uint8_t* const pa = ::banjo::hot::Raw(base, a);
  const uint8_t* const pb = ::banjo::hot::Raw(base, b);
  uint8_t* const pd = ::banjo::hot::Raw(base, d);
  simde__m128 last[16];
  for (uint32_t round = 0; round < 4; ++round) {
    simde__m128 r[16];
    for (uint32_t j = 0; j < 16; ++j) {
      const uint32_t off = round * 256u + j * 16u;
      r[j] = simde_mm_add_ps(simde_mm_castsi128_ps(katamari::LoadV(pa + off)),
                             simde_mm_castsi128_ps(katamari::LoadV(pb + off)));
    }
    for (uint32_t j = 0; j < 16; ++j) katamari::StoreV(pd + round * 256u + j * 16u, simde_mm_castps_si128(r[j]));
    if (round == 3)
      for (uint32_t j = 0; j < 16; ++j) last[j] = r[j];
  }
  ::banjo::hot::Card(base, w0, wlen);
  ctx.r3.s64 = ctx.r3.s64 + 1024;
  ctx.r4.s64 = ctx.r4.s64 + 1024;
  ctx.r5.s64 = ctx.r5.s64 + 1024;
  ctx.r6.s64 = 160;
  ctx.r7.s64 = 176;
  ctx.r8.s64 = 192;
  ctx.r9.s64 = 208;
  ctx.r10.s64 = 224;
  using pgr4::PutPs;
  PutPs(ctx.v0, last[0]);
  PutPs(ctx.v13, last[1]);
  PutPs(ctx.v12, last[2]);
  PutPs(ctx.v11, last[3]);
  PutPs(ctx.v10, last[4]);
  PutPs(ctx.v9, last[5]);
  PutPs(ctx.v8, last[6]);
  PutPs(ctx.v7, last[7]);
  PutPs(ctx.v6, last[8]);
  PutPs(ctx.v5, last[9]);
  PutPs(ctx.v4, last[10]);
  PutPs(ctx.v3, last[11]);
  PutPs(ctx.v2, last[12]);
  PutPs(ctx.v1, last[13]);
  return true;
}

}

namespace n_826C9908 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4Constants)) [[unlikely]] return false;
  REX_DEAD_SAVE(BANJO_HOT_STORE_D_U64(ctx.r1.u32, -8, uint64_t(0)));
  return constants::Upload(ctx, base, s, 120, 0);
}

}

namespace n_826C99F0 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4Constants)) [[unlikely]] return false;
  REX_DEAD_SAVE(BANJO_HOT_STORE_D_U64(ctx.r1.u32, -8, uint64_t(0)));
  return constants::Upload(ctx, base, s, 376, 8);
}

}

namespace n_826E2048 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4Transpose)) [[unlikely]] return false;
  const uint32_t d = ctx.r3.u32, a = ctx.r4.u32;
  if (!detail::Straight(a & ~15u, ((a + 63u) & ~15u) + 16u - (a & ~15u)) ||
      !detail::Straight(d & ~3u, ((d + 60u) & ~3u) + 4u - (d & ~3u))) [[unlikely]]
    return false;
  s.Hand(kP4Transpose, 64);
  using vi = simde__m128i;
  auto L = [&](uint32_t x) { return REX_BSWAP128(simde_mm_load_si128((const vi*)REX_RAW_ADDR(x & ~0xFu))); };
  auto P = [](vi x, vi y, vi c) { return rex::ppc::simde_mm_perm_epi8_(x, y, c); };
  vi v10 = L(a);
  vi v0 = simde_mm_load_si128((const vi*)&::rex::ppc::VectorShiftTableL[(a & 0xFu) * 16]);
  const vi v7 = simde_mm_load_si128((const vi*)&::rex::ppc::VectorShiftTableR[(d & 0xFu) * 16]);
  vi v13 = L(a + 16u);
  vi v12 = L(a + 32u);
  v10 = P(v10, v13, v0);
  vi v11 = L(a + 48u);
  v13 = P(v13, v12, v0);
  vi v9 = L(a + 63u);
  v12 = P(v12, v11, v0);
  v0 = P(v11, v9, v0);
  v11 = simde_mm_unpackhi_epi32(v12, v10);
  v12 = simde_mm_unpacklo_epi32(v12, v10);
  v10 = simde_mm_unpackhi_epi32(v0, v13);
  v0 = simde_mm_unpacklo_epi32(v0, v13);
  v13 = simde_mm_unpackhi_epi32(v10, v11);
  v11 = simde_mm_unpacklo_epi32(v10, v11);
  v9 = simde_mm_unpacklo_epi32(v0, v12);
  v10 = simde_mm_unpackhi_epi32(v0, v12);
  v0 = REX_VPERM1(v13, v7);
  v13 = REX_VPERM1(v11, v7);
  v11 = REX_VPERM1(v9, v7);
  v12 = REX_VPERM1(v10, v7);
  PPCVRegister q0, q13, q12, q11;
  katamari::PutV(q0, v0);
  katamari::PutV(q13, v13);
  katamari::PutV(q12, v12);
  katamari::PutV(q11, v11);
  const PPCVRegister* const src[4] = {&q0, &q13, &q12, &q11};
  for (uint32_t k = 0; k < 16; ++k) {
    const uint32_t ea = (d + 4u * k) & ~0x3u;
    if (!s.Note(ea, 4)) [[unlikely]] return true;
    pgr4::PutW(base, ea, REX_LANE_U32(*src[k >> 2], 3 - ((ea & 0xF) >> 2)));
    ::banjo::hot::Card(base, ea, 4);
  }
  ctx.r4.s64 = ctx.r3.s64 + 60;
  ctx.r5.s64 = ctx.r3.s64 + 56;
  ctx.r6.s64 = ctx.r3.s64 + 32;
  ctx.r7.s64 = ctx.r3.s64 + 52;
  ctx.r8.s64 = ctx.r3.s64 + 36;
  ctx.r9.s64 = ctx.r3.s64 + 40;
  ctx.r10.s64 = ctx.r3.s64 + 44;
  using katamari::PutV;
  PutV(ctx.v0, v0);
  PutV(ctx.v7, v7);
  PutV(ctx.v9, v9);
  PutV(ctx.v10, v10);
  PutV(ctx.v11, v11);
  PutV(ctx.v12, v12);
  PutV(ctx.v13, v13);
  return true;
}

}

namespace n_82817EA0 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4Filter)) [[unlikely]] return false;
  const int32_t n = ctx.r4.s32;
  const uint32_t st = ctx.r5.u32, x = ctx.r6.u32;
  if (n < 0 || n > (1 << 20)) [[unlikely]] return false;
  const uint32_t xlen = uint32_t(n) * 4u + 4u;
  if (!detail::Straight(x, xlen) || !detail::Straight(st, 12) || pgr4::Overlap(x, xlen, st, 12)) [[unlikely]]
    return false;
  s.Hand(kP4Filter, uint32_t(n));
  if (!s.Note(x, xlen) || !s.Note(st, 12)) [[unlikely]] return true;
  auto ld = [&](uint32_t a) {
    const uint32_t w = pgr4::GetW(base, a);
    float f;
    std::memcpy(&f, &w, 4);
    return double(f);
  };
  auto stf = [&](uint32_t a, double v) {
    const float f = float(v);
    uint32_t w;
    std::memcpy(&w, &f, 4);
    pgr4::PutW(base, a, w);
  };
  const double f1 = ctx.f1.f64, f2 = ctx.f2.f64;
  double f10 = ctx.f10.f64, f11 = ctx.f11.f64, f12, f13;
  ctx.fpscr.disableFlushMode();
  double f0 = ld(st + 4);
  uint64_t r9 = 0;
  f13 = ld(st + 8);
  if (n >= 4) {
    uint32_t turns = ((uint32_t(n) - 4u) >> 2) + 1u;
    r9 = uint32_t(turns << 2);
    uint32_t p = x + 8u;
    do {
      f12 = ld(p - 8);
      f13 = REX_FMULS_L(f13, f2);
      f11 = REX_FADDS(f12, f0);
      f0 = ld(p - 4);
      f13 = REX_FMADDS(f11, f1, f13);
      stf(p - 8, f13);
      f11 = REX_FADDS(f0, f12);
      f12 = ld(p);
      f10 = REX_FMULS_L(f13, f2);
      f13 = REX_FMADDS(f11, f1, f10);
      stf(p - 4, f13);
      f11 = REX_FADDS(f12, f0);
      f0 = ld(p + 4);
      f12 = REX_FADDS(f0, f12);
      f10 = REX_FMULS_L(f13, f2);
      f13 = REX_FMADDS(f11, f1, f10);
      stf(p, f13);
      f11 = REX_FMULS_L(f13, f2);
      f13 = REX_FMADDS(f12, f1, f11);
      stf(p + 4, f13);
      p += 16u;
    } while (--turns != 0);
  }
  if (uint32_t(r9) < uint32_t(n)) {
    uint32_t p = uint32_t(uint32_t(r9) << 2) + x;
    uint32_t left = uint32_t(n) - uint32_t(r9);
    do {
      f12 = ld(p);
      f13 = REX_FMULS_L(f13, f2);
      f11 = REX_FADDS(f12, f0);
      f0 = f12;
      f13 = REX_FMADDS(f11, f1, f13);
      stf(p, f13);
      p += 4u;
    } while (--left != 0);
  }
  const uint32_t last = uint32_t(uint32_t(n) << 2) + x;
  f12 = REX_FMULS_L(f13, f2);
  stf(st + 8, f13);
  stf(st + 4, f0);
  f13 = ld(last);
  f0 = REX_FADDS(f13, f0);
  f0 = REX_FMADDS(f0, f1, f12);
  stf(last, f0);
  stf(st, f0);
  ::banjo::hot::Card(base, x, xlen);
  ::banjo::hot::Card(base, st, 12);
  ctx.f10.f64 = f10;
  ctx.f11.f64 = f11;
  ctx.f12.f64 = f12;
  ctx.f13.f64 = f13;
  ctx.r9.u64 = r9;
  return true;
}

}

namespace n_828CCA40 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4TreeNext)) [[unlikely]] return false;
  const uint32_t it = ctx.r3.u32;
  if (REX_LOAD_D_U32(it, 0) == 0) [[unlikely]] return false;
  uint32_t r11 = REX_LOAD_D_U32(it, 4);
  if (REX_LOAD_D_U8(r11, 49) != 0) [[unlikely]] return false;
  s.Hand(kP4TreeNext, 0);
  PPCRegister r9 = ctx.r9, r10 = ctx.r10;
  r10.u64 = REX_LOAD_D_U32(r11, 8);
  r9.u64 = REX_LOAD_D_U8(r10.u32, 49);
  if (r9.u32 == 0) {
    r11 = REX_LOAD_D_U32(r10.u32, 0);
    r9.u64 = REX_LOAD_D_U8(r11, 49);
    while (r9.u32 == 0) {
      r10.u64 = r11;
      r11 = REX_LOAD_D_U32(r10.u32, 0);
      r9.u64 = REX_LOAD_D_U8(r11, 49);
    }
    BANJO_HOT_STORE_D_U32_C(it, 4, r10.u32);
    if (s.Stopped()) [[unlikely]] return true;
  } else {
    r11 = REX_LOAD_D_U32(r11, 4);
    r10.u64 = REX_LOAD_D_U8(r11, 49);
    while (r10.u32 == 0) {
      r10.u64 = REX_LOAD_D_U32(it, 4);
      r9.u64 = REX_LOAD_D_U32(r11, 8);
      if (r10.u32 != r9.u32) break;
      BANJO_HOT_STORE_D_U32_C(it, 4, r11);
      if (s.Stopped()) [[unlikely]] return true;
      r11 = REX_LOAD_D_U32(r11, 4);
      r10.u64 = REX_LOAD_D_U8(r11, 49);
    }
    BANJO_HOT_STORE_D_U32_C(it, 4, r11);
    if (s.Stopped()) [[unlikely]] return true;
  }
  ctx.r9 = r9;
  ctx.r10 = r10;
  return true;
}

}

namespace n_822C31D0 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4MatConvert)) [[unlikely]] return false;
  const uint32_t d = ctx.r3.u32, a = ctx.r4.u32, sp = ctx.r1.u32;
  const uint32_t alo = a & ~15u, ahi = ((a + 56u) & ~15u) + 16u, slo = (sp - 96u) & ~15u, shi = ((sp - 16u) & ~15u) + 16u;
  if (!detail::Straight(alo, ahi - alo) || !detail::Straight(d, 64) || !detail::Straight(slo, shi - slo)) [[unlikely]]
    return false;
  if (pgr4::Overlap(d, 64, alo, ahi - alo) || pgr4::Overlap(d, 64, slo, shi - slo) ||
      pgr4::Overlap(alo, ahi - alo, slo, shi - slo)) [[unlikely]]
    return false;
  s.Hand(kP4MatConvert, 64);
  using vi = simde__m128i;
  const vi row0 = PGR4_LVX(a), row1 = PGR4_LVX(a + 16u), row2 = PGR4_LVX(a + 32u);
  const vi r0y = simde_mm_shuffle_epi32(row0, 0x55), r0z = simde_mm_shuffle_epi32(row0, 0xAA),
           r0w = simde_mm_shuffle_epi32(row0, 0xFF);
  const vi r1y = simde_mm_shuffle_epi32(row1, 0x55), r1z = simde_mm_shuffle_epi32(row1, 0xAA),
           r1w = simde_mm_shuffle_epi32(row1, 0xFF);
  const vi r2y = simde_mm_shuffle_epi32(row2, 0x55), r2z = simde_mm_shuffle_epi32(row2, 0xAA),
           r2w = simde_mm_shuffle_epi32(row2, 0xFF);
  auto lane = [](vi v) { return uint32_t(simde_mm_cvtsi128_si32(v)); };
  const uint32_t c0 = REX_RO_CFG_U32(0x82258A0C, 0x0u, REX_LOAD_D_U32(uint32_t(int32_t(-2111438848)), -30196));
  const uint32_t c1 = REX_RO_CFG_U32(0x82258A24, 0x3F800000u, REX_LOAD_D_U32(uint32_t(int32_t(-2111438848)), -30172));
  using rex::ppc::QuietSingleBits;
  const uint32_t words[16] = {QuietSingleBits(lane(r0w)), QuietSingleBits(lane(r0z)), QuietSingleBits(lane(r0y)),
                              QuietSingleBits(c0),        QuietSingleBits(lane(r1w)), QuietSingleBits(lane(r1z)),
                              QuietSingleBits(lane(r1y)), QuietSingleBits(c0),        QuietSingleBits(lane(r2w)),
                              QuietSingleBits(lane(r2z)), QuietSingleBits(lane(r2y)), QuietSingleBits(c0),
                              QuietSingleBits(REX_LOAD_D_U32(a, 48)), QuietSingleBits(REX_LOAD_D_U32(a, 52)),
                              QuietSingleBits(REX_LOAD_D_U32(a, 56)), QuietSingleBits(c1)};
  const uint32_t fb12 = lane(r0w), fb13 = lane(r0z);
  if (!s.Note(d, 64) || !s.Note(slo, shi - slo)) [[unlikely]] return true;
  for (uint32_t k = 0; k < 16; ++k) pgr4::PutW(base, d + 4u * k, words[k]);
  ::banjo::hot::Card(base, d, 64);
  auto slot = [&](uint32_t off, vi v) {
    simde_mm_store_si128((vi*)REX_RAW_ADDR((sp - off) & ~0xFu), REX_BSWAP128(v));
  };
  slot(96, r2w);
  slot(80, r1z);
  slot(64, r1w);
  slot(48, r1y);
  slot(32, r2y);
  slot(16, r2z);
  ctx.f12.f64 = rex::ppc::SingleToDoublePure(fb12);
  ctx.f13.f64 = rex::ppc::SingleToDoublePure(fb13);
  ctx.r9.s64 = -2111438848;
  ctx.r10.s64 = ctx.r4.s64 + 32;
  using katamari::PutV;
  PutV(ctx.v0, r1w);
  PutV(ctx.v9, r1z);
  PutV(ctx.v10, r2z);
  PutV(ctx.v11, r2y);
  PutV(ctx.v12, r2w);
  PutV(ctx.v13, row1);
  return true;
}

}

namespace n_82343198 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4Sampler)) [[unlikely]] return false;
  s.Hand(kP4Sampler, 0);
  PPCRegister r4 = ctx.r4, r5 = ctx.r5, r6{}, r7{}, r8{}, r9{}, r10{}, r11{};
  const PPCRegister r3 = ctx.r3;
  if (r5.s32 == 5) {
    r11.u64 = uint32_t(r4.u32 << 3);
    r11.u64 = r4.u64 + r11.u64;
    r11.u64 = uint32_t(r11.u32 << 3);
    r11.u64 = r11.u64 + r3.u64;
    r5.u64 = REX_LOAD_D_U32(r11.u32, 756);
  }
  r11.u64 = uint32_t(r4.u32 << 3);
  r11.u64 = r4.u64 + r11.u64;
  r11.u64 = uint32_t(r11.u32 << 3);
  r7.u64 = r11.u64 + r3.u64;
  r11.u64 = REX_LOAD_D_U32(r7.u32, 752);
  if (r5.s32 == r11.s32) {
    ctx.r7 = r7;
    return true;
  }
  if (r5.u32 > 3) {
    r8.s64 = 2147418112;
    r8.u64 = r8.u64 | 65535;
  } else {
    static constexpr int64_t kField[4] = {0, 2, 1, 6};
    r8.s64 = kField[r5.u32];
  }
  r9.s64 = r4.s64 + 32;
  r11.u64 = REX_LOAD_D_U32(r3.u32, 2008);
  r6.s64 = 1;
  r9.u64 = r9.u64 & 0xFFFFFFFF;
  r6.u64 = __builtin_rotateleft64(r6.u64, 63);
  r10.s64 = r4.s64 + 48;
  r6.u64 = r9.u8 & 0x40 ? 0 : (r6.u64 >> (r9.u8 & 0x7F));
  r9.u64 = uint32_t(r10.u32 << 1);
  r10.u64 = r10.u64 + r9.u64;
  r10.u64 = uint32_t(r10.u32 << 3);
  r9.u64 = REX_LOAD_U32(r10.u32 + r11.u32);
  r9.u64 = (uint32_t(r8.u32 << 10) & 0x1C00u) | (r9.u64 & 0xFFFFFFFFFFFFE3FFull);
  BANJO_HOT_STORE_U32_C(r10.u32 + r11.u32, r9.u32);
  r10.u64 = REX_LOAD_D_U64(r11.u32, 24);
  r10.u64 = r6.u64 | r10.u64;
  BANJO_HOT_STORE_D_U64_C(r11.u32, 24, r10.u64);
  BANJO_HOT_STORE_D_U32_C(r7.u32, 752, r5.u32);
  if (s.Stopped()) [[unlikely]] return true;
  ctx.r6 = r6;
  ctx.r7 = r7;
  ctx.r8 = r8;
  ctx.r9 = r9;
  ctx.r10 = r10;
  return true;
}

}

namespace n_82343348 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4Sampler)) [[unlikely]] return false;
  s.Hand(kP4Sampler, 1);
  PPCRegister r4 = ctx.r4, r5 = ctx.r5, r6{}, r7{}, r8{}, r9{}, r10{}, r11{};
  const PPCRegister r3 = ctx.r3;
  if (r5.s32 == 5) {
    r11.u64 = uint32_t(r4.u32 << 3);
    r11.u64 = r4.u64 + r11.u64;
    r11.u64 = uint32_t(r11.u32 << 3);
    r11.u64 = r11.u64 + r3.u64;
    r5.u64 = REX_LOAD_D_U32(r11.u32, 772);
  }
  r11.u64 = uint32_t(r4.u32 << 3);
  r11.u64 = r4.u64 + r11.u64;
  r11.u64 = uint32_t(r11.u32 << 3);
  r7.u64 = r11.u64 + r3.u64;
  r11.u64 = REX_LOAD_D_U32(r7.u32, 768);
  if (r5.s32 == r11.s32) {
    ctx.r5 = r5;
    ctx.r7 = r7;
    return true;
  }
  if (r5.u32 > 3) {
    r8.s64 = 2147418112;
    r8.u64 = r8.u64 | 65535;
  } else {
    static constexpr int64_t kField[4] = {0, 2, 1, 6};
    r8.s64 = kField[r5.u32];
  }
  r9.s64 = r4.s64 + 32;
  r11.u64 = REX_LOAD_D_U32(r3.u32, 2008);
  r6.s64 = 1;
  r9.u64 = r9.u64 & 0xFFFFFFFF;
  r6.u64 = __builtin_rotateleft64(r6.u64, 63);
  r10.s64 = r4.s64 + 48;
  r6.u64 = r9.u8 & 0x40 ? 0 : (r6.u64 >> (r9.u8 & 0x7F));
  r9.u64 = uint32_t(r10.u32 << 1);
  r10.u64 = r10.u64 + r9.u64;
  r10.u64 = uint32_t(r10.u32 << 3);
  r9.u64 = REX_LOAD_U32(r10.u32 + r11.u32);
  r9.u64 = (uint32_t(r8.u32 << 16) & 0x70000u) | (r9.u64 & 0xFFFFFFFFFFF8FFFFull);
  BANJO_HOT_STORE_U32_C(r10.u32 + r11.u32, r9.u32);
  r10.u64 = REX_LOAD_D_U64(r11.u32, 24);
  r10.u64 = r6.u64 | r10.u64;
  BANJO_HOT_STORE_D_U64_C(r11.u32, 24, r10.u64);
  BANJO_HOT_STORE_D_U32_C(r7.u32, 768, r5.u32);
  if (s.Stopped()) [[unlikely]] return true;
  ctx.r5 = r5;
  ctx.r6 = r6;
  ctx.r7 = r7;
  ctx.r8 = r8;
  ctx.r9 = r9;
  ctx.r10 = r10;
  return true;
}

}

namespace n_826A50F0 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4Memset)) [[unlikely]] return false;
  if (ctx.r5.u64 >> 32) [[unlikely]] return false;
  const uint32_t dst = ctx.r3.u32, n = ctx.r5.u32;
  if (n > (64u << 20)) [[unlikely]] return false;
  s.Hand(kP4Memset, n);
  if (n == 0) return true;
  if (!detail::Straight(dst, n)) [[unlikely]] return false;
  if (!s.Note(dst, n)) [[unlikely]] return true;
  ::banjo::hot::Card(base, dst, n);
  uint8_t* const d = ::banjo::hot::Raw(base, dst);
  if (n <= 64)
    detail::FillSmall(d, ctx.r4.u8, n);
  else
    std::memset(d, int(ctx.r4.u8), n);
  return true;
}

}

namespace n_822C18E0 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4FrustumBuild)) [[unlikely]] return false;
  const uint32_t d = ctx.r3.u32, m = ctx.r4.u32;
  if (!detail::Straight(d & ~15u, ((d + 80u) & ~15u) + 16u - (d & ~15u)) || !detail::Straight(m, 64) ||
      pgr4::Overlap(d & ~15u, ((d + 80u) & ~15u) + 16u - (d & ~15u), m, 64)) [[unlikely]]
    return false;
  s.Hand(kP4FrustumBuild, 0);
  auto f = [&](uint32_t off) { return double(REX_LOAD_D_F32(m, off)); };
  ctx.fpscr.disableFlushMode();
  static constexpr uint8_t kOps[20][4] = {
      {0, 0, 12, 1},   {4, 28, 16, 1},  {8, 32, 44, 1},  {12, 48, 60, 1}, {16, 12, 0, 0},  {20, 28, 16, 0},
      {24, 44, 32, 0}, {28, 60, 48, 0}, {32, 4, 12, 1},  {36, 28, 20, 1}, {40, 36, 44, 1}, {44, 60, 52, 1},
      {48, 12, 4, 0},  {52, 28, 20, 0}, {56, 44, 36, 0}, {60, 60, 52, 0}, {80, 12, 8, 0},  {84, 28, 24, 0},
      {88, 44, 40, 0}, {92, 60, 56, 0}};
  if (!s.Note(d, 96)) [[unlikely]] return true;
  for (uint32_t k = 0; k < 16; ++k) {
    const double b = f(kOps[k][1]), a = f(kOps[k][2]);
    PPCRegister t{};
    t.f32 = float(kOps[k][3] ? REX_FADDS(b, a) : REX_FSUBS(b, a));
    pgr4::PutW(base, d + kOps[k][0], t.u32);
  }
  for (uint32_t k = 0; k < 4; ++k)
    pgr4::PutW(base, d + 64u + 4u * k, rex::ppc::QuietSingleBits(uint32_t(REX_LOAD_D_U32(m, 8u + 16u * k))));
  for (uint32_t k = 16; k < 20; ++k) {
    const double b = f(kOps[k][1]), a = f(kOps[k][2]);
    PPCRegister t{};
    t.f32 = float(REX_FSUBS(b, a));
    pgr4::PutW(base, d + kOps[k][0], t.u32);
  }
  ::banjo::hot::Card(base, d, 96);
  const double f13 = f(56);
  using pgr4::F;
  using pgr4::I;
  const simde__m128 v10 = pgr4::Zero(), v11 = F(simde_mm_set1_epi32(0x3F000000));
  simde__m128 v0{}, v7{}, v8{}, v9{}, v12{}, v13{};
  for (uint32_t k = 0; k < 6; ++k) {
    const uint32_t p = d + 16u * k;
    v12 = F(PGR4_LVX(p));
    ctx.fpscr.enableFlushMode();
    v0 = simde_mm_dp_ps(v12, v12, 0xEF);
    v13 = REX_VRSQRTEFP(v0);
    v9 = v0;
    v8 = simde_mm_mul_ps(v0, v11);
    v0 = simde_mm_cmpeq_ps(v0, v10);
    v7 = simde_mm_mul_ps(v13, v13);
    v8 = REX_VNMSUBFP(v8, v7, v11);
    v13 = REX_VMADDFP(v13, v8, v13);
    v13 = simde_mm_mul_ps(v12, v13);
    v0 = pgr4::Sel(v13, v9, v0);
    PGR4_STVX(p, I(v0));
  }
  ctx.f13.f64 = f13;
  ctx.r10.s64 = 0;
  using pgr4::PutPs;
  PutPs(ctx.v0, v0);
  PutPs(ctx.v7, v7);
  PutPs(ctx.v8, v8);
  PutPs(ctx.v9, v9);
  PutPs(ctx.v10, v10);
  PutPs(ctx.v11, v11);
  PutPs(ctx.v12, v12);
  PutPs(ctx.v13, v13);
  return true;
}

}

namespace n_828D7DB0 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return n_82C111C0::Native(ctx, base, s);
}

}

namespace pgr4_crt {
[[gnu::noinline]] inline void MoveLarge(uint8_t* d, const uint8_t* s, uint32_t n) { std::memmove(d, s, n); }
}

namespace n_828D8238 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kP4WordCopy)) [[unlikely]] return false;
  const uint64_t d64 = ctx.r3.u64, s64 = ctx.r4.u64, n64 = ctx.r5.u64;
  if (n64 >= 0x80000000ull) [[unlikely]] return false;
  const uint32_t d = uint32_t(d64), src = uint32_t(s64), n = uint32_t(n64);
  if (n != 0) {
    if (!detail::Straight(d, n) || !detail::Straight(src, n)) [[unlikely]] return false;
    if (uint32_t(d - src) - 1u < n - 1u) [[unlikely]] return false;
  }
  const uint32_t mis = d & 3u;
  const uint32_t head = mis ? (n < 4u - mis ? n : 4u - mis) : 0u;
  const uint32_t words = (n - head) >> 2;
  s.Hand(kP4WordCopy, n);
  uint32_t last = 0;
  if (words != 0) {
    const uint8_t* q = ::banjo::hot::Raw(base, src + head + 4u * (words - 1u));
    last = uint32_t(q[0]) << 24 | uint32_t(q[1]) << 16 | uint32_t(q[2]) << 8 | uint32_t(q[3]);
  }
  if (n != 0) {
    if (!s.Note(d, n)) [[unlikely]] return true;
    ::banjo::hot::Card(base, d, n);
    uint8_t* dp = ::banjo::hot::Raw(base, d);
    const uint8_t* sp = ::banjo::hot::Raw(base, src);
    if (n <= 64u)
      detail::CopySmall(dp, sp, n);
    else if (n <= 128u)
      detail::CopyMedium(dp, sp, n);
    else
      pgr4_crt::MoveLarge(dp, sp, n);
  }
  ctx.r4.u64 = s64 + n64;
  ctx.r5.u64 = n64 - head;
  ctx.r6.u64 = d64 + n64;
  if (words != 0) {
    ctx.r7.u64 = last;
    if ((src + head) & 3u) {
      ctx.r8.u64 = (last >> 8) & 0xFFu;
      ctx.r9.u64 = (last >> 16) & 0xFFu;
      ctx.r10.u64 = last >> 24;
    }
  }
  return true;
}

}

namespace n_828DB5F0 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!On(kMemcpy)) [[unlikely]] return false;
  const int32_t dst = ctx.r3.s32, src = ctx.r4.s32;
  if (dst == src) return true;
  if (dst > src) return false;
  return n_82C111C0::Native(ctx, base, s);
}

}

#include "cpu/hot/pgr4_hand_audio.h"
#include "cpu/hot/pgr4_hand_reverb.h"
#include "cpu/hot/pgr4_hand_audio2.h"
#include "cpu/hot/pgr4_hand_audio3.h"

}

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
  kP4Fill = 24,
  kP4ZeroBlocks = 25,
  kP4Copy1K = 26,
  kP4Deinterleave = 27,
  kP4Planes6 = 28,
  kP4Planes12 = 29,
  kP4ParticlesA = 30,
  kP4ParticlesB = 31,
  kP4MatUnaligned = 32,
  kP4VecEstimates = 33,
  kP4BitTables = 34,
  kP4VecAdd1K = 35,
  kP4Constraints = 36,
  kP4VecMadd1K = 37,
  kP4Constants = 38,
  kP4Transpose = 39,
  kP4Filter = 40,
  kP4TreeNext = 41,
  kP4MatConvert = 42,
  kP4Sampler = 43,
  kP4Memset = 44,
  kP4Project = 45,
  kP4FrustumBuild = 46,
  kP4WordCopy = 47,
  kNatives = 48
};
extern uint8_t g_state[kNatives];
uint8_t Init(uint32_t which);
[[gnu::always_inline]] inline bool On(uint32_t which) {
  const uint8_t state = g_state[which];
  if (state == 2) [[likely]] return true;
  return state == 0 && Init(which) == 2;
}

}

namespace banjo::hand {

}
