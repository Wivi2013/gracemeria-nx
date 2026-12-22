#pragma once

#include <cstdint>
#include <cstring>

#include <simde/x86/sse2.h>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace blur_gather {

[[gnu::always_inline]] inline bool PairOk(uint32_t ea) {
  return (ea & 3u) == 0 && ea <= 0xFFFFFFF8u && ea != 0xDFFFFFFCu;
}

[[gnu::always_inline]] inline uint32_t Be32(const uint8_t* p) {
  uint32_t w;
  std::memcpy(&w, p, 4);
  return __builtin_bswap32(w);
}
[[gnu::always_inline]] inline uint32_t Be32(const uint8_t* q, uint32_t o) { return Be32(q + o); }

[[gnu::always_inline]] inline void Pairs4Ref(const uint8_t* p0, const uint8_t* p1, const uint8_t* p2,
                                             const uint8_t* p3, simde__m128& lo, simde__m128& hi) {
  lo = simde_mm_castsi128_ps(simde_mm_set_epi32(int(Be32(p0)), int(Be32(p1)), int(Be32(p2)), int(Be32(p3))));
  hi = simde_mm_castsi128_ps(
      simde_mm_set_epi32(int(Be32(p0 + 4)), int(Be32(p1 + 4)), int(Be32(p2 + 4)), int(Be32(p3 + 4))));
}

[[gnu::always_inline]] inline void Pairs4(const uint8_t* p0, const uint8_t* p1, const uint8_t* p2, const uint8_t* p3,
                                          simde__m128& lo, simde__m128& hi) {
#if defined(__aarch64__) && !defined(BLUR_GATHER_SCALAR)
  const uint8x16_t x = vcombine_u8(vld1_u8(p3), vld1_u8(p2));
  const uint8x16_t y = vcombine_u8(vld1_u8(p1), vld1_u8(p0));
  const uint32x4_t xs = vreinterpretq_u32_u8(vrev32q_u8(x)), ys = vreinterpretq_u32_u8(vrev32q_u8(y));
  lo = simde__m128_from_neon_f32(vreinterpretq_f32_u32(vuzp1q_u32(xs, ys)));
  hi = simde__m128_from_neon_f32(vreinterpretq_f32_u32(vuzp2q_u32(xs, ys)));
#else
  Pairs4Ref(p0, p1, p2, p3, lo, hi);
#endif
}

}
