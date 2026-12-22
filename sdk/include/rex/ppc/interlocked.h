#pragma once

#include <cstdint>

#if defined(__aarch64__) && !defined(REX_GUEST_CAS_LEGACY) && !defined(REX_GUEST_CAS_SEQ_CST) && !defined(REX_NX_CENSUS_ON) && \
    !defined(REX_INTERLOCKED_OFF)
#define REX_INTERLOCKED 1

namespace rex::ppc {

#define REX_IL_ASM_(LOAD, OP)                                                                                           \
  __asm__ __volatile__("prfm pstl1keep, %3\n1:\t" LOAD " %w0, %3\n\trev %w1, %w0\n\t" OP " %w1, %w1, %w4\n\trev %w1, %w1\n\t" \
                       "stxr %w2, %w1, %3\n\tcbnz %w2, 1b"                                                               \
                       : "=&r"(old), "=&r"(sum), "=&r"(failed), "+Q"(*p)                                                \
                       : "rI"(k))
template <bool kAcquire, bool kSub>
[[gnu::always_inline]] inline uint32_t InterlockedAdd(uint32_t* p, uint32_t k) {
  uint32_t old, sum, failed;
  if constexpr (kAcquire && kSub) REX_IL_ASM_("ldaxr", "sub");
  else if constexpr (kAcquire) REX_IL_ASM_("ldaxr", "add");
  else if constexpr (kSub) REX_IL_ASM_("ldxr", "sub");
  else REX_IL_ASM_("ldxr", "add");
  return old;
}
#undef REX_IL_ASM_
struct InterlockedPair {
  uint64_t before, sum;
};
#define REX_IL_ASM_(LOAD, OP)                                                                                           \
  __asm__ __volatile__("prfm pstl1keep, %4\n1:\t" LOAD " %w0, %4\n\trev %w0, %w0\n\t" OP " %x1, %x0, %x5\n\trev %w2, %w1\n\t" \
                       "stxr %w3, %w2, %4\n\tcbnz %w3, 1b"                                                               \
                       : "=&r"(out.before), "=&r"(out.sum), "=&r"(stored), "=&r"(failed), "+Q"(*p)                       \
                       : "rI"(k))
template <bool kAcquire, bool kSub>
[[gnu::always_inline]] inline InterlockedPair InterlockedAddBoth(uint32_t* p, uint64_t k) {
  InterlockedPair out;
  uint32_t stored, failed;
  if constexpr (kAcquire && kSub) REX_IL_ASM_("ldaxr", "sub");
  else if constexpr (kAcquire) REX_IL_ASM_("ldaxr", "add");
  else if constexpr (kSub) REX_IL_ASM_("ldxr", "sub");
  else REX_IL_ASM_("ldxr", "add");
  return out;
}
#undef REX_IL_ASM_
template <bool kAcquire>
[[gnu::always_inline]] inline uint32_t InterlockedSet(uint32_t* p, uint32_t to) {
  uint32_t old, failed;
  if constexpr (kAcquire)
    __asm__ __volatile__("prfm pstl1keep, %2\n1:\tldaxr %w0, %2\n\tstxr %w1, %w3, %2\n\tcbnz %w1, 1b" : "=&r"(old), "=&r"(failed), "+Q"(*p) : "r"(to));
  else
    __asm__ __volatile__("prfm pstl1keep, %2\n1:\tldxr %w0, %2\n\tstxr %w1, %w3, %2\n\tcbnz %w1, 1b" : "=&r"(old), "=&r"(failed), "+Q"(*p) : "r"(to));
  return old;
}

}

#define REX_INTERLOCKED_ACQUIRE_ (REX_GUEST_CAS_ORDER != __ATOMIC_RELAXED)
#if !defined(REX_INTERLOCKED_SUM_AGAIN)
#define REX_INTERLOCKED_ADD(T, S, RES, EA, K, CARD)                                                                     \
  do {                                                                                                                  \
    const uint32_t rex_il_ea_ = (EA);                                                                                   \
    const int64_t rex_il_k_ = (int64_t)(K);                                                                             \
    uint32_t* const rex_il_p_ = reinterpret_cast<uint32_t*>(REX_RAW_ADDR(rex_il_ea_));                                  \
    CARD(rex_il_ea_);                                                                                                   \
    const rex::ppc::InterlockedPair rex_il_o_ =                                                                         \
        __builtin_constant_p(rex_il_k_) && rex_il_k_ < 0                                                                \
            ? rex::ppc::InterlockedAddBoth<REX_INTERLOCKED_ACQUIRE_, true>(rex_il_p_, (uint64_t)-rex_il_k_)             \
            : rex::ppc::InterlockedAddBoth<REX_INTERLOCKED_ACQUIRE_, false>(rex_il_p_, (uint64_t)rex_il_k_);            \
    (RES).u32 = __builtin_bswap32((uint32_t)rex_il_o_.before);                                                          \
    (T).u64 = rex_il_o_.before;                                                                                         \
    (S).u64 = rex_il_o_.sum;                                                                                            \
    (void)(RES);                                                                                                        \
  } while (0)
#else
#define REX_INTERLOCKED_ADD(T, S, RES, EA, K, CARD)                                                                     \
  do {                                                                                                                  \
    const uint32_t rex_il_ea_ = (EA);                                                                                   \
    const int64_t rex_il_k_ = (int64_t)(K);                                                                             \
    uint32_t* const rex_il_p_ = reinterpret_cast<uint32_t*>(REX_RAW_ADDR(rex_il_ea_));                                  \
    CARD(rex_il_ea_);                                                                                                   \
    if (__builtin_constant_p(rex_il_k_) && rex_il_k_ < 0)                                                               \
      (RES).u32 = rex::ppc::InterlockedAdd<REX_INTERLOCKED_ACQUIRE_, true>(rex_il_p_, (uint32_t)-rex_il_k_);                  \
    else                                                                                                                \
      (RES).u32 = rex::ppc::InterlockedAdd<REX_INTERLOCKED_ACQUIRE_, false>(rex_il_p_, (uint32_t)rex_il_k_);                   \
    (T).u64 = __builtin_bswap32((RES).u32);                                                                             \
    (S).s64 = (T).s64 + rex_il_k_;                                                                                      \
  } while (0)
#endif
#define REX_INTERLOCKED_SET(T, RES, EA, V, CARD)                                                                        \
  do {                                                                                                                  \
    const uint32_t rex_il_ea_ = (EA);                                                                                   \
    uint32_t* const rex_il_p_ = reinterpret_cast<uint32_t*>(REX_RAW_ADDR(rex_il_ea_));                                  \
    CARD(rex_il_ea_);                                                                                                   \
    (RES).u32 = rex::ppc::InterlockedSet<REX_INTERLOCKED_ACQUIRE_>(rex_il_p_, __builtin_bswap32((uint32_t)(V)));        \
    (T).u64 = __builtin_bswap32((RES).u32);                                                                             \
  } while (0)
#define REX_INTERLOCKED_SOON(EA) __asm__ __volatile__("prfm pstl1keep, %0" : : "Q"(*reinterpret_cast<const uint32_t*>(REX_RAW_ADDR(EA))))
#endif
#if !defined(REX_INTERLOCKED_SOON)
#define REX_INTERLOCKED_SOON(EA) ((void)0)
#endif
