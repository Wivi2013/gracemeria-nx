/**
 * @file        fpu_exact.h
 * @brief       The FPU's results as the Xbox 360 gives them where the host's differ (codegen option exact_fp)
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * renut-ultimate (2026-11-16, port 144; tw2de_nx's rex/ppc/fpu_exact.h of 2026-11-01, adapted). Off by default (a game's code with valid inputs never sees a difference; each helper adds a
 * test of the result, or of the inputs for the single-precision ones). With exact_fp the generator writes these for
 * the arithmetic instructions. Every rule below was checked against Xenia's hardware-recorded instruction tests
 * (src/xenia/cpu/ppc/testing/instr__gen_*.s), case by case:
 *
 *  - A NaN operand: the result is the first NaN of frA, frB, frC (that order, frB being the addend of the multiply-adds),
 *    made quiet; the negated multiply-adds do not negate it, and fmsub does not negate frB's. The host picks a
 *    signaling NaN first and negates the addend before the operation (1456 cases each in fmadd, fmsub, fnmadd).
 *  - An invalid operation without a NaN operand: QNaN 0x7FF8000000000000 (AArch64's default NaN; x86's is negative).
 *  - The single-precision instructions with an operand that is not a single (a double denormal): undefined in the
 *    ISA, and on the 360: with a NaN operand the NaN as above (rounded to single), with an infinite one the result
 *    as usual, and otherwise QNaN 0x7FF8000000000000, except fdivs and fsqrts, which then give the double-precision
 *    result, not rounded to single (fadds, fsubs, fmuls, fmadds, fmsubs, fnmadds, fnmsubs, fdivs, fsqrts: all their
 *    cases).
 *
 * In this base the FPSCR is the host's rounding mode (rex/ppc/context.h): the exception bits are not kept, so the
 * flags these helpers raise go nowhere and the host's flags are not saved around the checks (tw2de_nx kept them;
 * its record forms' CR1 read them). The results are the same.
 */

#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>

#include <rex/ppc/intrinsics.h>
#include <rex/ppc/vmx_est360.h>

#include <simde/x86/sse.h>

namespace rex::ppc::exact {

inline uint64_t bits(double d) {
  uint64_t u;
  std::memcpy(&u, &d, 8);
  return u;
}
inline double from_bits(uint64_t u) {
  double d;
  std::memcpy(&d, &u, 8);
  return d;
}
inline bool nan(double x) { return x != x; }
inline double quiet(double x) { return from_bits(bits(x) | 0x0008000000000000ull); }
inline double default_nan() { return from_bits(0x7FF8000000000000ull); }
inline bool not_single(double x) { return (bits(x) & 0x7FF0000000000000ull) == 0 && (bits(x) << 1) != 0; }
inline bool inf(double x) { return (bits(x) & 0x7FFFFFFFFFFFFFFFull) == 0x7FF0000000000000ull; }
inline double nan_single(double x) { return from_bits(bits(quiet(x)) & 0xFFFFFFFFE0000000ull); }

inline bool snan(double x) { return nan(x) && !(bits(x) & 0x0008000000000000ull); }
inline void raise_invalid() {
  volatile double z = 0.0;
  volatile double r = z / z;
  (void)r;
}

inline void raise_divzero() {
  volatile double z = 0.0, o = 1.0;
  volatile double r = o / z;
  (void)r;
}
inline void raise_overflow() {
  volatile double m = 1e308;
  volatile double r = m * m;
  (void)r;
}

inline double pick(double r, double a) {
  if (!nan(r)) [[likely]]
    return r;
  return nan(a) ? quiet(a) : default_nan();
}
inline double pick(double r, double a, double b) {
  if (!nan(r)) [[likely]]
    return r;
  return nan(a) ? quiet(a) : nan(b) ? quiet(b) : default_nan();
}
inline double pick(double r, double a, double b, double c) {
  if (!nan(r)) [[likely]]
    return r;
  return nan(a) ? quiet(a) : nan(b) ? quiet(b) : nan(c) ? quiet(c) : default_nan();
}

inline double keep(double t) {
#if defined(__aarch64__) || defined(_M_ARM64)
  __asm__("" : "+w"(t));
#elif defined(__x86_64__) || defined(__i386__)
  __asm__("" : "+x"(t));
#endif
  return t;
}

inline double fadd(double a, double b) { return pick(a + b, a, b); }
inline double fsub(double a, double b) { return pick(a - b, a, b); }
inline double fmul(double a, double c) { return pick(a * c, a, c); }
inline double fdiv(double a, double b) { return pick(a / b, a, b); }
inline double fsqrt(double b) { return pick(std::sqrt(b), b); }
inline double fmadd(double a, double c, double b) { return pick(keep(std::fma(a, c, b)), a, b, c); }
inline double fmsub(double a, double c, double b) { return pick(keep(std::fma(a, c, -b)), a, b, c); }
inline double fnmadd(double a, double c, double b) {
  const double t = keep(std::fma(a, c, b));
  return nan(t) ? pick(t, a, b, c) : -t;
}
inline double fnmsub(double a, double c, double b) {
  const double t = keep(std::fma(a, c, -b));
  return nan(t) ? pick(t, a, b, c) : -t;
}

inline double single(double r) { return nan(r) ? nan_single(r) : double(float(r)); }
inline bool single_special(double a, double b, double c, double& out) {
  const bool any_nan = nan(a) || nan(b) || nan(c);
  const bool any_not_single = not_single(a) || not_single(b) || not_single(c);
  if (!any_nan && !any_not_single) [[likely]]
    return false;
  if (any_nan) {
    if (snan(a) || snan(b) || snan(c))
      raise_invalid();
    out = nan_single(nan(a) ? a : nan(b) ? b : c);
    return true;
  }
  if (inf(a) || inf(b) || inf(c))
    return false;
  out = default_nan();
  return true;
}
inline double fadds(double a, double b) {
  double o;
  return single_special(a, b, b, o) ? o : single(pick(a + b, a, b));
}
inline double fsubs(double a, double b) {
  double o;
  return single_special(a, b, b, o) ? o : single(pick(a - b, a, b));
}
inline double fmuls(double a, double c) {
  double o;
  return single_special(a, c, c, o) ? o : single(pick(a * c, a, c));
}
inline void zero_times_inf(double a, double c) {
  if ((a == 0 && inf(c)) || (inf(a) && c == 0)) [[unlikely]]
    raise_invalid();
}

inline double fmadds(double a, double c, double b) {
  double o;
  zero_times_inf(a, c);
  return single_special(a, b, c, o) ? o : single(pick(keep(std::fma(a, c, b)), a, b, c));
}
inline double fmsubs(double a, double c, double b) {
  double o;
  zero_times_inf(a, c);
  return single_special(a, b, c, o) ? o : single(pick(keep(std::fma(a, c, -b)), a, b, c));
}
inline double fnmadds(double a, double c, double b) {
  double o;
  zero_times_inf(a, c);
  if (single_special(a, b, c, o))
    return o;
  const double t = keep(std::fma(a, c, b));
  return nan(t) ? single(pick(t, a, b, c)) : -single(t);
}
inline double fnmsubs(double a, double c, double b) {
  double o;
  zero_times_inf(a, c);
  if (single_special(a, b, c, o))
    return o;
  const double t = keep(std::fma(a, c, -b));
  return nan(t) ? single(pick(t, a, b, c)) : -single(t);
}
inline double fdivs(double a, double b) {
  if (nan(a) || nan(b)) [[unlikely]] {
    if (snan(a) || snan(b))
      raise_invalid();
    return nan_single(nan(a) ? a : b);
  }
  if (not_single(a) || not_single(b)) [[unlikely]]
    return pick(a / b, a, b);
  return single(pick(a / b, a, b));
}
inline double fsqrts(double b) {
  if (nan(b)) [[unlikely]] {
    if (snan(b))
      raise_invalid();
    return nan_single(b);
  }
  if (not_single(b)) [[unlikely]]
    return std::sqrt(b);
  return single(pick(std::sqrt(b), b));
}

inline double fres(double x) {
  const double r = rex::ppc::fres360(x);
  if (x == 0)
    raise_divzero();
  else if (snan(x))
    raise_invalid();
  else if (inf(r) && !inf(x))
    raise_overflow();
  return r;
}
inline double frsqrte(double x) {
  const double r = rex::ppc::frsqrte360(x);
  if (x == 0)
    raise_divzero();
  else if (snan(x) || (x < 0))
    raise_invalid();
  return r;
}

[[gnu::cold, gnu::noinline]] void report(uint32_t insn, uint32_t function, const char* op, uint64_t host,
                                         uint64_t x360);

template <typename F>
[[gnu::cold, gnu::noinline]] inline void check_slow(uint32_t insn, uint32_t function, const char* op, double h,
                                                    F exact) {
  const double e = exact();
  if (bits(e) != bits(h))
    report(insn, function, op, bits(h), bits(e));
}
template <typename F>
inline void check(uint32_t insn, uint32_t function, const char* op, double h, F exact) {
  if (nan(h)) [[unlikely]]
    check_slow(insn, function, op, h, exact);
}
template <typename F>
inline void check_single(uint32_t insn, uint32_t function, const char* op, double h, F exact, double a, double b,
                         double c) {
  if (nan(h) || nan(a) || nan(b) || nan(c) || not_single(a) || not_single(b) || not_single(c)) [[unlikely]]
    check_slow(insn, function, op, h, exact);
}

[[gnu::cold, gnu::noinline]] void report_origin(uint32_t insn, uint32_t function, const char* op, uint64_t result,
                                                uint64_t a, uint64_t b, uint64_t c, uint32_t lr, uint32_t sp,
                                                const uint8_t* base);
inline bool finite(double x) { return (bits(x) & 0x7FF0000000000000ull) != 0x7FF0000000000000ull; }
inline void origin(uint32_t insn, uint32_t function, const char* op, double h, double a, double b, double c,
                   uint32_t lr, uint32_t sp, const uint8_t* base) {
  if (!finite(h)) [[unlikely]]
    if (finite(a) && finite(b) && finite(c))
      report_origin(insn, function, op, bits(h), bits(a), bits(b), bits(c), lr, sp, base);
}

}

namespace rex::ppc {

inline simde__m128 vmx_exact_nan(simde__m128 r, simde__m128 a, simde__m128 b, simde__m128 c, int n) {
  if (!simde_mm_movemask_ps(simde_mm_cmpunord_ps(r, r))) [[likely]]
    return r;
  alignas(16) uint32_t lr[4], la[4], lb[4], lc[4];
  simde_mm_store_ps(reinterpret_cast<float*>(lr), r);
  simde_mm_store_ps(reinterpret_cast<float*>(la), a);
  simde_mm_store_ps(reinterpret_cast<float*>(lb), b);
  simde_mm_store_ps(reinterpret_cast<float*>(lc), c);
  auto is_nan = [](uint32_t v) { return (v & 0x7FFFFFFFu) > 0x7F800000u; };
  for (int i = 0; i < 4; ++i) {
    if (!is_nan(lr[i]))
      continue;
    lr[i] = is_nan(la[i]) ? (la[i] | 0x400000u)
          : is_nan(lb[i]) ? (lb[i] | 0x400000u)
          : (n == 3 && is_nan(lc[i])) ? (lc[i] | 0x400000u)
                                      : 0x7FC00000u;
  }
  return simde_mm_load_ps(reinterpret_cast<const float*>(lr));
}

[[gnu::cold, gnu::noinline]] inline void vmx_check_slow(uint32_t insn, uint32_t function, const char* op,
                                                        simde__m128 h, simde__m128 a, simde__m128 b, simde__m128 c,
                                                        int n) {
  alignas(16) uint32_t lh[4], le[4];
  simde_mm_store_ps(reinterpret_cast<float*>(lh), h);
  simde_mm_store_ps(reinterpret_cast<float*>(le), vmx_exact_nan(h, a, b, c, n));
  for (int i = 0; i < 4; ++i)
    if (lh[i] != le[i]) {
      exact::report(insn, function, op, (uint64_t(i) << 32) | lh[i], (uint64_t(i) << 32) | le[i]);
      return;
    }
}
inline void vmx_check(uint32_t insn, uint32_t function, const char* op, simde__m128 h, simde__m128 a,
                      simde__m128 b, simde__m128 c, int n) {
  if (simde_mm_movemask_ps(simde_mm_cmpunord_ps(h, h))) [[unlikely]]
    vmx_check_slow(insn, function, op, h, a, b, c, n);
}

[[gnu::cold, gnu::noinline]] inline void vmx_origin_slow(uint32_t insn, uint32_t function, const char* op,
                                                         simde__m128 h, simde__m128 a, simde__m128 b, simde__m128 c,
                                                         int cross, uint32_t lr, uint32_t sp, const uint8_t* base) {
  alignas(16) uint32_t lh[4], la[4], lb[4], lc[4];
  simde_mm_store_ps(reinterpret_cast<float*>(lh), h);
  simde_mm_store_ps(reinterpret_cast<float*>(la), a);
  simde_mm_store_ps(reinterpret_cast<float*>(lb), b);
  simde_mm_store_ps(reinterpret_cast<float*>(lc), c);
  auto fin = [](uint32_t v) { return (v & 0x7F800000u) != 0x7F800000u; };
  if (cross) {
    for (int i = 0; i < 4; ++i)
      if ((cross >> i) & 1 && (!fin(la[i]) || !fin(lb[i])))
        return;
    const int l = (cross & 1) ? 0 : 1;
    exact::report_origin(insn, function, op, lh[l], la[l], lb[l], lb[l], lr, sp, base);
    return;
  }
  for (int i = 0; i < 4; ++i)
    if (!fin(lh[i]) && fin(la[i]) && fin(lb[i]) && fin(lc[i])) {
      exact::report_origin(insn, function, op, (uint64_t(i) << 32) | lh[i], la[i], lb[i], lc[i], lr, sp, base);
      return;
    }
}
inline void vmx_origin(uint32_t insn, uint32_t function, const char* op, simde__m128 h, simde__m128 a, simde__m128 b,
                       simde__m128 c, int cross, uint32_t lr, uint32_t sp, const uint8_t* base) {
  const simde__m128i e = simde_mm_set1_epi32(0x7F800000);
  const simde__m128i x = simde_mm_and_si128(simde_mm_castps_si128(h), e);
  if (simde_mm_movemask_ps(simde_mm_castsi128_ps(simde_mm_cmpeq_epi32(x, e)))) [[unlikely]]
    vmx_origin_slow(insn, function, op, h, a, b, c, cross, lr, sp, base);
}

inline simde__m128 vmx_nmsub_exact_ps(simde__m128 a, simde__m128 c, simde__m128 b) {
  const simde__m128 sign = simde_mm_castsi128_ps(simde_mm_set1_epi32(int(0x80000000)));
  return simde_mm_xor_ps(rex::ppc::vmx_madd_ps(a, c, simde_mm_xor_ps(b, sign)), sign);
}

}
