#pragma once

#include <cstdint>
#include <cstring>

#include <simde/x86/sse4.1.h>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace rex::ppc {

[[gnu::always_inline]] inline const uint8_t* VecHost(const uint8_t* base, uint32_t ea) {
#if defined(_WIN32)
  return base + ea + (ea >= 0xE0000000u ? 0x1000u : 0u);
#else
  return base + ea;
#endif
}

[[gnu::always_inline]] inline simde__m128i LoadBlockUnaligned(const uint8_t* base, uint32_t ea) {
#if defined(_WIN32)
  if (((ea ^ (ea + 15u)) >> 29) != 0) [[unlikely]] {
    uint8_t b[16];
    for (uint32_t k = 0; k < 16; ++k) b[k] = *VecHost(base, ea + k);
    return simde_mm_loadu_si128(reinterpret_cast<const simde__m128i*>(b));
  }
#endif
  return simde_mm_loadu_si128(reinterpret_cast<const simde__m128i*>(VecHost(base, ea)));
}

[[gnu::always_inline]] inline simde__m128i LoadWordSplat(const uint8_t* base, uint32_t ea) {
  if ((ea & 15u) <= 12u) [[likely]] {
#if defined(__aarch64__)
    return simde__m128i_from_neon_u8(
        vrev32q_u8(vreinterpretq_u8_u32(vld1q_dup_u32(reinterpret_cast<const uint32_t*>(VecHost(base, ea))))));
#else
    uint32_t w;
    std::memcpy(&w, VecHost(base, ea), 4);
    return simde_mm_set1_epi32(static_cast<int32_t>(__builtin_bswap32(w)));
#endif
  }
  uint32_t w;
  std::memcpy(&w, VecHost(base, (ea & ~15u) + 12u), 4);
  return simde_mm_set1_epi32(static_cast<int32_t>(__builtin_bswap32(w) << (8u * ((ea & 15u) - 12u))));
}

}
