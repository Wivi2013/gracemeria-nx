#pragma once

#include <cstdint>
#include <cstring>

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#endif

namespace rex::ppc {

[[gnu::always_inline]] inline void FloatToBigEndian(void* p, float f) noexcept {
#if (defined(__aarch64__) || defined(_M_ARM64)) && defined(__GNUC__) && !defined(REX_FLOAT_BE_LANE_FORM)
  if (__builtin_constant_p(f)) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    u = __builtin_bswap32(u);
    std::memcpy(p, &u, 4);
    return;
  }
  float swapped;
  asm("rev32 %0.8b, %1.8b" : "=w"(swapped) : "w"(f));
  std::memcpy(p, &swapped, 4);
#elif defined(__aarch64__) || defined(_M_ARM64)
  const float32x2_t v = vset_lane_f32(f, vdup_n_f32(0.0f), 0);
  const float s = vget_lane_f32(vreinterpret_f32_u8(vrev32_u8(vreinterpret_u8_f32(v))), 0);
  std::memcpy(p, &s, 4);
#else
  uint32_t u;
  std::memcpy(&u, &f, 4);
  u = __builtin_bswap32(u);
  std::memcpy(p, &u, 4);
#endif
}

[[gnu::always_inline]] inline float FloatFromBigEndian(const void* p) noexcept {
#if defined(__aarch64__) || defined(_M_ARM64)
  float f;
  std::memcpy(&f, p, 4);
  const float32x2_t v = vset_lane_f32(f, vdup_n_f32(0.0f), 0);
  return vget_lane_f32(vreinterpret_f32_u8(vrev32_u8(vreinterpret_u8_f32(v))), 0);
#else
  uint32_t u;
  std::memcpy(&u, p, 4);
  u = __builtin_bswap32(u);
  float f;
  std::memcpy(&f, &u, 4);
  return f;
#endif
}

[[gnu::always_inline]] inline double DoubleFromBigEndian(const void* p) noexcept {
#if defined(__aarch64__) || defined(_M_ARM64)
  double d;
  std::memcpy(&d, p, 8);
  return vget_lane_f64(vreinterpret_f64_u8(vrev64_u8(vreinterpret_u8_f64(vdup_n_f64(d)))), 0);
#else
  uint64_t u;
  std::memcpy(&u, p, 8);
  u = __builtin_bswap64(u);
  double d;
  std::memcpy(&d, &u, 8);
  return d;
#endif
}

[[gnu::always_inline]] inline void DoubleToBigEndian(void* p, double v) noexcept {
#if defined(__aarch64__) || defined(_M_ARM64)
  const double s = vget_lane_f64(vreinterpret_f64_u8(vrev64_u8(vreinterpret_u8_f64(vdup_n_f64(v)))), 0);
  std::memcpy(p, &s, 8);
#else
  uint64_t u;
  std::memcpy(&u, &v, 8);
  u = __builtin_bswap64(u);
  std::memcpy(p, &u, 8);
#endif
}

}
