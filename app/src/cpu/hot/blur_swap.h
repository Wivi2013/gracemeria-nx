#pragma once

#include <simde/x86/sse2.h>
#include <simde/x86/ssse3.h>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace blur_swap {

[[gnu::always_inline]] inline simde__m128i Rev32(simde__m128i v) {
#if defined(__aarch64__) && !defined(BLUR_SWAP_PORTABLE)
  return simde__m128i_from_neon_u8(vrev32q_u8(simde__m128i_to_neon_u8(v)));
#else
  return simde_mm_shuffle_epi8(v, simde_mm_set_epi8(12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3));
#endif
}

[[gnu::always_inline]] inline simde__m128 LaneRev(simde__m128 v) {
#if defined(__aarch64__) && !defined(BLUR_SWAP_PORTABLE)
  const float32x4_t r = vrev64q_f32(simde__m128_to_neon_f32(v));
  return simde__m128_from_neon_f32(vextq_f32(r, r, 2));
#else
  return simde_mm_shuffle_ps(v, v, SIMDE_MM_SHUFFLE(0, 1, 2, 3));
#endif
}

[[gnu::always_inline]] inline simde__m128 LoadWords(const uint8_t* p) {
  return simde_mm_castsi128_ps(Rev32(simde_mm_load_si128(reinterpret_cast<const simde__m128i*>(p))));
}
[[gnu::always_inline]] inline void StoreWords(uint8_t* p, simde__m128 v) {
  simde_mm_store_si128(reinterpret_cast<simde__m128i*>(p), Rev32(simde_mm_castps_si128(v)));
}

}
