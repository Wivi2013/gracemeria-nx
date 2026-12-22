#pragma once

#include <bit>
#include <cmath>
#include <cstdint>

namespace rex::ppc {

[[gnu::always_inline]] inline bool IsExactSingle(double x) {
  return std::bit_cast<uint64_t>(double(float(x))) == std::bit_cast<uint64_t>(x);
}

[[gnu::always_inline]] inline double FmaddsDouble(double a, double b, double c) { return double(float(std::fma(a, b, c))); }

[[gnu::always_inline]] inline double FmaddsSingle(double a, double b, double c) {
#if !defined(REX_FMADDS_DOUBLE_ROUNDING)
#if defined(REX_SSASR_SINGLE_LOOSE)
  return double(__builtin_fmaf(float(a), float(b), float(c)));
#endif
#if defined(REX_NX_CENSUS_ON)
  REX_NX_CENSUS(42);
#endif
  if (__builtin_expect(IsExactSingle(a) & IsExactSingle(b) & IsExactSingle(c), 1))
    return double(std::fmaf(float(a), float(b), float(c)));
#if defined(REX_NX_CENSUS_ON)
  REX_NX_CENSUS(41);
  RexLooseDiffCensus(FmaddsDouble(a, b, c), double(std::fmaf(float(a), float(b), float(c))));
#endif
#endif
  return FmaddsDouble(a, b, c);
}

[[gnu::always_inline]] inline double FmaddsSingleKnown(double a, double b, double c) {
#if !defined(REX_FMADDS_DOUBLE_ROUNDING)
  return double(__builtin_fmaf(float(a), float(b), float(c)));
#else
  return double(float(__builtin_fma(a, b, c)));
#endif
}

}
