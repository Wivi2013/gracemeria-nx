#pragma once

#if defined(RENUT_FIXED_CTX) && defined(__SWITCH__) && defined(__aarch64__) && defined(__GNUC__) && !defined(__clang__)
#define REX_FIXED_CTX 1
struct PPCContext;
register PPCContext* rex_ctx_reg asm("x27");
#endif

#if defined(REX_FIXED_CTX) && defined(RENUT_FIXED_CTX_CHECK)
extern "C" [[noreturn]] void RexCtxMismatch(const char* function, const void* argument, const void* fixed, const void* caller);
#define REX_CTX_CHECK(c)                                                                                             \
  do {                                                                                                               \
    if (&(c) != rex_ctx_reg) [[unlikely]] RexCtxMismatch(__func__, &(c), rex_ctx_reg, __builtin_return_address(0)); \
  } while (0)
#else
#define REX_CTX_CHECK(c) ((void)0)
#endif
