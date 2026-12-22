/**
 * @file        ppc/func.h
 * @brief       Recompiled PPC function signature, mapping table, and definition macros
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * @remarks     Split out of rex/ppc/context.h so callers that only need the
 *              PPCFunc type do not pull in PPCContext and its SIMD headers.
 */

#pragma once

#include <cstddef>
#include <cstdint>

struct PPCContext;

using PPCFunc = void(PPCContext& ctx, uint8_t* base);

namespace rex::runtime {
PPCFunc* ResolveIndirectFunction(uint32_t guest_address);
}

#define REX_JOIN(x, y) x##y
#define REX_XSTRINGIFY(x) #x
#define REX_STRINGIFY(x) REX_XSTRINGIFY(x)
#ifndef REX_CTX_NAME
#define REX_CTX_NAME ctx
#endif
#define REX_FUNC(x) void x([[maybe_unused]] PPCContext& __restrict REX_CTX_NAME, uint8_t* base)

#if defined(RENUT_FIXED_CTX) && defined(__SWITCH__) && defined(__aarch64__) && defined(__GNUC__) && !defined(__clang__)
extern "C" void RexGuestCall(PPCContext& ctx, uint8_t* base, PPCFunc* function);
template <PPCFunc* F>
struct RexGuestFunction {
  [[gnu::always_inline]] void operator()(PPCContext& ctx, uint8_t* base) const { RexGuestCall(ctx, base, F); }
  [[gnu::always_inline]] constexpr PPCFunc* operator&() const { return F; }
  [[gnu::always_inline]] constexpr operator PPCFunc&() const { return *F; }
};
#if defined(REX_GUEST_TU)
#define REX_EXTERN(x) extern "C" REX_FUNC(x)
#else
#define REX_EXTERN(x)                                                                                     \
  extern "C" void x##_rex_guest(PPCContext& __restrict, uint8_t*) __asm__(REX_XSTRINGIFY(x));             \
  extern const RexGuestFunction<&x##_rex_guest> x __asm__("rex_guest_object_" REX_XSTRINGIFY(x))
#endif
#else
#define REX_EXTERN(x) extern "C" REX_FUNC(x)
#endif
namespace rex::ppc {
[[gnu::always_inline]] inline void CallGuest(PPCFunc* function, PPCContext& ctx, uint8_t* base) {
#if defined(RENUT_FIXED_CTX) && defined(__SWITCH__) && defined(__aarch64__) && defined(__GNUC__) && !defined(__clang__)
  RexGuestCall(ctx, base, function);
#else
  function(ctx, base);
#endif
}
}

#if defined(REX_MUSTTAIL_OFF)
#define REX_MUSTTAIL
#elif defined(__clang__)
#define REX_MUSTTAIL [[clang::musttail]]
#elif defined(__GNUC__) && __GNUC__ >= 15
#define REX_MUSTTAIL [[gnu::musttail]]
#else
#define REX_MUSTTAIL
#endif

struct PPCFuncMapping {
  size_t guest;
  PPCFunc* host;
};

extern PPCFuncMapping PPCFuncMappings[];
