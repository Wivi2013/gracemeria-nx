#pragma once
#if defined(RENUT_MISS_CENSUS)
#include <cstdint>

#include <simde/x86/sse4.1.h>

#include "cpu/miss_model.h"

struct RexMissSite;
struct RexMissLine {
  uint16_t off = 0xFFFF;
  const RexMissSite* by = nullptr;
  uint64_t misses = 0, lead = 0;
};
struct RexMissSite {
  const char* file;
  uint32_t line;
  bool store = false;
  uint32_t registered = 0, id = 0, trace = 0;
  uint64_t n = 0, l1 = 0, l2 = 0;
  uint64_t stall = 0;
  uint64_t silent = 0;
  renut::miss::Stride stride;
  uint32_t last_ea = 0;
  int32_t step = 0;
  int32_t usual = 0;
  uint32_t usual_votes = 0;
  uint64_t regular = 0;
  uint32_t last_when = 0, gaps = 0;
  uint64_t gap = 0;
  uint32_t last_value = 0;
  int32_t value_step = 0;
  uint32_t value_old = 0;
  uint64_t value_regular = 0;
  uint32_t link = 0;
  uint64_t chained = 0;
  const RexMissSite* parent = nullptr;
  uint32_t parent_off = 0, parent_votes = 0, parent_tries = 0, parent_hits = 0;
  uint64_t behind = 0;
  RexMissLine lines[32];
  RexMissSite* next = nullptr;
};
void RexMissHit(RexMissSite& site, uint32_t ea);
void RexMissLoaded(RexMissSite& site, uint32_t ea, uint32_t value);

extern thread_local RexMissSite* rex_miss_last;
#define REX_MISS_STORE_(T, SWAP, ea, y) ({ static RexMissSite rex_ms_{__FILE__, __LINE__, true}; const T rex_mv_ = (T)SWAP(y); \
                                           const u32 rex_mea_ = (u32)(ea); RexMissHit(rex_ms_, rex_mea_); \
                                           REX_GUEST_VOLATILE T* const rex_mp_ = (REX_GUEST_VOLATILE T*)(base + rex_mea_ + REX_PHYS_HOST_OFFSET(rex_mea_)); \
                                           rex_ms_.silent += *rex_mp_ == rex_mv_; *rex_mp_ = rex_mv_; })
[[gnu::always_inline]] static inline void rex_miss_store_v_(const uint8_t* base, simde__m128i* p, simde__m128i v) {
  if ((size_t)((const uint8_t*)p - base) < 0x100002000ull) rex_miss_last->store = true;
  if (rex_miss_last->store && simde_mm_movemask_epi8(simde_mm_cmpeq_epi8(*p, v)) == 0xFFFF) ++rex_miss_last->silent;
  simde_mm_store_si128(p, v);
}
#define REX_MISS_(ea) ({ static RexMissSite rex_ms_{__FILE__, __LINE__}; const u32 rex_mea_ = (u32)(ea); \
                         RexMissHit(rex_ms_, rex_mea_); (size_t)rex_mea_ + REX_PHYS_HOST_OFFSET(rex_mea_); })
#undef REX_LOAD_U8
#undef REX_LOAD_U16
#undef REX_LOAD_U32
#undef REX_LOAD_U64
#define REX_LOAD_U8(x) (*(REX_GUEST_VOLATILE u8*)(base + REX_MISS_(x)))
#define REX_LOAD_U16(x) __builtin_bswap16(*(REX_GUEST_VOLATILE u16*)(base + REX_MISS_(x)))
#define REX_LOAD_U32(x) ({ static RexMissSite rex_ms_{__FILE__, __LINE__}; const u32 rex_mea_ = (u32)(x); \
                           RexMissHit(rex_ms_, rex_mea_); \
                           const u32 rex_mv_ = __builtin_bswap32(*(REX_GUEST_VOLATILE u32*)(base + rex_mea_ + REX_PHYS_HOST_OFFSET(rex_mea_))); \
                           RexMissLoaded(rex_ms_, rex_mea_, rex_mv_); rex_mv_; })
#define REX_LOAD_U64(x) __builtin_bswap64(*(REX_GUEST_VOLATILE u64*)(base + REX_MISS_(x)))
#undef REX_LOAD_D_U8
#undef REX_LOAD_D_U16
#undef REX_LOAD_D_U32
#undef REX_LOAD_D_U64
#define REX_LOAD_D_U8(r, d) REX_LOAD_U8((u32)(r) + (d))
#define REX_LOAD_D_U16(r, d) REX_LOAD_U16((u32)(r) + (d))
#define REX_LOAD_D_U32(r, d) REX_LOAD_U32((u32)(r) + (d))
#define REX_LOAD_D_U64(r, d) REX_LOAD_U64((u32)(r) + (d))
#undef REX_LOAD_D_U64_R
#undef REX_LOAD_D_U32_R
#define REX_LOAD_D_U64_R(r, d) REX_LOAD_D_U64(r, d)
#define REX_LOAD_D_U32_R(r, d) REX_LOAD_D_U32(r, d)
#undef REX_STORE_U8
#undef REX_STORE_U16
#undef REX_STORE_U32
#undef REX_STORE_U64
#define REX_STORE_U8(x, y) REX_MISS_STORE_(u8, , x, y)
#define REX_STORE_U16(x, y) REX_MISS_STORE_(u16, __builtin_bswap16, x, y)
#define REX_STORE_U32(x, y) REX_MISS_STORE_(u32, __builtin_bswap32, x, y)
#define REX_STORE_U64(x, y) REX_MISS_STORE_(u64, __builtin_bswap64, x, y)
#undef REX_STORE_D_U8
#undef REX_STORE_D_U16
#undef REX_STORE_D_U32
#undef REX_STORE_D_U64
#define REX_STORE_D_U8(r, d, y) REX_STORE_U8((u32)(r) + (d), y)
#define REX_STORE_D_U16(r, d, y) REX_STORE_U16((u32)(r) + (d), y)
#define REX_STORE_D_U32(r, d, y) REX_STORE_U32((u32)(r) + (d), y)
#define REX_STORE_D_U64(r, d, y) REX_STORE_U64((u32)(r) + (d), y)
#undef REX_RAW_ADDR
#define REX_RAW_ADDR(x) (base + REX_MISS_(x))
void RexMissPrefetch(uint32_t ea);
#undef REX_PREFETCH
void RexMissDcbt(RexMissSite& site, uint32_t ea);
#define REX_PREFETCH(x, write) ({ static RexMissSite rex_ms_{__FILE__, __LINE__}; RexMissDcbt(rex_ms_, (u32)(x) & ~127u); })
#define simde_mm_store_si128(p, v) rex_miss_store_v_(base, (simde__m128i*)(p), (v))
#endif
