#pragma once

#include "renut_pch.h"

#if defined(SASRT_HOT_CARD_RUNS) && defined(REX_CARD_RUNS_GENERATED) && !defined(REX_STORE_CARDS_OFF)
#if defined(__SWITCH__)
extern "C" unsigned char rex_card_groups[];
#endif
#undef REX_CARD
#undef REX_CARD_RUN_DECL
#undef REX_CARD_FLUSH
#undef REX_GUEST_CAS_C
#if !defined(BLUR_CARD_RUN_ALL_PAGES)
#if !defined(REX_CARD_RANGE_PLAIN)
#define REX_CARD_NO_RUN 0u
[[gnu::always_inline]] static inline bool rex_card_page_read_(u32 page) {
  return page > 0x9FFFEu || page - 0x7EFFFu <= 0x1000u;
}
#else
#define REX_CARD_NO_RUN 0x100000u
[[gnu::always_inline]] static inline bool rex_card_page_read_(u32 page) {
  return page - 0x9FFFFu <= 0x60000u || page - 0x7EFFFu <= 0x1000u;
}
#endif
[[gnu::always_inline]] static inline void rex_card_mark_(uint8_t* base, u32 page) {
  REX_NX_CENSUS_IF(page != REX_CARD_NO_RUN, 26);
  if (rex_card_page_read_(page)) {
    u8* const card = (u8*)(base + page);
    REX_NX_CENSUS(33);
    REX_NX_CENSUS_IF(*card != 0, 34);
#if defined(SSASR_CARD_ASM_STORE) && defined(__aarch64__)
#if defined(__SWITCH__)
    if (*(volatile const u8*)card)
      __asm__ volatile("strb wzr, [%0]\n\tdmb ishst\n\tstrb wzr, [%1]" : : "r"(card), "r"(rex_card_groups + (page >> 6)));
#else
    if (*(volatile const u8*)card) __asm__ volatile("strb wzr, [%0]" : : "r"(card));
#endif
#else
    if (*card) {
#if defined(__SWITCH__) && !defined(REX_CARD_GROUP_PLAIN_ASM)
      *(volatile u8*)card = 0;
      __asm__ volatile("dmb ishst\n\tstrb wzr, [%0, %1]" : : "r"(rex_card_groups), "r"((uintptr_t)(page >> 6)));
#else
      *card = 0;
#if defined(__SWITCH__)
      __asm__ volatile("dmb ishst\n\tstrb wzr, [%1]" : : "m"(*card), "r"(rex_card_groups + (page >> 6)));
#endif
#endif
    }
#endif
  }
}
#ifndef REX_CARD_WINDOW_CHECK
#if defined(REX_CARD_WINDOW_LOOK)
extern "C" void RexCardWindowStore(unsigned ea) noexcept;
#define REX_CARD_WINDOW_CHECK(ea) ((void)(((u32)(ea) >> 24) == 0x7Fu ? RexCardWindowStore(ea) : (void)0))
#else
#define REX_CARD_WINDOW_CHECK(ea) ((void)0)
#endif
#endif
#if defined(REX_CARD_DIRECT)
[[gnu::always_inline]] static inline void rex_card_direct_(uint8_t* base, u32 ea) {
#if defined(REX_CARD_STRAIGHT)
  {
    const uint64_t page = uint64_t(ea) >> 12;
#elif defined(REX_CARD_BIT_TEST)
  REX_CARD_WINDOW_CHECK(ea);
  if (int32_t(ea) < 0) {
    const uint64_t page = uint64_t(ea) >> 12;
#else
  const uint64_t page = uint64_t(ea) >> 12;
  if (page >= 0x7F000u) {
#endif
    u8* const card = (u8*)(base + page);
    if (__builtin_expect(*(volatile const u8*)card != 0, 0)) {
#if defined(__SWITCH__)
#if defined(REX_QUIET_CARDS)
#if defined(__clang__)
      __asm__ volatile("adr x17, 1f\n\tb RexQuietCardMark_%w0\n1:" : : "r"(ea), "m"(*(const unsigned char(*)[0x100000000ull])base) : "x17");
#else
      __asm__ volatile("adr x17, 1f\n\tb RexQuietCardMark_%w0\n1:" : : "r"(ea), "m"(*(const unsigned char(*)[])base) : "x17");
#endif
#else
      *(volatile u8*)card = 0;
      __asm__ volatile("dmb ishst\n\tstrb wzr, [%0, %1]" : : "r"(rex_card_groups), "r"((uintptr_t)(ea >> 18)));
#endif
#else
      *card = 0;
#endif
    }
  }
}
#define REX_CARD_RUN_DECL [[maybe_unused]] u32 rex_card_run = REX_CARD_NO_RUN;
#define REX_CARD(ea) rex_card_direct_(base, (u32)(ea))
#define REX_CARD_FLUSH() ((void)0)
#if defined(REX_CARD_BIT_TEST)
#define REX_GUEST_CAS_C(ea, p, e, d) (rex_card_direct_(base, (u32)(ea)), REX_GUEST_CAS(p, e, d))
#else
#define REX_GUEST_CAS_C(ea, p, e, d) (rex_card_mark_(base, ((u32)(ea)) >> 12), REX_GUEST_CAS(p, e, d))
#endif
#else
#define REX_CARD_RUN_DECL [[maybe_unused]] u32 rex_card_run = REX_CARD_NO_RUN;
#if defined(REX_CARD_MARK_COLD)
[[gnu::noinline, gnu::cold]] static void rex_card_mark_cold_(uint8_t* base, u32 page) { rex_card_mark_(base, page); }
#define REX_CARD_MARK_PENDING_(run) \
  ((run) != REX_CARD_NO_RUN ? rex_card_mark_cold_(base, (run)) : (void)0)
#else
#define REX_CARD_MARK_PENDING_(run) rex_card_mark_(base, (run))
#endif
#if defined(__aarch64__) && !defined(REX_CARD_RUN_PLAIN_COMPARE)
[[gnu::always_inline]] static inline u32 rex_card_page_apart_(u32 ea) {
  u32 page;
  __asm__("lsr %w0, %w1, #12" : "=r"(page) : "r"(ea));
  return page;
}
#define REX_CARD(ea)                                                                                      \
  ((void)(__builtin_expect((((u32)(ea)) >> 12) != rex_card_run, 0)                                        \
              ? (REX_CARD_MARK_PENDING_(rex_card_run), rex_card_run = rex_card_page_apart_((u32)(ea)), 0)  \
              : 0))
#else
#define REX_CARD(ea)                                                                                      \
  ((void)((((u32)(ea)) >> 12) != rex_card_run                                                            \
              ? (REX_CARD_MARK_PENDING_(rex_card_run), rex_card_run = ((u32)(ea)) >> 12, 0)                \
              : 0))
#endif
#define REX_CARD_FLUSH() ((void)(REX_CARD_MARK_PENDING_(rex_card_run), rex_card_run = REX_CARD_NO_RUN))
#define REX_GUEST_CAS_C(ea, p, e, d) \
  (REX_CARD_FLUSH(), rex_card_mark_(base, ((u32)(ea)) >> 12), REX_GUEST_CAS(p, e, d))
#endif
#else
#define REX_CARD_RUN_DECL [[maybe_unused]] u32 rex_card_run = 0xFFFFFu;
#define REX_CARD(ea)                                                                                      \
  ((void)((((u32)(ea)) >> 12) != rex_card_run                                                            \
              ? ((rex_card_run != 0xFFFFFu ? (void)(*(u8*)(base + rex_card_run) = 0) : (void)0),          \
                 rex_card_run = ((u32)(ea)) >> 12, 0)                                                     \
              : 0))
#define REX_CARD_FLUSH() \
  ((void)(rex_card_run != 0xFFFFFu ? (*(u8*)(base + rex_card_run) = 0, rex_card_run = 0xFFFFFu, 0) : 0))
#define REX_GUEST_CAS_C(ea, p, e, d) \
  (REX_CARD_FLUSH(), (void)(*(u8*)(base + (((u32)(ea)) >> 12)) = 0), REX_GUEST_CAS(p, e, d))
#endif
#endif
