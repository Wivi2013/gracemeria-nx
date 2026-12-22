#pragma once

#include <simde/x86/sse4.1.h>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace rex::ppc {

template <int J>
[[gnu::always_inline]] inline simde__m128 VecSplatLane(simde__m128 b) {
#if defined(__aarch64__)
  return simde__m128_from_neon_f32(vdupq_laneq_f32(simde__m128_to_neon_f32(b), J));
#else
  return simde_mm_shuffle_ps(b, b, SIMDE_MM_SHUFFLE(J, J, J, J));
#endif
}

[[gnu::always_inline]] inline simde__m128 VecMatRow(simde__m128 b, simde__m128 r0, simde__m128 r1, simde__m128 r2,
                                                    simde__m128 r3) {
  const simde__m128 t0 = simde_mm_add_ps(simde_mm_mul_ps(VecSplatLane<0>(b), r0), simde_mm_mul_ps(VecSplatLane<1>(b), r1));
  const simde__m128 t1 = simde_mm_add_ps(simde_mm_mul_ps(VecSplatLane<2>(b), r2), simde_mm_mul_ps(VecSplatLane<3>(b), r3));
  return simde_mm_add_ps(t0, t1);
}

[[gnu::always_inline]] inline simde__m128 VecMatRowSwapped(simde__m128 b, simde__m128 r0, simde__m128 r1, simde__m128 r2,
                                                           simde__m128 r3) {
  const simde__m128 t0 = simde_mm_add_ps(simde_mm_mul_ps(r0, VecSplatLane<0>(b)), simde_mm_mul_ps(r1, VecSplatLane<1>(b)));
  const simde__m128 t1 = simde_mm_add_ps(simde_mm_mul_ps(r2, VecSplatLane<2>(b)), simde_mm_mul_ps(r3, VecSplatLane<3>(b)));
  return simde_mm_add_ps(t0, t1);
}

}
