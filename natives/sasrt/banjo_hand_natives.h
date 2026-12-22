#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>

REX_EXTERN(__imp__sub_82C92CC8);
REX_EXTERN(sub_82C92CC8);

#define SASRT_HAND_NATIVES(X)                                                                                    \
  X(0, sasrt_hand_cookie_check, "stack cookie check", "calls",                                                   \
    "Hand-written native of the C runtime's stack cookie check (sub_82C92CC8, at the end of every function with "  \
    "a stack buffer): the equal path inside each localized copy instead of a real call that stored and loaded "     \
    "all of its registers (and that kept the guard from comparing those copies); the failure path declines")       \
  X(1, sasrt_hand_water_table, "water table lookup", "calls",                                                    \
    "Hand-written native of the water thread's table lookup (sub_82872180): no host flush-mode switch (two msr "  \
    "fpcr a call), no stack round trips; declines denormal or tiny lanes and the original's other paths; checked "  \
    "by the guards of the hooks that contain it")                                                               \
  X(2, sasrt_hand_sphere_fit, "bounding sphere fit", "calls",                                                    \
    "Hand-written native of the renderer thread's bounding sphere of a point list (sub_8279A888): the flush mode "  \
    "stays on through its distance loop, the square root and add of each point computed mode-free (two msr fpcr "  \
    "a point before); otherwise the machine copy's statements; checked by the guards of its hooks") \
  X(3, sasrt_hand_resampler, "audio resampler", "calls", \
    "Hand-written native of the audio resampler (sub_82720840): the unaligned vector store of each step " \
    "as one 16-byte store instead of the stvlx / stvrx byte-piece helpers; otherwise the machine copy's " \
    "statements; checked by the guards of its hooks") \
  X(4, sasrt_hand_water_step, "water simulation step", "calls", \
    "Hand-written native of the water surface simulation step (sub_8286C230, the hottest guest function): each " \
    "misaligned vector store (four stvewx of one vector) as one 16-byte store instead of four lane extractions, " \
    "byte swaps, stores and card marks; otherwise the machine copy's statements; checked by the guards of its hooks")

namespace banjo::hand {

enum : uint32_t {
#define SASRT_HAND_ENUM(ID, KEY, NAME, UNIT, DESC) k_##KEY = ID,
  SASRT_HAND_NATIVES(SASRT_HAND_ENUM)
#undef SASRT_HAND_ENUM
#define SASRT_HAND_ONE(ID, KEY, NAME, UNIT, DESC) +1
  kNatives = 0 SASRT_HAND_NATIVES(SASRT_HAND_ONE)
#undef SASRT_HAND_ONE
};
extern uint8_t g_state[kNatives + 1];
extern const char* const kNames[kNatives + 1];
extern const char* const kKeys[kNatives + 1];
extern const char* const kUnits[kNatives + 1];
uint8_t Init(uint32_t which);
[[gnu::always_inline]] inline bool On(uint32_t which) {
  const uint8_t state = g_state[which];
  if (state == 2) [[likely]] return true;
  return state == 0 && Init(which) == 2;
}

namespace detail {

struct B16 {
  uint8_t b[16];
};
[[gnu::always_inline]] inline B16 L16(const uint8_t* p) {
  B16 v;
  std::memcpy(v.b, p, 16);
  return v;
}
[[gnu::always_inline]] inline void S16(uint8_t* p, const B16& v) { std::memcpy(p, v.b, 16); }

[[gnu::always_inline]] inline void CopySmall(uint8_t* d, const uint8_t* s, uint32_t n) {
  if (n >= 16) {
    if (n > 32) {
      const B16 a = L16(s), b = L16(s + 16), c = L16(s + n - 32), e = L16(s + n - 16);
      S16(d, a);
      S16(d + 16, b);
      S16(d + n - 32, c);
      S16(d + n - 16, e);
    } else {
      const B16 a = L16(s), e = L16(s + n - 16);
      S16(d, a);
      S16(d + n - 16, e);
    }
  } else if (n >= 8) {
    uint64_t a, e;
    std::memcpy(&a, s, 8);
    std::memcpy(&e, s + n - 8, 8);
    std::memcpy(d, &a, 8);
    std::memcpy(d + n - 8, &e, 8);
  } else if (n >= 4) {
    uint32_t a, e;
    std::memcpy(&a, s, 4);
    std::memcpy(&e, s + n - 4, 4);
    std::memcpy(d, &a, 4);
    std::memcpy(d + n - 4, &e, 4);
  } else if (n >= 2) {
    uint16_t a, e;
    std::memcpy(&a, s, 2);
    std::memcpy(&e, s + n - 2, 2);
    std::memcpy(d, &a, 2);
    std::memcpy(d + n - 2, &e, 2);
  } else {
    *d = *s;
  }
}

[[gnu::always_inline]] inline void CopyMedium(uint8_t* d, const uint8_t* s, uint32_t n) {
  const B16 a = L16(s), b = L16(s + 16), c = L16(s + 32), e = L16(s + 48);
  const B16 f = L16(s + n - 64), g = L16(s + n - 48), h = L16(s + n - 32), i = L16(s + n - 16);
  S16(d, a);
  S16(d + 16, b);
  S16(d + 32, c);
  S16(d + 48, e);
  S16(d + n - 64, f);
  S16(d + n - 48, g);
  S16(d + n - 32, h);
  S16(d + n - 16, i);
}

[[gnu::always_inline]] inline void FillSmall(uint8_t* d, uint8_t v, uint32_t n) {
  if (n >= 16) {
    B16 x;
    std::memset(x.b, v, 16);
    S16(d, x);
    S16(d + n - 16, x);
    if (n > 32) {
      S16(d + 16, x);
      S16(d + n - 32, x);
    }
  } else {
    const uint64_t x = uint64_t(v) * 0x0101010101010101ull;
    if (n >= 8) {
      std::memcpy(d, &x, 8);
      std::memcpy(d + n - 8, &x, 8);
    } else if (n >= 4) {
      std::memcpy(d, &x, 4);
      std::memcpy(d + n - 4, &x, 4);
    } else if (n >= 2) {
      std::memcpy(d, &x, 2);
      std::memcpy(d + n - 2, &x, 2);
    } else {
      *d = v;
    }
  }
}

[[gnu::always_inline]] inline bool Straight(uint32_t a, uint32_t n) {
  if (uint64_t(a) + n > 0x100000000ull) return false;
  return ::banjo::hot::PhysOff(a) == ::banjo::hot::PhysOff(a + n - 1u);
}

[[gnu::always_inline]] inline uint8_t Load8(uint8_t* base, uint32_t a) { return *::banjo::hot::Raw(base, a); }
[[gnu::always_inline]] inline uint32_t Load32(uint8_t* base, uint32_t a) {
  uint32_t v;
  std::memcpy(&v, ::banjo::hot::Raw(base, a), 4);
  return __builtin_bswap32(v);
}
[[gnu::always_inline]] inline void Store32(uint8_t* base, uint32_t a, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(::banjo::hot::Raw(base, a), &v, 4);
}
[[gnu::always_inline]] inline void Store64(uint8_t* base, uint32_t a, uint64_t v) {
  v = __builtin_bswap64(v);
  std::memcpy(::banjo::hot::Raw(base, a), &v, 8);
}

[[gnu::always_inline]] inline bool SingleTiny(double d) {
  const uint64_t a = std::bit_cast<uint64_t>(d) & 0x7FFFFFFFFFFFFFFFull;
  return a - 1u < 0x3810000000000000ull - 1u;
}
#if defined(__aarch64__)
#define SASRT_HAND_FP_BARRIER(x) __asm__ __volatile__("" : "+w"(x))
#elif defined(__x86_64__) || defined(_M_X64)
#define SASRT_HAND_FP_BARRIER(x) __asm__ __volatile__("" : "+x"(x))
#else
#define SASRT_HAND_FP_BARRIER(x) ((void)0)
#endif
[[gnu::noinline, gnu::cold]] inline double SqrtsOff(double a) noexcept {
  using P = rex::platform::FPSCRPlatform;
  const auto saved = P::getcsr();
  P::setcsr(decltype(saved)(saved & ~decltype(saved)(P::FlushMask)));
  SASRT_HAND_FP_BARRIER(a);
  double r = REX_FSQRTS(a);
  SASRT_HAND_FP_BARRIER(r);
  P::setcsr(saved);
  return r;
}
[[gnu::noinline, gnu::cold]] inline double FaddsOff(double a, double b) noexcept {
  using P = rex::platform::FPSCRPlatform;
  const auto saved = P::getcsr();
  P::setcsr(decltype(saved)(saved & ~decltype(saved)(P::FlushMask)));
  SASRT_HAND_FP_BARRIER(a);
  SASRT_HAND_FP_BARRIER(b);
  double r = REX_FADDS(a, b);
  SASRT_HAND_FP_BARRIER(r);
  P::setcsr(saved);
  return r;
}
#undef SASRT_HAND_FP_BARRIER
[[gnu::always_inline]] inline double Sqrts(double a) {
  if (SingleTiny(a)) [[unlikely]] return SqrtsOff(a);
  return REX_FSQRTS(a);
}
[[gnu::always_inline]] inline double Fadds(double a, double b) {
  if (SingleTiny(a) || SingleTiny(b)) [[unlikely]] return FaddsOff(a, b);
  const float fa = float(a), fb = float(b);
  const float r = fa + fb;
  if ((std::bit_cast<uint32_t>(r) & 0x7FFFFFFFu) <= 0x00800000u && !(fa == -fb)) [[unlikely]] return FaddsOff(a, b);
  return double(r);
}

template <class S>
[[gnu::always_inline]] inline bool StoreWordsOfVector(uint8_t* base, S& s, uint32_t e0, const PPCVRegister& v) {
  if (!s.Note(e0, 16u)) return false;
  simde__m128i h = simde_mm_load_si128((const simde__m128i*)v.u8);
  switch ((e0 >> 2) & 3u) {
    case 1:
      h = simde_mm_shuffle_epi32(h, 0x93);
      break;
    case 2:
      h = simde_mm_shuffle_epi32(h, 0x4E);
      break;
    case 3:
      h = simde_mm_shuffle_epi32(h, 0x39);
      break;
    default:
      break;
  }
  simde_mm_storeu_si128((simde__m128i*)REX_RAW_ADDR(e0), REX_BSWAP128(h));
  REX_CARD(e0);
  REX_CARD(e0 + 4u);
  REX_CARD(e0 + 8u);
  REX_CARD(e0 + 12u);
  return true;
}

}

namespace n_82C92CC8 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(k_sasrt_hand_cookie_check)) [[unlikely]] return false;
  return ctx.r3.u32 == detail::Load32(base, 0x8316E980u);
}

}

namespace n_82872180 {

[[gnu::always_inline]] inline bool Tiny(uint32_t b) {
  return (b & 0x7F800000u) <= 0x00800000u && (b & 0x7FFFFFFFu) != 0u;
}
[[gnu::always_inline]] inline bool Denormal(uint32_t b) { return (b & 0x7F800000u) == 0u && (b & 0x007FFFFFu) != 0u; }

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(k_sasrt_hand_water_table)) [[unlikely]] return false;
  constexpr uint32_t kTable = 0x831C8DD0u, kFlag = 0x831C95D0u, kScale = 0x820C6308u, kCookie = 0x8316E980u;
  if (detail::Load8(base, kFlag) != 0) return false;
  if ((detail::Load32(base, kTable) & 0x7FFFFFFFu) == 0) return false;
  PPCRegister r1n = ctx.r1;
  r1n.u32 = ctx.r1.u32 - 176u;
  const uint32_t fr = r1n.u32;
  const uint32_t out_a = ctx.r3.u32 & ~0xFu, out_b = ctx.r4.u32 & ~0xFu, in = ctx.r5.u32 & ~0xFu;
  auto overlaps = [](uint32_t a, uint32_t lo, uint32_t hi) { return a + 16u > lo && a < hi; };
  if (overlaps(out_a, fr, fr + 176u) || overlaps(out_b, fr, fr + 176u) || overlaps(out_a, kTable, kTable + 0x800u))
    [[unlikely]] return false;
  PPCVRegister v63, v62, v61, v60;
  simde_mm_store_si128((simde__m128i*)v63.u8, REX_BSWAP128(simde_mm_load_si128((simde__m128i*)REX_RAW_ADDR(in))));
  {
    const uint32_t t = kScale;
    simde_mm_store_si128((simde__m128i*)v62.u8, REX_SHUFFLE_TABLE(simde_mm_load_si128((simde__m128i*)REX_RAW_ADDR(t & ~0xF)), &VectorMaskL[(t & 0xF) * 16]));
  }
  simde_mm_store_si128((simde__m128i*)v61.u32, simde_mm_shuffle_epi32(simde_mm_load_si128((simde__m128i*)v62.u32), 0xFF));
  if (Denormal(v61.u32[0]) || Denormal(v63.u32[0]) || Denormal(v63.u32[1]) || Denormal(v63.u32[2]) ||
      Denormal(v63.u32[3])) [[unlikely]]
    return false;
  simde_mm_store_ps(v60.f32, simde_mm_mul_ps(simde_mm_load_ps(v63.f32), simde_mm_load_ps(v61.f32)));
  if (Tiny(v60.u32[0]) || Tiny(v60.u32[1]) || Tiny(v60.u32[2]) || Tiny(v60.u32[3])) [[unlikely]] return false;

  const uint32_t e0 = v60.u32[3], e1 = v60.u32[2], e2 = v60.u32[1], e3 = v60.u32[0];
  PPCRegister f7, f8, f9, f10, f11, f12;
  f8.f64 = rex::ppc::SingleToDoublePure(e1);
  f12.f64 = rex::ppc::SingleToDoublePure(e2);
  f9.s64 = rex::ppc::fctiwz(rex::ppc::SingleToDoublePure(e0));
  f10.s64 = rex::ppc::fctiwz(rex::ppc::SingleToDoublePure(e3));
  f11.s64 = rex::ppc::fctiwz(f12.f64);
  f7.s64 = rex::ppc::fctiwz(f8.f64);
  const uint32_t i0 = (uint32_t(f9.u64) << 3) & 0x7F8u, i1 = (uint32_t(f7.u64) << 3) & 0x7F8u;
  const uint32_t i2 = (uint32_t(f11.u64) << 3) & 0x7F8u, i3 = (uint32_t(f10.u64) << 3) & 0x7F8u;
  const uint32_t a0 = detail::Load32(base, kTable + 4u + i0), a1 = detail::Load32(base, kTable + 4u + i1);
  const uint32_t a2 = detail::Load32(base, kTable + 4u + i2), a3 = detail::Load32(base, kTable + 4u + i3);
  const uint32_t b0 = detail::Load32(base, kTable + i0), b1 = detail::Load32(base, kTable + i1);
  const uint32_t b2 = detail::Load32(base, kTable + i2), b3 = detail::Load32(base, kTable + i3);
  const uint32_t cookie = detail::Load32(base, kCookie);

  if (!s.Note(fr, 4)) [[unlikely]] return true;
  detail::Store32(base, fr, ctx.r1.u32);
  if (!s.Note(fr + 128u, 4)) [[unlikely]] return true;
  detail::Store32(base, fr + 128u, cookie);
  if (!s.Note(fr + 80u, 24)) [[unlikely]] return true;
  detail::Store64(base, fr + 80u, f7.u64);
  detail::Store64(base, fr + 88u, f10.u64);
  detail::Store64(base, fr + 96u, f11.u64);
  const uint32_t qa0 = rex::ppc::QuietSingleBits(a0), qa1 = rex::ppc::QuietSingleBits(a1);
  const uint32_t qa2 = rex::ppc::QuietSingleBits(a2), qa3 = rex::ppc::QuietSingleBits(a3);
  const uint32_t qb0 = rex::ppc::QuietSingleBits(b0), qb1 = rex::ppc::QuietSingleBits(b1);
  const uint32_t qb2 = rex::ppc::QuietSingleBits(b2), qb3 = rex::ppc::QuietSingleBits(b3);
  if (!s.Note(fr + 112u, 16)) [[unlikely]] return true;
  REX_CARD(fr + 112u);
  detail::Store32(base, fr + 112u, qb0);
  detail::Store32(base, fr + 116u, qb1);
  detail::Store32(base, fr + 120u, qb2);
  detail::Store32(base, fr + 124u, qb3);
  if (!s.Note(out_a, 16)) [[unlikely]] return true;
  REX_CARD(out_a);
  detail::Store32(base, out_a, qa0);
  detail::Store32(base, out_a + 4u, qa1);
  detail::Store32(base, out_a + 8u, qa2);
  detail::Store32(base, out_a + 12u, qa3);
  if (!s.Note(out_b, 16)) [[unlikely]] return true;
  REX_CARD(out_b);
  detail::Store32(base, out_b, qb0);
  detail::Store32(base, out_b + 4u, qb1);
  detail::Store32(base, out_b + 8u, qb2);
  detail::Store32(base, out_b + 12u, qb3);

  PPCRegister t5;
  t5.s64 = int64_t(-2095251456) + -29232 + 4;
  ctx.r3.u64 = cookie;
  ctx.r4.s64 = r1n.s64 + 112;
  ctx.r5 = t5;
  ctx.r6 = t5;
  ctx.r7 = t5;
  ctx.r8 = t5;
  ctx.r9.u64 = i0;
  ctx.r10.u64 = i3;
  ctx.f1.f64 = rex::ppc::SingleToDoublePure(b1);
  ctx.f2.f64 = rex::ppc::SingleToDoublePure(b0);
  ctx.f3.f64 = rex::ppc::SingleToDoublePure(a3);
  ctx.f4.f64 = rex::ppc::SingleToDoublePure(a2);
  ctx.f5.f64 = rex::ppc::SingleToDoublePure(a1);
  ctx.f6.f64 = rex::ppc::SingleToDoublePure(a0);
  ctx.f7 = f7;
  ctx.f8 = f8;
  ctx.f9 = f9;
  ctx.f10 = f10;
  ctx.f11 = f11;
  ctx.f12 = f12;
  ctx.f13.f64 = rex::ppc::SingleToDoublePure(b3);
  ctx.v63 = v63;
  ctx.v62 = v62;
  ctx.v61 = v61;
  ctx.v60 = v60;
  ctx.v59.u32[3] = qa0;
  ctx.v59.u32[2] = qa1;
  ctx.v59.u32[1] = qa2;
  ctx.v59.u32[0] = qa3;
  ctx.v58.u32[3] = qb0;
  ctx.v58.u32[2] = qb1;
  ctx.v58.u32[1] = qb2;
  ctx.v58.u32[0] = qb3;
  ctx.fpscr.enableFlushMode();
  if (detail::Load32(base, kCookie) != cookie) [[unlikely]] {
    if (s.Open()) return true;
    ctx.r1 = r1n;
    __imp__sub_82C92CC8(ctx, base);
    ctx.r1.s64 = ctx.r1.s64 + 176;
    return true;
  }
  ctx.r1.s64 = r1n.s64 + 176;
  return true;
}

}

}
