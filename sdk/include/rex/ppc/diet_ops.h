#pragma once

#include <bit>
#include <cstdint>

#include <rex/platform/fpscr.h>

#include <simde/x86/sse2.h>

#if defined(REX_DIET_CENSUS_ON) && !defined(__SWITCH__)
extern "C" volatile unsigned long long g_rex_diet_census[6];
#define REX_DIET_CENSUS(k) (g_rex_diet_census[k] = g_rex_diet_census[k] + 1)
#else
#define REX_DIET_CENSUS(k) ((void)0)
#endif
#if defined(REX_DIET_CENSUS_ON) && !defined(__SWITCH__)
extern "C" volatile unsigned long long g_rex_nx_census[64];
#define REX_NX_CENSUS(k) (g_rex_nx_census[k] = g_rex_nx_census[k] + 1)
#define REX_NX_CENSUS_IF(c, k) ((c) ? (void)REX_NX_CENSUS(k) : (void)0)
#define REX_NX_CENSUS_ON 1
inline void RexLooseDiffCensus(double exact, double loose) {
  const float e = float(exact), l = float(loose);
  uint32_t eb, lb;
  __builtin_memcpy(&eb, &e, 4);
  __builtin_memcpy(&lb, &l, 4);
  if (eb == lb) return;
  const bool e_fin = __builtin_isfinite(e), l_fin = __builtin_isfinite(l);
  if (e != e && l != l) return;
  if (e_fin && !l_fin) { REX_NX_CENSUS(46); return; }
  if (!e_fin && l_fin) { REX_NX_CENSUS(47); return; }
  auto key = [](uint32_t v) { return (v & 0x80000000u) ? 0x80000000u - (v & 0x7FFFFFFFu) : 0x80000000u + v; };
  const uint32_t x = key(eb), y = key(lb);
  REX_NX_CENSUS((x > y ? x - y : y - x) <= 1 ? 44 : 45);
}
#else
#define REX_NX_CENSUS(k) ((void)0)
#define REX_NX_CENSUS_IF(c, k) ((void)0)
#endif
#if defined(REX_NX_NO_TRAPS)
#define REX_NX_TRAPS_ON 0
#else
#define REX_NX_TRAPS_ON 1
#endif
#if defined(REX_DIET_CENSUS_ON) && !defined(__SWITCH__) && (defined(__clang__) || defined(__GNUC__))
#include <rex/sys_counters.h>
#define REX_DIET_SLOW_SITE() ::rex::syscount::CensusDenormalSite(reinterpret_cast<uint64_t>(__builtin_return_address(0)))
#else
#define REX_DIET_SLOW_SITE() ((void)0)
#endif

#if defined(REX_FPCR_ONE_MODE)
#define REX_ONE_MODE_PLAIN(...) return __VA_ARGS__
#else
#define REX_ONE_MODE_PLAIN(...) ((void)0)
#endif

#ifndef REX_NO_FORCED_HELPERS
#define REX_SMALL_HELPER [[gnu::always_inline]] inline
#else
#define REX_SMALL_HELPER inline
#endif

namespace rex::ppc {

REX_SMALL_HELPER int64_t fctiwz(double v) noexcept {
  REX_NX_CENSUS_IF(__builtin_isnan(v), 1);
#if defined(__aarch64__)
  int32_t r;
  asm("fcvtzs %w0, %d1" : "=r"(r) : "w"(v));
#if defined(REX_NX_FCTI_NO_NAN)
  return int64_t(r);
#endif
  return __builtin_isnan(v) ? int64_t(0x80000000U) : int64_t(r);
#else
  if (__builtin_isnan(v))
    return int64_t(0x80000000U);
  if (v >= 2147483647.0)
    return INT32_MAX;
  return (v > -2147483648.0) ? int64_t(int32_t(v)) : int64_t(INT32_MIN);
#endif
}

inline int64_t fctidz(double v) noexcept {
  REX_NX_CENSUS_IF(__builtin_isnan(v), 1);
#if defined(__aarch64__)
  int64_t r;
  asm("fcvtzs %x0, %d1" : "=r"(r) : "w"(v));
#if defined(REX_NX_FCTI_NO_NAN)
  return r;
#endif
  return __builtin_isnan(v) ? INT64_MIN : r;
#else
  if (__builtin_isnan(v))
    return INT64_MIN;
  if (v >= 9223372036854775808.0)
    return INT64_MAX;
  return (v >= -9223372036854775808.0) ? int64_t(v) : INT64_MIN;
#endif
}

REX_SMALL_HELPER int64_t fctid(double v) noexcept {
  REX_NX_CENSUS_IF(__builtin_isnan(v), 1);
#if !(defined(REX_NX_FCTI_NO_NAN) && defined(__aarch64__))
  if (__builtin_isnan(v)) [[unlikely]]
    return INT64_MIN;
#endif
#if defined(__aarch64__)
  double integral;
  asm("frinti %d0, %d1" : "=w"(integral) : "w"(v));
  int64_t r;
  asm("fcvtzs %x0, %d1" : "=r"(r) : "w"(integral));
  return r;
#else
  if (v >= 9223372036854775808.0)
    return INT64_MAX;
  return simde_mm_cvtsd_si64(simde_mm_set_sd(v));
#endif
}

inline int64_t fctiw(double v) noexcept {
  REX_NX_CENSUS_IF(__builtin_isnan(v), 1);
#if !(defined(REX_NX_FCTI_NO_NAN) && defined(__aarch64__))
  if (__builtin_isnan(v)) [[unlikely]]
    return int64_t(0x80000000U);
#endif
#if defined(__aarch64__)
  double integral;
  asm("frinti %d0, %d1" : "=w"(integral) : "w"(v));
  int32_t r;
  asm("fcvtzs %w0, %d1" : "=r"(r) : "w"(integral));
  return int64_t(r);
#else
  if (v >= 2147483647.0)
    return INT32_MAX;
  return int64_t(simde_mm_cvtsd_si32(simde_mm_set_sd(v)));
#endif
}

REX_SMALL_HELPER uint32_t divwu(uint32_t n, uint32_t d) noexcept {
  REX_NX_CENSUS_IF(d == 0, 4);
#if defined(__aarch64__)
  if (!__builtin_constant_p(d)) {
    uint32_t q;
    asm("udiv %w0, %w1, %w2" : "=r"(q) : "r"(n), "r"(d));
    return q;
  }
#endif
  return d ? n / d : 0;
}
REX_SMALL_HELPER uint64_t divdu(uint64_t n, uint64_t d) noexcept {
  REX_NX_CENSUS_IF(d == 0, 4);
#if defined(__aarch64__)
  if (!__builtin_constant_p(d)) {
    uint64_t q;
    asm("udiv %x0, %x1, %x2" : "=r"(q) : "r"(n), "r"(d));
    return q;
  }
#endif
  return d ? n / d : 0;
}
REX_SMALL_HELPER uint32_t divw(int32_t n, int32_t d) noexcept {
  REX_NX_CENSUS_IF(d == 0, 2);
  REX_NX_CENSUS_IF(n == INT32_MIN && d == -1, 3);
#if defined(__aarch64__)
  if (!__builtin_constant_p(d)) {
    int32_t q;
    asm("sdiv %w0, %w1, %w2" : "=r"(q) : "r"(n), "r"(d));
#if defined(REX_NX_DIV_NO_CHECK)
    return uint32_t(q);
#endif
    return uint32_t((n == INT32_MIN && d == -1) ? 0 : q);
  }
#endif
  return uint32_t((d && !(n == INT32_MIN && d == -1)) ? n / d : 0);
}
REX_SMALL_HELPER int64_t divd(int64_t n, int64_t d) noexcept {
  REX_NX_CENSUS_IF(d == 0, 2);
  REX_NX_CENSUS_IF(n == INT64_MIN && d == -1, 3);
#if defined(__aarch64__)
  if (!__builtin_constant_p(d)) {
    int64_t q;
    asm("sdiv %x0, %x1, %x2" : "=r"(q) : "r"(n), "r"(d));
#if defined(REX_NX_DIV_NO_CHECK)
    return q;
#endif
    return (n == INT64_MIN && d == -1) ? 0 : q;
  }
#endif
  return (d && !(n == INT64_MIN && d == -1)) ? n / d : 0;
}

REX_SMALL_HELPER double SingleToDoublePure(uint32_t bits) noexcept {
  REX_DIET_CENSUS(4);
#if defined(REX_SSASR_PURE_FLUSH) && defined(REX_FPCR_ONE_MODE)
  REX_NX_CENSUS_IF((bits & 0x7F800000u) == 0 && (bits & 0x007FFFFFu) != 0, 40);
  return double(std::bit_cast<float>(bits));
#endif
  const uint32_t fraction = bits & 0x007FFFFFu;
#if defined(REX_FPCR_ONE_MODE) && defined(__aarch64__) && !defined(REX_PURE_LFS_INTEGER)
  const double converted = double(std::bit_cast<float>(bits));
  if (converted != 0.0) [[likely]] return converted;
#endif
  if ((bits & 0x7F800000u) == 0 && fraction != 0) [[unlikely]] {
    REX_NX_CENSUS(40);
    const int shift = __builtin_clz(fraction) - 8;
    const uint64_t exponent = uint64_t(1023 - 126 - shift);
    const uint64_t mantissa = uint64_t((fraction << shift) & 0x007FFFFFu) << 29;
    return std::bit_cast<double>((uint64_t(bits >> 31) << 63) | (exponent << 52) | mantissa);
  }
  return double(std::bit_cast<float>(bits));
}

REX_SMALL_HELPER double SingleToDoublePureF(float single) noexcept {
#if defined(REX_FPCR_ONE_MODE) && defined(__aarch64__)
  const double converted = double(single);
  if (converted != 0.0) [[likely]] return converted;
#endif
  return SingleToDoublePure(std::bit_cast<uint32_t>(single));
}

REX_SMALL_HELPER uint32_t QuietSingleBits(uint32_t bits) noexcept {
  REX_DIET_CENSUS(5);
  REX_NX_CENSUS_IF((bits & 0x7FFFFFFFu) > 0x7F800000u && (bits & 0x00400000u) == 0, 0);
#if defined(REX_NX_SNAN_PASS)
  return bits;
#endif
  return (bits & 0x7FFFFFFFu) > 0x7F800000u ? (bits | 0x00400000u) : bits;
}

#if defined(REX_NX_CENSUS_ON)
inline void VMinMaxCensus(simde__m128 a, simde__m128 b, bool max) noexcept {
  REX_NX_CENSUS(13);
  float x[4], y[4];
  simde_mm_storeu_ps(x, a);
  simde_mm_storeu_ps(y, b);
  for (int i = 0; i < 4; ++i) {
    const bool nan = __builtin_isnan(x[i]) || __builtin_isnan(y[i]);
    const float sse = max ? (x[i] > y[i] ? x[i] : y[i]) : (x[i] < y[i] ? x[i] : y[i]);
    bool zeros = false;
    if (x[i] == 0.0f && y[i] == 0.0f) {
      const bool both_neg = __builtin_signbit(x[i]) && __builtin_signbit(y[i]);
      const bool any_neg = __builtin_signbit(x[i]) || __builtin_signbit(y[i]);
      zeros = bool(__builtin_signbit(sse)) != (max ? both_neg : any_neg);
    }
    if (nan || zeros) {
      REX_NX_CENSUS(6);
      return;
    }
  }
}
#endif

REX_SMALL_HELPER simde__m128 VMaxFp(simde__m128 a, simde__m128 b) noexcept {
#if defined(REX_NX_CENSUS_ON)
  VMinMaxCensus(a, b, true);
#endif
#if defined(REX_NX_VMINMAX_FAST) && defined(__aarch64__)
  return simde__m128_from_neon_f32(vmaxq_f32(simde__m128_to_neon_f32(a), simde__m128_to_neon_f32(b)));
#else
  return simde_mm_max_ps(a, b);
#endif
}

REX_SMALL_HELPER simde__m128 VMinFp(simde__m128 a, simde__m128 b) noexcept {
#if defined(REX_NX_CENSUS_ON)
  VMinMaxCensus(a, b, false);
#endif
#if defined(REX_NX_VMINMAX_FAST) && defined(__aarch64__)
  return simde__m128_from_neon_f32(vminq_f32(simde__m128_to_neon_f32(a), simde__m128_to_neon_f32(b)));
#else
  return simde_mm_min_ps(a, b);
#endif
}

namespace detail {
#if defined(__aarch64__) || defined(_M_ARM64)
#define REX_DIET_FP_BARRIER(x) __asm__ __volatile__("" : "+w"(x))
#elif defined(__x86_64__) || defined(_M_X64)
#define REX_DIET_FP_BARRIER(x) __asm__ __volatile__("" : "+x"(x))
#else
#define REX_DIET_FP_BARRIER(x) ((void)0)
#endif

[[gnu::noinline, gnu::cold]] inline double SingleToDoubleSlow(uint32_t bits) noexcept {
  REX_DIET_SLOW_SITE();
  using P = rex::platform::FPSCRPlatform;
  const auto saved = P::getcsr();
  P::setcsr(decltype(saved)(saved & ~decltype(saved)(P::FlushMask)));
  float f = std::bit_cast<float>(bits);
  REX_DIET_FP_BARRIER(f);
  double d = double(f);
  REX_DIET_FP_BARRIER(d);
  P::setcsr(saved);
  return d;
}

[[gnu::noinline, gnu::cold]] inline float DoubleToSingleSlow(double d) noexcept {
  REX_DIET_SLOW_SITE();
  using P = rex::platform::FPSCRPlatform;
  const auto saved = P::getcsr();
  P::setcsr(decltype(saved)(saved & ~decltype(saved)(P::FlushMask)));
  REX_DIET_FP_BARRIER(d);
  float f = float(d);
  REX_DIET_FP_BARRIER(f);
  P::setcsr(saved);
  return f;
}
#define REX_DIET_SINGLE_SLOW(NAME, EXPR)                                        \
  [[gnu::noinline, gnu::cold]] inline double NAME(double a, double b) noexcept { \
    REX_DIET_SLOW_SITE();                                                       \
    using P = rex::platform::FPSCRPlatform;                                     \
    const auto saved = P::getcsr();                                             \
    P::setcsr(decltype(saved)(saved & ~decltype(saved)(P::FlushMask)));         \
    REX_DIET_FP_BARRIER(a);                                                     \
    REX_DIET_FP_BARRIER(b);                                                     \
    double r = double(float(EXPR));                                             \
    REX_DIET_FP_BARRIER(r);                                                     \
    P::setcsr(saved);                                                           \
    return r;                                                                   \
  }
REX_DIET_SINGLE_SLOW(AddSingleSlow, a + b)
REX_DIET_SINGLE_SLOW(SubSingleSlow, a - b)
REX_DIET_SINGLE_SLOW(MulSingleSlow, a * b)
REX_DIET_SINGLE_SLOW(DivSingleSlow, a / b)
#undef REX_DIET_SINGLE_SLOW

template <typename CR>
[[gnu::noinline, gnu::cold]] inline void CompareSlow(CR& cr, double a, double b) noexcept {
  REX_DIET_SLOW_SITE();
  using P = rex::platform::FPSCRPlatform;
  const auto saved = P::getcsr();
  P::setcsr(decltype(saved)(saved & ~decltype(saved)(P::FlushMask)));
  REX_DIET_FP_BARRIER(a);
  REX_DIET_FP_BARRIER(b);
  cr.compare(a, b);
  P::setcsr(saved);
}
#undef REX_DIET_FP_BARRIER
}

inline double SingleToDoubleAnyMode(uint32_t bits) noexcept {
  REX_ONE_MODE_PLAIN(double(std::bit_cast<float>(bits)));
  REX_DIET_CENSUS(0);
  if (uint32_t((bits & 0x7FFFFFFFu) - 1u) < 0x007FFFFFu) [[unlikely]] {
    REX_DIET_CENSUS(3);
    return detail::SingleToDoubleSlow(bits);
  }
  return double(std::bit_cast<float>(bits));
}

inline float DoubleToSingleAnyMode(double d) noexcept {
  REX_ONE_MODE_PLAIN(float(d));
  REX_DIET_CENSUS(0);
  const uint64_t a = std::bit_cast<uint64_t>(d) & 0x7FFFFFFFFFFFFFFFull;
  if (a - 1u < 0x3810000000000000ull - 1u) [[unlikely]] {
    REX_DIET_CENSUS(3);
    return detail::DoubleToSingleSlow(d);
  }
  return float(d);
}

inline bool IsDenormalDouble(double d) noexcept {
  const uint64_t a = std::bit_cast<uint64_t>(d) & 0x7FFFFFFFFFFFFFFFull;
  return a - 1u < 0x000FFFFFFFFFFFFFull;
}

template <typename CR>
inline void CompareAnyMode(CR& cr, double a, double b) noexcept {
#if defined(REX_FPCR_ONE_MODE)
  cr.compare(a, b);
  return;
#endif
  REX_DIET_CENSUS(1);
  if (IsDenormalDouble(a) || IsDenormalDouble(b)) [[unlikely]] {
    REX_DIET_CENSUS(3);
    detail::CompareSlow(cr, a, b);
    return;
  }
  cr.compare(a, b);
}

inline double RoundToSingleAnyMode(double d) noexcept {
  REX_ONE_MODE_PLAIN(double(float(d)));
  REX_DIET_CENSUS(0);
  REX_DIET_CENSUS(0);
  const uint64_t a = std::bit_cast<uint64_t>(d) & 0x7FFFFFFFFFFFFFFFull;
  if (a - 1u < 0x3810000000000000ull - 1u) [[unlikely]] {
    REX_DIET_CENSUS(3);
    return SingleToDoubleAnyMode(std::bit_cast<uint32_t>(detail::DoubleToSingleSlow(d)));
  }
  return double(float(d));
}
inline double RoundToSingleAnyModeRef(double d) noexcept {
  return SingleToDoubleAnyMode(std::bit_cast<uint32_t>(DoubleToSingleAnyMode(d)));
}

inline double AddSingleAnyMode(double a, double b) noexcept {
  REX_ONE_MODE_PLAIN(double(float(a + b)));
  REX_DIET_CENSUS(2);
  if (IsDenormalDouble(a) || IsDenormalDouble(b)) [[unlikely]] return detail::AddSingleSlow(a, b);
  const double d = a + b;
  if (d == 0.0 && a != -b) [[unlikely]] return detail::AddSingleSlow(a, b);
  return RoundToSingleAnyMode(d);
}
inline double SubSingleAnyMode(double a, double b) noexcept {
  REX_ONE_MODE_PLAIN(double(float(a - b)));
  REX_DIET_CENSUS(2);
  if (IsDenormalDouble(a) || IsDenormalDouble(b)) [[unlikely]] return detail::SubSingleSlow(a, b);
  const double d = a - b;
  if (d == 0.0 && a != b) [[unlikely]] return detail::SubSingleSlow(a, b);
  return RoundToSingleAnyMode(d);
}
inline double MulSingleAnyMode(double a, double b) noexcept {
  REX_ONE_MODE_PLAIN(double(float(a * b)));
  REX_DIET_CENSUS(2);
  if (IsDenormalDouble(a) || IsDenormalDouble(b)) [[unlikely]] return detail::MulSingleSlow(a, b);
  const double d = a * b;
  if (d == 0.0 && a != 0.0 && b != 0.0) [[unlikely]] return detail::MulSingleSlow(a, b);
  return RoundToSingleAnyMode(d);
}
inline double DivSingleAnyMode(double a, double b) noexcept {
  REX_ONE_MODE_PLAIN(double(float(a / b)));
  REX_DIET_CENSUS(2);
  if (IsDenormalDouble(a) || IsDenormalDouble(b)) [[unlikely]] return detail::DivSingleSlow(a, b);
  const double d = a / b;
  if (d == 0.0 && a != 0.0) [[unlikely]] return detail::DivSingleSlow(a, b);
  return RoundToSingleAnyMode(d);
}

inline double AddSingleKnown(double a, double b) noexcept { return RoundToSingleAnyMode(a + b); }
inline double SubSingleKnown(double a, double b) noexcept { return RoundToSingleAnyMode(a - b); }
inline double MulSingleKnown(double a, double b) noexcept { return RoundToSingleAnyMode(a * b); }
inline double DivSingleKnown(double a, double b) noexcept { return RoundToSingleAnyMode(a / b); }

inline bool GeZeroAnyMode(double a) noexcept {
  const uint64_t b = std::bit_cast<uint64_t>(a);
  return b <= 0x7FF0000000000000ull || b == 0x8000000000000000ull;
}

}
