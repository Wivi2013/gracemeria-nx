#pragma once

#include <bit>
#include <cstdint>
#include <cstring>

#if defined(RENUT_MISS_CENSUS)
void RexTextCensus(int kind, uint32_t n);
#define REX_TEXT_CENSUS_(kind, n) RexTextCensus((kind), (n))
#else
#define REX_TEXT_CENSUS_(kind, n) ((void)0)
#endif

namespace rex::ppc {

[[gnu::always_inline]] inline const uint8_t* ByteHost(const uint8_t* base, uint32_t ea) {
#if defined(_WIN32)
  return base + ea + (ea >= 0xE0000000u ? 0x1000u : 0u);
#else
  return base + ea;
#endif
}
[[gnu::always_inline]] inline uint64_t EightBytes(const uint8_t* base, uint32_t ea) {
  uint64_t v;
  std::memcpy(&v, ByteHost(base, ea), 8);
  return v;
}
[[gnu::always_inline]] inline bool EightOnPage(uint32_t ea) { return (ea & 0xFFFu) <= 0xFF8u; }
[[gnu::always_inline]] inline uint64_t ZeroBytes(uint64_t v) {
  return (v - 0x0101010101010101ull) & ~v & 0x8080808080808080ull;
}

[[gnu::noinline]] inline uint32_t SkipEqualTextOnPlain(const uint8_t* base, uint32_t a, uint32_t b) {
  uint32_t n = 0;
  while (EightOnPage(a + n) && EightOnPage(b + n)) {
    const uint64_t x = EightBytes(base, a + n);
    const uint64_t stop = (x ^ EightBytes(base, b + n)) | ZeroBytes(x);
    if (stop) return n + (uint32_t(std::countr_zero(stop)) >> 3);
    n += 8;
  }
  return n;
}
#if defined(__SWITCH__) && defined(__aarch64__) && !defined(REX_TEXT_PLAIN_CALLS)
#if defined(__clang__)
#define REX_QUIET_READS_(base) "m"(*reinterpret_cast<const uint8_t(*)[0x100000000ull]>(base))
#else
#define REX_QUIET_READS_(base) "m"(*reinterpret_cast<const uint8_t(*)[]>(base))
#endif
#define REX_QUIET_CHANGES_ "x3", "x4", "x16", "x17", "x30", "cc"
[[gnu::always_inline]] inline uint32_t SkipEqualTextOn(const uint8_t* base, uint32_t a, uint32_t b) {
  register const uint8_t* x0 __asm__("x0") = ByteHost(base, a);
  register const uint8_t* x1 __asm__("x1") = ByteHost(base, b);
  __asm__("bl RexQuietSkipEqualText" : "+r"(x0), "+r"(x1) : REX_QUIET_READS_(base) : "x2", REX_QUIET_CHANGES_);
  return uint32_t(reinterpret_cast<uintptr_t>(x0));
}
#else
[[gnu::always_inline]] inline uint32_t SkipEqualTextOn(const uint8_t* base, uint32_t a, uint32_t b) {
  return SkipEqualTextOnPlain(base, a, b);
}
#endif
[[gnu::always_inline]] inline uint32_t SkipEqualText(const uint8_t* base, uint32_t a, uint32_t b) {
#if defined(REX_TEXT_ALL_QUIET)
  return SkipEqualTextOn(base, a, b);
#endif
  if (__builtin_expect(EightOnPage(a) & EightOnPage(b), 1)) {
    const uint64_t x = EightBytes(base, a);
    const uint64_t stop = (x ^ EightBytes(base, b)) | ZeroBytes(x);
    if (__builtin_expect(stop != 0, 1)) return uint32_t(std::countr_zero(stop)) >> 3;
    return 8 + SkipEqualTextOn(base, a + 8, b + 8);
  }
  return 0;
}
[[gnu::noinline]] inline uint32_t SkipTextPlain(const uint8_t* base, uint32_t a) {
  uint32_t n = 0;
  while (EightOnPage(a + n)) {
    const uint64_t stop = ZeroBytes(EightBytes(base, a + n));
    if (stop) return n + (uint32_t(std::countr_zero(stop)) >> 3);
    n += 8;
  }
  return n;
}
[[gnu::noinline]] inline uint32_t SkipEqualBytesPlain(const uint8_t* base, uint32_t a, uint32_t b, uint32_t left) {
  if (left == 0) return 0;
  const uint32_t most = left - 1;
  uint32_t n = 0;
  while (n < most && EightOnPage(a + n) && EightOnPage(b + n)) {
    const uint64_t stop = EightBytes(base, a + n) ^ EightBytes(base, b + n);
    n += stop ? uint32_t(std::countr_zero(stop)) >> 3 : 8u;
    if (stop) break;
  }
  return n < most ? n : most;
}
#if defined(REX_QUIET_CHANGES_)
[[gnu::always_inline]] inline uint32_t SkipText(const uint8_t* base, uint32_t a) {
  register const uint8_t* x0 __asm__("x0") = ByteHost(base, a);
  __asm__("bl RexQuietSkipText" : "+r"(x0) : REX_QUIET_READS_(base) : "x1", "x2", REX_QUIET_CHANGES_);
  return uint32_t(reinterpret_cast<uintptr_t>(x0));
}
[[gnu::always_inline]] inline uint32_t SkipEqualBytes(const uint8_t* base, uint32_t a, uint32_t b, uint32_t left) {
  register const uint8_t* x0 __asm__("x0") = ByteHost(base, a);
  register const uint8_t* x1 __asm__("x1") = ByteHost(base, b);
  register uint64_t x2 __asm__("x2") = left ? left - 1 : 0;
  __asm__("bl RexQuietSkipEqualBytes" : "+r"(x0), "+r"(x1), "+r"(x2) : REX_QUIET_READS_(base) : REX_QUIET_CHANGES_);
  return uint32_t(reinterpret_cast<uintptr_t>(x0));
}
#else
[[gnu::always_inline]] inline uint32_t SkipText(const uint8_t* base, uint32_t a) { return SkipTextPlain(base, a); }
[[gnu::always_inline]] inline uint32_t SkipEqualBytes(const uint8_t* base, uint32_t a, uint32_t b, uint32_t left) {
  return SkipEqualBytesPlain(base, a, b, left);
}
#endif
[[gnu::always_inline]] inline uint32_t CopyStep(uint32_t d, uint32_t s, uint32_t most) {
  if (most == 0 || d - s < 8u || !EightOnPage(d) || !EightOnPage(s)) return 0;
  return most >= 8 ? 8 : most >= 4 ? 4 : most >= 2 ? 2 : 1;
}
[[gnu::always_inline]] inline uint32_t TextStep(const uint8_t* base, uint32_t d, uint32_t s) {
  if (d - s < 8u || !EightOnPage(d) || !EightOnPage(s)) return 0;
  const uint64_t stop = ZeroBytes(EightBytes(base, s));
  return stop ? uint32_t(std::countr_zero(stop)) >> 3 : 8u;
}

}

#define REX_SKIP_STRCMP(A, B, CR)                                                    \
  do {                                                                               \
    const uint32_t rex_n_ = rex::ppc::SkipEqualText(base, (A).u32, (B).u32);         \
    REX_TEXT_CENSUS_(0, rex_n_);                                                     \
    if (rex_n_) {                                                                    \
      (A).s64 += rex_n_;                                                             \
      (B).s64 += rex_n_;                                                             \
      (CR).compare<int32_t>(0, 0, xer);                                         \
    }                                                                                \
  } while (0)
#define REX_SKIP_STRLEN(A)                                           \
  do {                                                               \
    const uint32_t rex_n_ = rex::ppc::SkipText(base, (A).u32);       \
    REX_TEXT_CENSUS_(1, rex_n_);                                     \
    (A).s64 += rex_n_;                                               \
  } while (0)
#define REX_SKIP_MEMCMP(A, B, P, END, CR, T)                                                          \
  do {                                                                                                \
    const uint32_t rex_n_ = rex::ppc::SkipEqualBytes(base, (A).u32, (B).u32, (END).u32 - (P).u32);    \
    REX_TEXT_CENSUS_(2, rex_n_);                                                                      \
    if (rex_n_) {                                                                                     \
      (A).s64 += rex_n_;                                                                              \
      (B).s64 += rex_n_;                                                                              \
      (CR).compare<T>(T((P).u32), T((END).u32), xer);                                            \
    }                                                                                                 \
  } while (0)
#define REX_SKIP_NAME_0(STORE, W) STORE##W
#define REX_SKIP_NAME_1(STORE, W) STORE##W##_C
#define REX_SKIP_STORE_(D, S, N, STORE, CARD, STOP)                                                       \
  {                                                                                                       \
    if ((N) == 8) REX_SKIP_NAME_##CARD(STORE, U64)((D).u32, 0, REX_LOAD_D_U64((S).u32, 0));               \
    else if ((N) == 4) REX_SKIP_NAME_##CARD(STORE, U32)((D).u32, 0, REX_LOAD_D_U32((S).u32, 0));          \
    else if ((N) == 2) REX_SKIP_NAME_##CARD(STORE, U16)((D).u32, 0, REX_LOAD_D_U16((S).u32, 0));          \
    else REX_SKIP_NAME_##CARD(STORE, U8)((D).u32, 0, REX_LOAD_D_U8((S).u32, 0));                          \
    STOP;                                                                                                 \
    (S).s64 += (N);                                                                                       \
    (D).s64 += (N);                                                                                       \
  }
#define REX_SKIP_COPY(D, S, LEFT, STORE, CARD, STOP)                                                       \
  while (const uint32_t rex_n_ = rex::ppc::CopyStep((D).u32, (S).u32, (LEFT).u32 - ((LEFT).u32 != 0))) {  \
    REX_SKIP_STORE_(D, S, rex_n_, STORE, CARD, STOP)                                                       \
    (LEFT).u64 -= rex_n_;                                                                                  \
  }
#define REX_SKIP_STRCPY(D, S, STORE, CARD, STOP)                                                           \
  for (uint32_t rex_t_ = 8; rex_t_ == 8;) {                                                                \
    rex_t_ = rex::ppc::TextStep(base, (D).u32, (S).u32);                                                   \
    for (uint32_t rex_m_ = rex_t_; rex_m_;) {                                                              \
      const uint32_t rex_n_ = rex_m_ >= 8 ? 8 : rex_m_ >= 4 ? 4 : rex_m_ >= 2 ? 2 : 1;                     \
      REX_SKIP_STORE_(D, S, rex_n_, STORE, CARD, STOP)                                                     \
      rex_m_ -= rex_n_;                                                                                    \
    }                                                                                                      \
  }
