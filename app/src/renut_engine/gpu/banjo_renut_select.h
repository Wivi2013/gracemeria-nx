#pragma once

#include <cstddef>
#include <cstdint>

#include <rex/hook.h>
#include <rex/ppc.h>

namespace banjo::renut_gpu {

namespace detail {
extern int8_t g_active;
bool LatchActive();
}
inline bool Active() {
  const int8_t a = detail::g_active;
  return a ? a > 0 : detail::LatchActive();
}

struct PreservedNonVolatiles {
  PPCContext& ctx;
  PPCRegister gpr[18];
  PPCRegister fpr[18];
  explicit PreservedNonVolatiles(PPCContext& c) : ctx(c) {
    const PPCRegister* g = &ctx.r14;
    const PPCRegister* f = &ctx.f14;
    for (int i = 0; i < 18; ++i) {
      gpr[i] = g[i];
      fpr[i] = f[i];
    }
  }
  ~PreservedNonVolatiles() {
    PPCRegister* g = &ctx.r14;
    PPCRegister* f = &ctx.f14;
    for (int i = 0; i < 18; ++i) {
      g[i] = gpr[i];
      f[i] = fpr[i];
    }
  }
};
static_assert(offsetof(PPCContext, r31) - offsetof(PPCContext, r14) == 17 * sizeof(PPCRegister));
static_assert(offsetof(PPCContext, f31) - offsetof(PPCContext, f14) == 17 * sizeof(PPCRegister));

#if defined(RENUT_HOOK_BISECT)
bool HookEnabled(const char *name);
#endif

}

#ifndef KATAMARI_RENUT_HOOKS
#define KATAMARI_RENUT_HOOKS 0
#endif
#define BANJO_RENUT_UNHOOKED_HOOK(subroutine, function) \
  [[maybe_unused]] static constexpr auto banjo_renut_unhooked_##subroutine = &function;
#define BANJO_RENUT_UNHOOKED_HOOK_SHARED(subroutine, function) BANJO_RENUT_UNHOOKED_HOOK(subroutine, function)
#define BANJO_RENUT_UNHOOKED_HOOK_RAW(subroutine) \
  [[maybe_unused]] static void banjo_renut_raw_##subroutine([[maybe_unused]] PPCContext& __restrict ctx, uint8_t* base)
#define BANJO_RENUT_UNHOOKED_HOOK_RAW_SHARED(subroutine) BANJO_RENUT_UNHOOKED_HOOK_RAW(subroutine)
#if !KATAMARI_RENUT_HOOKS
#define BANJO_RENUT_HOOK(subroutine, function) \
  [[maybe_unused]] static constexpr auto banjo_renut_unhooked_##subroutine = &function;
#define BANJO_RENUT_HOOK_RAW(subroutine) \
  [[maybe_unused]] static void banjo_renut_raw_##subroutine([[maybe_unused]] PPCContext& __restrict ctx, uint8_t* base)
#else
#if defined(RENUT_HOOK_BISECT)
#define BANJO_RENUT_HOOK_RUNS(subroutine)                                              \
  ([] {                                                                                \
    static const bool on = ::banjo::renut_gpu::HookEnabled(#subroutine);               \
    return on;                                                                         \
  }() && ::banjo::renut_gpu::Active())
#else
#define BANJO_RENUT_HOOK_RUNS(subroutine) (::banjo::renut_gpu::Active())
#endif
#define BANJO_RENUT_HOOK(subroutine, function)                                         \
  REX_EXTERN(__imp__##subroutine);                                                     \
  extern "C" REX_FUNC(subroutine) {                                                    \
    if (BANJO_RENUT_HOOK_RUNS(subroutine)) {                                           \
      ::rex::ppc::HostToGuestFunction<function>(ctx, base);                            \
      return;                                                                          \
    }                                                                                  \
    ::banjo::renut_gpu::PreservedNonVolatiles banjo_keep_(ctx);                        \
    __imp__##subroutine(ctx, base);                                                    \
  }

#define BANJO_RENUT_HOOK_SHARED(subroutine, function)                                  \
  extern "C" void renut_native_##subroutine(PPCContext& ctx, uint8_t* base) {          \
    ::rex::ppc::HostToGuestFunction<function>(ctx, base);                              \
  }

#define BANJO_RENUT_HOOK_RAW(subroutine)                                               \
  REX_EXTERN(__imp__##subroutine);                                                     \
  static void banjo_renut_raw_##subroutine(PPCContext& ctx, uint8_t* base);            \
  extern "C" REX_FUNC(subroutine) {                                                    \
    if (BANJO_RENUT_HOOK_RUNS(subroutine)) {                                           \
      banjo_renut_raw_##subroutine(ctx, base);                                         \
      return;                                                                          \
    }                                                                                  \
    ::banjo::renut_gpu::PreservedNonVolatiles banjo_keep_(ctx);                        \
    __imp__##subroutine(ctx, base);                                                    \
  }                                                                                    \
  static void banjo_renut_raw_##subroutine([[maybe_unused]] PPCContext& __restrict ctx, uint8_t* base)
#endif

#define BANJO_RENUT_HOOK_RAW_SHARED(subroutine) \
  extern "C" void renut_native_##subroutine([[maybe_unused]] PPCContext& __restrict ctx, uint8_t* base)

#define BANJO_RENUT_YIELD_SHARED(subroutine)                                           \
  if (::banjo::renut_gpu::Active()) {                                                  \
    renut_native_##subroutine(ctx, base);                                              \
    return;                                                                            \
  }
#define BANJO_RENUT_YIELD(subroutine)                                                  \
  if (::banjo::renut_gpu::Active()) {                                                  \
    __imp__##subroutine(ctx, base);                                                    \
    return;                                                                            \
  }
