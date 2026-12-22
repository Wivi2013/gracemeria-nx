#pragma once

#include <cstdint>
#include <cstring>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace rex::ppc {

[[gnu::always_inline]] inline uint32_t VecLaneU32(const uint32_t* u32, uint32_t i) noexcept {
#if defined(__aarch64__)
  const uint64x2_t q = vreinterpretq_u64_u32(vld1q_u32(u32));
  const uint64_t lo = vgetq_lane_u64(q, 0), hi = vgetq_lane_u64(q, 1);
#else
  uint64_t lo, hi;
  std::memcpy(&lo, u32, 8);
  std::memcpy(&hi, u32 + 2, 8);
#endif
  const uint64_t d = (i & 2u) ? hi : lo;
  return uint32_t(d >> ((i & 1u) * 32u));
}

[[gnu::always_inline]] inline uint16_t VecLaneU16(const uint16_t* u16, uint32_t i) noexcept {
#if defined(__aarch64__)
  const uint64x2_t q = vreinterpretq_u64_u16(vld1q_u16(u16));
  const uint64_t lo = vgetq_lane_u64(q, 0), hi = vgetq_lane_u64(q, 1);
#else
  uint64_t lo, hi;
  std::memcpy(&lo, u16, 8);
  std::memcpy(&hi, u16 + 4, 8);
#endif
  const uint64_t d = (i & 4u) ? hi : lo;
  return uint16_t(d >> ((i & 3u) * 16u));
}

}
