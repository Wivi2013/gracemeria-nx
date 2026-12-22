/**
 * @file        kernel/crt/memory.cpp
 *
 * @brief       Native memory operation hooks -- replaces recompiled PPC
 *              implementations of memcpy, memmove, memset, etc.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 * @license     BSD 3-Clause License
 */
#include <atomic>
#include <rex/latched_switch.h>
#include <cstdint>
#include <cstring>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/system/xmemory.h>

REXCVAR_DEFINE_BOOL(crt_xmemcpy_as_memmove, false, "Kernel",
                    "tw2de_nx (exact): the native XMemCpy (rexcrt_XMemCpy, which a game maps its own block copy to) "
                    "is a memmove: a game's forward block copy may be called with overlapping ranges, which memcpy "
                    "leaves undefined. false: memcpy, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(dmc_crt_cards_after_write, false, "Kernel",
                    "dmc_devil-nx: the CRT memory hooks (memcpy, memmove, memset, XMemCpy, XMemSet and kin) mark their "
                    "store cards after writing, behind a store barrier, so a render-thread check during the copy cannot "
                    "leave Renut's cached copy of the old bytes proven. false: the cards first, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex::kernel::crt {

using rex::memory::MarkStoreCardsHost;

static std::atomic<int8_t> g_cards_after_write{-1};
static inline bool CardsAfterWrite() {
  int8_t v = g_cards_after_write.load(std::memory_order_relaxed);
  if (v < 0) {
    v = REXCVAR_GET(dmc_crt_cards_after_write) ? 1 : 0;
    g_cards_after_write.store(v, std::memory_order_relaxed);
  }
  return v != 0;
}

static inline void MarkStoreCardsAfterWrite(const void* dst, size_t n) {
  if (!n) return;
#if defined(__aarch64__)
  __asm__ volatile("dmb ishst" ::: "memory");
#else
  std::atomic_thread_fence(std::memory_order_release);
#endif
  MarkStoreCardsHost(dst, n);
}

static void* native_memcpy(void* dst, const void* src, size_t n) {
  if (CardsAfterWrite()) {
    void* r = std::memcpy(dst, src, n);
    MarkStoreCardsAfterWrite(dst, n);
    return r;
  }
  MarkStoreCardsHost(dst, n);
  return std::memcpy(dst, src, n);
}

static void* native_memmove(void* dst, const void* src, size_t n) {
  if (CardsAfterWrite()) {
    void* r = std::memmove(dst, src, n);
    MarkStoreCardsAfterWrite(dst, n);
    return r;
  }
  MarkStoreCardsHost(dst, n);
  return std::memmove(dst, src, n);
}

static void* native_memset(void* dst, int val, size_t n) {
  if (CardsAfterWrite()) {
    void* r = std::memset(dst, val, n);
    MarkStoreCardsAfterWrite(dst, n);
    return r;
  }
  MarkStoreCardsHost(dst, n);
  return std::memset(dst, val, n);
}

static void* native_memchr(const void* ptr, int val, size_t n) {
  return const_cast<void*>(std::memchr(ptr, val, n));
}

static void* native_XMemCpy(void* dst, const void* src, size_t n) {
  if (CardsAfterWrite()) {
    static std::atomic<int8_t> as_memmove_after_latch{0};
    const bool as_memmove_after = ::rex::LatchedFlag(as_memmove_after_latch, [&] { return bool(REXCVAR_GET(crt_xmemcpy_as_memmove)); });
    void* r = as_memmove_after ? std::memmove(dst, src, n) : std::memcpy(dst, src, n);
    MarkStoreCardsAfterWrite(dst, n);
    return r;
  }
  MarkStoreCardsHost(dst, n);
  static std::atomic<int8_t> as_memmove_latch{0};
  const bool as_memmove = ::rex::LatchedFlag(as_memmove_latch, [&] { return bool(REXCVAR_GET(crt_xmemcpy_as_memmove)); });
  if (as_memmove)
    return std::memmove(dst, src, n);
  return std::memcpy(dst, src, n);
}

static void* native_XMemSet(void* dst, int val, size_t n) {
  if (CardsAfterWrite()) {
    void* r = std::memset(dst, val, n);
    MarkStoreCardsAfterWrite(dst, n);
    return r;
  }
  MarkStoreCardsHost(dst, n);
  return std::memset(dst, val, n);
}

static void* native_XMemSet128(void* dst, int val, size_t n) {
  if (CardsAfterWrite()) {
    void* r = std::memset(dst, val, n);
    MarkStoreCardsAfterWrite(dst, n);
    return r;
  }
  MarkStoreCardsHost(dst, n);
  return std::memset(dst, val, n);
}

static void* native_memset_vmx(void* dst, int val, size_t n) {
  if (CardsAfterWrite()) {
    void* r = std::memset(dst, val, n);
    MarkStoreCardsAfterWrite(dst, n);
    return r;
  }
  MarkStoreCardsHost(dst, n);
  return std::memset(dst, val, n);
}

static int native_memcpy_s(void* dst, size_t dstsz, const void* src, size_t count) {
  if (!dst || !src || count > dstsz)
    return 22;
  if (CardsAfterWrite()) {
    std::memcpy(dst, src, count);
    MarkStoreCardsAfterWrite(dst, count);
    return 0;
  }
  MarkStoreCardsHost(dst, count);
  std::memcpy(dst, src, count);
  return 0;
}

static int native_memmove_s(void* dst, size_t dstsz, const void* src, size_t count) {
  if (!dst || !src || count > dstsz)
    return 22;
  if (CardsAfterWrite()) {
    std::memmove(dst, src, count);
    MarkStoreCardsAfterWrite(dst, count);
    return 0;
  }
  MarkStoreCardsHost(dst, count);
  std::memmove(dst, src, count);
  return 0;
}

}

REX_HOOK(rexcrt_memcpy, rex::kernel::crt::native_memcpy)
REX_HOOK(rexcrt_memmove, rex::kernel::crt::native_memmove)
REX_HOOK(rexcrt_memset, rex::kernel::crt::native_memset)
REX_HOOK(rexcrt_memchr, rex::kernel::crt::native_memchr)
REX_HOOK(rexcrt_XMemCpy, rex::kernel::crt::native_XMemCpy)
REX_HOOK(rexcrt_XMemSet, rex::kernel::crt::native_XMemSet)
REX_HOOK(rexcrt_XMemSet128, rex::kernel::crt::native_XMemSet128)
REX_HOOK(rexcrt_memset_vmx, rex::kernel::crt::native_memset_vmx)
REX_HOOK(rexcrt_memcpy_s, rex::kernel::crt::native_memcpy_s)
REX_HOOK(rexcrt_memmove_s, rex::kernel::crt::native_memmove_s)
