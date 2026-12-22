#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>

#include <rex/platform.h>
#include <rex/system/xmemory.h>
#include <rex/ppc/context.h>

#if defined(__SWITCH__) && defined(__aarch64__) && !defined(REX_GLOBALS_VIA_GOT)
extern "C" __attribute__((visibility("hidden"))) unsigned char rex_card_groups[];
extern "C" __attribute__((visibility("hidden"))) unsigned char g_rex_atomic_legacy_barrier;
extern "C" __attribute__((visibility("hidden"))) unsigned char g_rex_guest_cas_seq_cst;
extern "C" __attribute__((visibility("hidden"))) unsigned char g_rex_site_cache_dirty;
namespace rex::memory {
extern "C" __attribute__((visibility("hidden"))) u8 rex_card_groups[0x4000];
}
namespace banjo::renut_gpu {
extern __attribute__((visibility("hidden"))) std::atomic<int> g_ab_off;
}
namespace banjo::hand {
extern __attribute__((visibility("hidden"))) uint8_t g_state[];
}
#endif

namespace banjo::hand {
void Count(uint32_t which, uint32_t n);
}

namespace banjo::hot {

struct RegSkip {
  uint32_t gpr;
  uint32_t fpr;
  uint64_t vr[2];
  uint8_t cr;
  bool ctr;
  bool xer;
};

inline uint32_t PhysOff(uint32_t a) {
#if REX_PLATFORM_WIN32 || (REX_PLATFORM_MAC && REX_ARCH_ARM64)
  return a >= 0xE0000000u ? 0x1000u : 0u;
#else
  (void)a;
  return 0u;
#endif
}
inline uint8_t* Raw(uint8_t* base, uint32_t a) { return base + a + PhysOff(a); }

struct Region {
  uint32_t addr;
  uint32_t len;
};

struct CodeRange {
  uint32_t address;
  uint32_t bytes;
};

struct WriteLog {
  struct Entry {
    uint32_t addr;
    uint32_t len;
    uint8_t old[16];
  };
  static constexpr uint32_t kMaxEntries = 1u << 22;
  Entry* entries = nullptr;
  uint32_t count = 0;
  uint32_t capacity = 0;
  uint8_t* base = nullptr;
  bool stopped = false;
  bool overflow = false;

  void Reset(uint8_t* guest_base) {
    base = guest_base;
    count = 0;
    stopped = overflow = false;
  }
  bool Grow();
  bool Note(uint32_t addr, uint32_t len) {
    if (stopped) [[unlikely]] return false;
    while (len) {
      const uint32_t n = len > 16 ? 16 : len;
      if (count == capacity && !Grow()) [[unlikely]] {
        stopped = overflow = true;
        return false;
      }
      Entry& e = entries[count++];
      e.addr = addr;
      e.len = n;
      std::memcpy(e.old, Raw(base, addr), n);
      addr += n;
      len -= n;
    }
    return true;
  }
  void RollBack() {
    for (uint32_t i = count; i-- > 0;) std::memcpy(Raw(base, entries[i].addr), entries[i].old, entries[i].len);
  }
};

#if !defined(BLUR_CARD_RUN_ALL_PAGES)
[[gnu::always_inline]] inline void CardPage(uint8_t* base, uint32_t page) {
#if defined(REX_CARD_BIT_TEST)
#if defined(REX_CARD_STRAIGHT)
  {
#else
  if (page >= 0x80000u) {
#endif
    uint8_t* const card = base + page;
    if (__builtin_expect(*(volatile const uint8_t*)card != 0, 0)) {
#if defined(__SWITCH__) && defined(REX_QUIET_CARDS)
#if defined(__clang__)
      __asm__ volatile("adr x17, 1f\n\tb RexQuietCardMark_%w0\n1:" : : "r"(page << 12), "m"(*(const unsigned char(*)[0x100000000ull])base) : "x17");
#else
      __asm__ volatile("adr x17, 1f\n\tb RexQuietCardMark_%w0\n1:" : : "r"(page << 12), "m"(*(const unsigned char(*)[])base) : "x17");
#endif
#else
      *(volatile uint8_t*)card = 0;
#if defined(__SWITCH__)
      __asm__ volatile("dmb ishst\n\tstrb wzr, [%0, %1]" : : "r"(rex::memory::rex_card_groups), "r"((uintptr_t)(page >> 6)));
#endif
#endif
    }
  }
  return;
#endif
#if !defined(REX_CARD_RANGE_PLAIN)
  if (page > 0x9FFFEu || page - 0x7EFFFu <= 0x1000u) {
#else
  if (page - 0x9FFFFu <= 0x60000u || page - 0x7EFFFu <= 0x1000u) {
#endif
    uint8_t* const card = base + page;
    if (*card) {
#if defined(__SWITCH__) && !defined(REX_CARD_GROUP_PLAIN_ASM)
      *(volatile uint8_t*)card = 0;
      __asm__ volatile("dmb ishst\n\tstrb wzr, [%0, %1]"
                       : : "r"(rex::memory::rex_card_groups), "r"((uintptr_t)(page >> 6)));
#else
      *card = 0;
#if defined(__SWITCH__)
      __asm__ volatile("dmb ishst\n\tstrb wzr, [%1]" : : "m"(*card), "r"(rex::memory::rex_card_groups + (page >> 6)));
#endif
#endif
    }
  }
}
[[gnu::always_inline]] inline void Card(uint8_t* base, uint32_t addr, uint32_t len) {
  if (!len) return;
  const uint64_t end = uint64_t(addr) + len - 1;
  const uint32_t first = addr >> 12;
  const uint32_t last = end > 0xFFFFFFFFull ? 0xFFFFFu : uint32_t(end >> 12);
  if ((__builtin_constant_p(len) && len <= 4096) || __builtin_expect(last - first <= 1, 1)) {
    CardPage(base, first);
    if (__builtin_expect(last != first, 0)) CardPage(base, last);
    return;
  }
  rex::memory::MarkStoreCardsAt(base, addr, len);
}
#else
[[gnu::always_inline]] inline void Card(uint8_t* base, uint32_t addr, uint32_t len) {
  rex::memory::MarkStoreCardsAt(base, addr, len);
}
#endif

struct Fast {
  [[gnu::always_inline]] constexpr bool Note(uint32_t, uint32_t) const { return true; }
  [[gnu::always_inline]] constexpr bool Stopped() const { return false; }
  [[gnu::always_inline]] constexpr bool Open() const { return false; }
  [[gnu::always_inline]] constexpr void Hit(uint32_t) const {}
  [[gnu::always_inline]] constexpr void Hand(uint32_t, uint32_t) const {}
};

struct Logged {
  WriteLog& log;
  bool Note(uint32_t addr, uint32_t len) { return log.Note(addr, len); }
  bool Stopped() const { return log.stopped; }
  bool Open() {
    log.stopped = true;
    return true;
  }
  [[gnu::always_inline]] constexpr void Hit(uint32_t) const {}
  [[gnu::always_inline]] constexpr void Hand(uint32_t, uint32_t) const {}
};

struct Counting {
  std::atomic<uint64_t>* hits;
  [[gnu::always_inline]] constexpr bool Note(uint32_t, uint32_t) const { return true; }
  [[gnu::always_inline]] constexpr bool Stopped() const { return false; }
  [[gnu::always_inline]] constexpr bool Open() const { return false; }
  void Hit(uint32_t block) { hits[block].fetch_add(1, std::memory_order_relaxed); }
  void Hand(uint32_t which, uint32_t n) { ::banjo::hand::Count(which, n); }
};

struct MemoSite {
  uint32_t addr = 0;
  std::atomic<uint64_t> calls{0}, repeats{0};
  uint64_t recent[8] = {};
  uint32_t next = 0;
  MemoSite* link = nullptr;
};
void MemoRegister(MemoSite* site, uint32_t addr);
[[gnu::always_inline]] inline void MemoNote(MemoSite& site, uint32_t addr, const PPCContext& ctx) {
  if (site.addr == 0) [[unlikely]] MemoRegister(&site, addr);
  uint64_t h = 0x9E3779B97F4A7C15ull;
  const uint64_t words[] = {ctx.r3.u64, ctx.r4.u64, ctx.r5.u64, ctx.r6.u64, ctx.r7.u64, ctx.r8.u64, ctx.r9.u64,
                            ctx.r10.u64, ctx.f1.u64, ctx.f2.u64, ctx.f3.u64, ctx.f4.u64, ctx.f5.u64, ctx.f6.u64,
                            ctx.f7.u64, ctx.f8.u64};
  for (uint64_t w : words) h = (h ^ w) * 0x100000001B3ull;
  site.calls.fetch_add(1, std::memory_order_relaxed);
  for (uint64_t r : site.recent)
    if (r == h) {
      site.repeats.fetch_add(1, std::memory_order_relaxed);
      return;
    }
  site.recent[site.next++ & 7] = h;
}

}

#if defined(REX_SSASR_MEMO_CENSUS) && !defined(__SWITCH__)
#define REX_SSASR_MEMO_NOTE(addr) \
  do { static ::banjo::hot::MemoSite rex_memo_site_; ::banjo::hot::MemoNote(rex_memo_site_, (addr), ctx); } while (0)
#else
#define REX_SSASR_MEMO_NOTE(addr) ((void)0)
#endif

#define BANJO_HOT_STORE_U8(x, y) (s.Note((u32)(x), 1) ? (void)(REX_STORE_U8(x, y)) : (void)0)
#define BANJO_HOT_STORE_U16(x, y) (s.Note((u32)(x), 2) ? (void)(REX_STORE_U16(x, y)) : (void)0)
#define BANJO_HOT_STORE_U32(x, y) (s.Note((u32)(x), 4) ? (void)(REX_STORE_U32(x, y)) : (void)0)
#define BANJO_HOT_STORE_U64(x, y) (s.Note((u32)(x), 8) ? (void)(REX_STORE_U64(x, y)) : (void)0)
#define BANJO_HOT_STORE_D_U8(r, d, y) (s.Note((u32)(r) + (u32)(d), 1) ? (void)(REX_STORE_D_U8(r, d, y)) : (void)0)
#define BANJO_HOT_STORE_D_U16(r, d, y) (s.Note((u32)(r) + (u32)(d), 2) ? (void)(REX_STORE_D_U16(r, d, y)) : (void)0)
#define BANJO_HOT_STORE_D_U32(r, d, y) (s.Note((u32)(r) + (u32)(d), 4) ? (void)(REX_STORE_D_U32(r, d, y)) : (void)0)
#define BANJO_HOT_STORE_D_U64(r, d, y) (s.Note((u32)(r) + (u32)(d), 8) ? (void)(REX_STORE_D_U64(r, d, y)) : (void)0)
#define BANJO_HOT_STORE_U8_C(x, y) (s.Note((u32)(x), 1) ? (void)(REX_STORE_U8(x, y), REX_CARD(x)) : (void)0)
#define BANJO_HOT_STORE_U16_C(x, y) (s.Note((u32)(x), 2) ? (void)(REX_STORE_U16(x, y), REX_CARD(x)) : (void)0)
#define BANJO_HOT_STORE_U32_C(x, y) (s.Note((u32)(x), 4) ? (void)(REX_STORE_U32(x, y), REX_CARD(x)) : (void)0)
#define BANJO_HOT_STORE_U64_C(x, y) (s.Note((u32)(x), 8) ? (void)(REX_STORE_U64(x, y), REX_CARD(x)) : (void)0)
#define BANJO_HOT_STORE_D_U8_C(r, d, y) \
  (s.Note((u32)(r) + (u32)(d), 1) ? (void)(REX_STORE_D_U8(r, d, y), REX_CARD((u32)(r) + (u32)(d))) : (void)0)
#define BANJO_HOT_STORE_D_U16_C(r, d, y) \
  (s.Note((u32)(r) + (u32)(d), 2) ? (void)(REX_STORE_D_U16(r, d, y), REX_CARD((u32)(r) + (u32)(d))) : (void)0)
#define BANJO_HOT_STORE_D_U32_C(r, d, y) \
  (s.Note((u32)(r) + (u32)(d), 4) ? (void)(REX_STORE_D_U32(r, d, y), REX_CARD((u32)(r) + (u32)(d))) : (void)0)
#define BANJO_HOT_STORE_D_U64_C(r, d, y) \
  (s.Note((u32)(r) + (u32)(d), 8) ? (void)(REX_STORE_D_U64(r, d, y), REX_CARD((u32)(r) + (u32)(d))) : (void)0)
#define BANJO_HOT_STORE_F32ANY(x, v) (s.Note((u32)(x), 4) ? (void)(REX_STORE_F32ANY(x, v)) : (void)0)
#define BANJO_HOT_STORE_D_F32ANY(r, d, v) \
  (s.Note((u32)(r) + (u32)(d), 4) ? (void)(REX_STORE_D_F32ANY(r, d, v)) : (void)0)
#define BANJO_HOT_STORE_F32ANY_C(x, v) (s.Note((u32)(x), 4) ? (void)(REX_STORE_F32ANY(x, v), REX_CARD(x)) : (void)0)
#define BANJO_HOT_STORE_D_F32ANY_C(r, d, v) \
  (s.Note((u32)(r) + (u32)(d), 4) ? (void)(REX_STORE_D_F32ANY(r, d, v), REX_CARD((u32)(r) + (u32)(d))) : (void)0)
#define BANJO_HOT_STORE_D_F64BE(r, d, f) (s.Note((u32)(r) + (u32)(d), 8) ? (void)(REX_STORE_D_F64BE(r, d, f)) : (void)0)
#define BANJO_HOT_STORE_D_F64BE_C(r, d, f) \
  (s.Note((u32)(r) + (u32)(d), 8) ? (void)(REX_STORE_D_F64BE(r, d, f), REX_CARD((u32)(r) + (u32)(d))) : (void)0)
#define BANJO_HOT_STORE_F32BE(x, f) (s.Note((u32)(x), 4) ? (void)(REX_STORE_F32BE(x, f)) : (void)0)
#define BANJO_HOT_STORE_F32BE_C(x, f) (s.Note((u32)(x), 4) ? (void)(REX_STORE_F32BE(x, f), REX_CARD(x)) : (void)0)
#define BANJO_HOT_STORE_D_F32BE(r, d, f) (s.Note((u32)(r) + (u32)(d), 4) ? (void)(REX_STORE_D_F32BE(r, d, f)) : (void)0)
#define BANJO_HOT_STORE_D_F32BE_C(r, d, f) \
  (s.Note((u32)(r) + (u32)(d), 4) ? (void)(REX_STORE_D_F32BE(r, d, f), REX_CARD((u32)(r) + (u32)(d))) : (void)0)
#ifndef REX_SFWD_LOOSE
#if defined(REX_SSASR_FWD_LOOSE)
#define REX_SFWD_LOOSE(stored, load) (stored)
#else
#define REX_SFWD_LOOSE(stored, load) (load)
#endif
#endif
#ifndef REX_PREFETCH_GUEST
#if defined(SASRT_HOT_PREFETCH_OFF)
#define REX_PREFETCH_GUEST(a) ((void)0)
#else
#define REX_PREFETCH_GUEST(a) __builtin_prefetch(REX_RAW_ADDR((u32)(a)))
#endif
#endif
#ifndef REX_CARD_RUN_DECL
#define REX_CARD_RUN_DECL [[maybe_unused]] uint32_t rex_card_run = 0;
#endif
#ifndef REX_CARD_FLUSH
#define REX_CARD_FLUSH() ((void)0)
#endif
