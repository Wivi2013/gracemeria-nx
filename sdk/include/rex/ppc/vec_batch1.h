#pragma once

#include <cstdint>
#include <cstring>

#include <simde/x86/sse2.h>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace rex::ppc {

inline simde__m128 VcfsxRef(simde__m128i x, int n) {
  return simde_mm_mul_ps(simde_mm_cvtepi32_ps(x), simde_mm_castsi128_ps(simde_mm_set1_epi32(int((127u - unsigned(n)) << 23))));
}
inline simde__m128 VcfuxRef(simde__m128i x, int n) {
#if defined(__aarch64__)
  const simde__m128 c = simde__m128_from_neon_f32(vcvtq_f32_u32(simde__m128i_to_neon_u32(x)));
#else
  alignas(16) uint32_t u[4];
  alignas(16) float f[4];
  simde_mm_store_si128(reinterpret_cast<simde__m128i*>(u), x);
  for (int k = 0; k < 4; ++k) f[k] = float(u[k]);
  const simde__m128 c = simde_mm_load_ps(f);
#endif
  return simde_mm_mul_ps(c, simde_mm_castsi128_ps(simde_mm_set1_epi32(int((127u - unsigned(n)) << 23))));
}
template <int N>
inline simde__m128 VcfsxN(simde__m128i x) {
  static_assert(N >= 1 && N <= 31, "vcfsx scale");
#if defined(__aarch64__) && !defined(REX_VEC_CVT_FIXED_OFF)
  return simde__m128_from_neon_f32(vcvtq_n_f32_s32(simde__m128i_to_neon_i32(x), N));
#else
  return VcfsxRef(x, N);
#endif
}
template <int N>
inline simde__m128 VcfuxN(simde__m128i x) {
  static_assert(N >= 1 && N <= 31, "vcfux scale");
#if defined(__aarch64__) && !defined(REX_VEC_CVT_FIXED_OFF)
  return simde__m128_from_neon_f32(vcvtq_n_f32_u32(simde__m128i_to_neon_u32(x), N));
#else
  return VcfuxRef(x, N);
#endif
}

inline simde__m128i VecSrwRef(simde__m128i a, simde__m128i b) {
  alignas(16) uint32_t x[4], y[4];
  simde_mm_store_si128(reinterpret_cast<simde__m128i*>(x), a);
  simde_mm_store_si128(reinterpret_cast<simde__m128i*>(y), b);
  for (int k = 0; k < 4; ++k) x[k] = x[k] >> (y[k] & 0x1F);
  return simde_mm_load_si128(reinterpret_cast<const simde__m128i*>(x));
}
inline simde__m128i VecSrawRef(simde__m128i a, simde__m128i b) {
  alignas(16) int32_t x[4];
  alignas(16) uint32_t y[4];
  simde_mm_store_si128(reinterpret_cast<simde__m128i*>(x), a);
  simde_mm_store_si128(reinterpret_cast<simde__m128i*>(y), b);
  for (int k = 0; k < 4; ++k) x[k] = x[k] >> (y[k] & 0x1F);
  return simde_mm_load_si128(reinterpret_cast<const simde__m128i*>(x));
}
inline simde__m128i VecSrw(simde__m128i a, simde__m128i b) {
#if defined(__aarch64__) && !defined(REX_VEC_SHIFT_SCALAR)
  const int32x4_t n = vnegq_s32(vreinterpretq_s32_u32(vandq_u32(simde__m128i_to_neon_u32(b), vdupq_n_u32(31))));
  return simde__m128i_from_neon_u32(vshlq_u32(simde__m128i_to_neon_u32(a), n));
#else
  return VecSrwRef(a, b);
#endif
}
inline simde__m128i VecSraw(simde__m128i a, simde__m128i b) {
#if defined(__aarch64__) && !defined(REX_VEC_SHIFT_SCALAR)
  const int32x4_t n = vnegq_s32(vreinterpretq_s32_u32(vandq_u32(simde__m128i_to_neon_u32(b), vdupq_n_u32(31))));
  return simde__m128i_from_neon_i32(vshlq_s32(simde__m128i_to_neon_i32(a), n));
#else
  return VecSrawRef(a, b);
#endif
}
inline simde__m128i VecSllv31(simde__m128i a, simde__m128i n) {
#if defined(__aarch64__) && !defined(REX_VEC_SHIFT_SCALAR)
  return simde__m128i_from_neon_u32(vshlq_u32(simde__m128i_to_neon_u32(a), vreinterpretq_s32_u32(simde__m128i_to_neon_u32(n))));
#else
  return simde_mm_sllv_epi32(a, n);
#endif
}

#if defined(__aarch64__) && !defined(REX_DCBZ_MEMSET)
namespace detail {
inline bool ReadZva64Ok() {
  uint64_t dczid;
  __asm__ volatile("mrs %0, dczid_el0" : "=r"(dczid));
  return (dczid & 0x1F) == 4;
}
inline const bool g_zva64_ok = ReadZva64Ok();
}
inline bool Zva64Ok() { return detail::g_zva64_ok; }
#endif
inline void Dcbz128(void* p) {
#if defined(__aarch64__) && !defined(REX_DCBZ_MEMSET)
  if (__builtin_expect(Zva64Ok(), 1)) {
    char* const c = static_cast<char*>(p);
    __asm__("dc zva, %1" : "=m"(*reinterpret_cast<char(*)[64]>(c)) : "r"(c));
    __asm__("dc zva, %1" : "=m"(*reinterpret_cast<char(*)[64]>(c + 64)) : "r"(c + 64));
    return;
  }
#endif
  std::memset(p, 0, 128);
}

}
