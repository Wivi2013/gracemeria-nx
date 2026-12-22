#pragma once

#include <atomic>
#include <cstdint>
#include <iterator>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/ppc/context.h>

#include "cpu/banjo_hot_common.h"
#if defined(REX_GUEST_TU) && defined(RENUT_FIXED_CTX) && defined(__SWITCH__) && defined(__GNUC__) && !defined(__clang__)
#define __restrict
#endif
#if __has_include("hot/rex_tiny.h")
#include "hot/rex_tiny.h"
#endif
#ifndef REX_TINY
#define REX_TINY(name) name
#endif

#if defined(SSASR_NO_AB)
#include "renut_engine/gpu/ssasr_no_ab.h"
#else
namespace banjo::renut_gpu {
extern std::atomic<int> g_ab_off;
}
#endif

namespace banjo::hot {

enum : uint8_t { kUninit = 0, kOff = 1, kOn = 2, kCount = 3, kDirect = 4 };

inline constexpr uint32_t kCtxSlots = 60;
inline constexpr uint32_t kCountdownBits = 20;
inline constexpr uint32_t kCountdownMask = (1u << kCountdownBits) - 1;

struct Hook {
  const char* name;
  const char* key;
  PPCFunc* orig;
  void (*native)(PPCContext&, uint8_t*);
  void (*native_logged)(PPCContext&, uint8_t*, Logged&);
  void (*reference_logged)(PPCContext&, uint8_t*, Logged&);
  void (*native_counted)(PPCContext&, uint8_t*);
  std::atomic<uint64_t>* hits;
  uint32_t hit_count;
  const CodeRange* code;
  uint32_t code_ranges;
  uint64_t code_hash;
  bool (*own)();
  uint32_t slot;
  const RegSkip* skip;
  bool bulk;
  Hook* next = nullptr;

  std::atomic<uint8_t> state{kUninit};
  uint32_t guard_calls = 0;
  uint32_t period = 1;
  bool verify = false;
  std::atomic<uint32_t> shared_counter{0};
  std::atomic<uint64_t> uses{0};
  std::atomic<uint64_t> compared{0};
  std::atomic<uint64_t> not_comparable{0};
  std::atomic<uint64_t> differences{0};
  std::atomic<uint64_t> not_repeated{0};
  std::atomic<uint64_t> prefix_equal{0};
  std::atomic<uint64_t> prefix_differ{0};
  std::atomic<uint64_t> prefix_not_repeated{0};

  Hook(const char* name_, const char* key_, PPCFunc* orig_, void (*native_)(PPCContext&, uint8_t*),
       void (*native_logged_)(PPCContext&, uint8_t*, Logged&), void (*reference_logged_)(PPCContext&, uint8_t*, Logged&),
       void (*native_counted_)(PPCContext&, uint8_t*), std::atomic<uint64_t>* hits_, uint32_t hit_count_,
       const CodeRange* code_, uint32_t code_ranges_, uint64_t code_hash_, bool (*own_)(), uint32_t slot_,
       const RegSkip* skip_, bool bulk_);
};

uint8_t InitHook(Hook& h, uint8_t* base);

void Check(Hook& h, PPCContext& ctx, uint8_t* base, uint32_t& counter);

void Counted(Hook& h, PPCContext& ctx, uint8_t* base);

void ForEachKey(void (*row)(void* user, const char* key, bool own), void* user);

void Report();

struct InPlaceCopy {
  const char* name;
  const char* key;
  bool on;
  bool bulk;
  bool (*own)();
  InPlaceCopy* next = nullptr;

  InPlaceCopy(const char* name_, const char* key_, bool on_, bool bulk_, bool (*own_)());
};

}

#if REX_PLATFORM_SWITCH
#define BANJO_HOT_COUNTED(ID) nullptr
#else
#define BANJO_HOT_COUNTED(ID) &n_##ID::NativeCounted
#endif

#ifndef BANJO_HOT_IN_PLACE
#define BANJO_HOT_IN_PLACE 0
#endif
#ifndef BANJO_HOT_GUARD_FORMS
#if BANJO_HOT_IN_PLACE
#define BANJO_HOT_GUARD_FORMS 0
#else
#define BANJO_HOT_GUARD_FORMS 1
#endif
#endif
#ifndef BANJO_HOT_NATIVE_SPEC
#if BANJO_HOT_IN_PLACE
#define BANJO_HOT_NATIVE_SPEC
#else
#define BANJO_HOT_NATIVE_SPEC [[gnu::noinline]]
#endif
#endif
#if BANJO_HOT_IN_PLACE && !defined(RENUT_HOT_COPIES_PLAIN_SECTION)
#if __has_include("hot/banjo_hot_cold.h")
#include "hot/banjo_hot_cold.h"
#endif
#define RENUT_COLD_PROBE() ~, 1
#define RENUT_COLD_SECOND_(a, b, ...) b
#define RENUT_COLD_TEST_(...) RENUT_COLD_SECOND_(__VA_ARGS__, 0, ~)
#define RENUT_COLD_IS(SYM) RENUT_COLD_TEST_(RENUT_COLD_##SYM)
#define RENUT_COLD_CAT_(a, b) a##b
#define RENUT_COLD_CAT(a, b) RENUT_COLD_CAT_(a, b)
#define RENUT_COLD_SECTION_0(SYM) extern "C" __attribute__((hot)) REX_FUNC(SYM);
#define RENUT_COLD_SECTION_1(SYM)
#define BANJO_HOT_COPY_SECTION(SYM) RENUT_COLD_CAT(RENUT_COLD_SECTION_, RENUT_COLD_IS(SYM))(SYM)
#else
#define BANJO_HOT_COPY_SECTION(SYM)
#endif
#ifndef BANJO_HOT_ROOT_SPEC
#if BANJO_HOT_IN_PLACE && !defined(RENUT_HOT_ROOT_STUB)
#define BANJO_HOT_ROOT_SPEC [[gnu::always_inline]] inline
#else
#define BANJO_HOT_ROOT_SPEC
#endif
#endif
#if BANJO_HOT_IN_PLACE && __has_include("hot/banjo_hot_options.h")
#include "hot/banjo_hot_options.h"
#if !defined(BANJO_HOT_NATIVE_SPEC_HEADERS)
#pragma message( \
    "BANJO_HOT_IN_PLACE: app/generated/hot predates port 81 (its copies keep [[gnu::noinline]]): run python tools/post_codegen.py")
#endif
#endif
#if BANJO_HOT_IN_PLACE && defined(BANJO_HOT_ENTRY_HEADERS)
#define BANJO_HOT_IN_PLACE_CALL(ID) banjo::hot::n_##ID::Entry(ctx, base)
#if !defined(RENUT_HOT_ROOT_STUB)
#define BANJO_HOT_ROOT_IN_SYMBOL 1
#endif
#else
#define BANJO_HOT_IN_PLACE_CALL(ID) banjo::hot::n_##ID::Native(ctx, base)
#endif
#if BANJO_HOT_GUARD_FORMS
#define BANJO_HOT_LOGGED(ID) &n_##ID::NativeLogged
#define BANJO_HOT_REFERENCE(ID) &n_##ID::ReferenceLogged
#else
#define BANJO_HOT_LOGGED(ID) nullptr
#define BANJO_HOT_REFERENCE(ID) nullptr
#endif

namespace banjo::hot {
extern std::atomic<bool> g_poison_dead;
void PoisonDead(PPCContext& ctx, const RegSkip& skip);
}
#define BANJO_HOT_POISON(ID)                                                    \
  do {                                                                          \
    if (banjo::hot::g_poison_dead.load(std::memory_order_relaxed)) [[unlikely]] \
      banjo::hot::PoisonDead(ctx, banjo::hot::n_##ID::kSkip);                   \
  } while (0)

#define BANJO_HOT_HOOK(SYM, ID, KEY, DEFAULT, SLOT, DESC) \
  BANJO_HOT_HOOK_EX(SYM, ID, KEY, DEFAULT, SLOT, DESC, false, "Banjo/Enhancements")
#define BANJO_HOT_HOOK_BULK(SYM, ID, KEY, DEFAULT, SLOT, DESC) \
  BANJO_HOT_HOOK_EX(SYM, ID, KEY, DEFAULT, SLOT, DESC, true, "Banjo/Bulk copies")

namespace banjo::hot {
template <auto NativeFn>
[[gnu::always_inline]] inline bool TryCustomOverride(PPCContext&, uint8_t*) {
  return false;
}
}

#if BANJO_HOT_IN_PLACE
#define BANJO_HOT_HOOK_EX(SYM, ID, KEY, DEFAULT, SLOT, DESC, BULK, CATEGORY)                                     \
  REXCVAR_DEFINE_BOOL(KEY, DEFAULT, CATEGORY, DESC " (not read: this build has the copies in place)")            \
      .lifecycle(rex::cvar::Lifecycle::kInitOnly);                                                               \
  REX_EXTERN(__imp__##SYM);                                                                                      \
  namespace banjo::hot {                                                                                         \
  InPlaceCopy g_in_place_##ID{#SYM, #KEY, DEFAULT, BULK, [] { return bool(REXCVAR_GET(KEY)); }};                 \
  }                                                                                                              \
  BANJO_HOT_COPY_SECTION(SYM)                                                                                    \
  REX_HOOK_RAW(SYM) {                                                                                            \
    REX_CTX_CHECK(ctx);                                                                  \
    if (banjo::hot::TryCustomOverride<&banjo::hot::n_##ID::Native>(ctx, base)) return;                           \
    if constexpr (DEFAULT)                                                                                       \
      BANJO_HOT_IN_PLACE_CALL(ID);                                                        \
    else                                                                                                         \
      __imp__##SYM(ctx, base);                                                                                   \
  }
#else
#define BANJO_HOT_HOOK_EX(SYM, ID, KEY, DEFAULT, SLOT, DESC, BULK, CATEGORY)                                     \
  REXCVAR_DEFINE_BOOL(KEY, DEFAULT, CATEGORY, DESC).lifecycle(rex::cvar::Lifecycle::kInitOnly);                  \
  REX_EXTERN(__imp__##SYM);                                                                                      \
  namespace banjo::hot {                                                                                         \
  Hook g_hook_##ID{#SYM, #KEY, &__imp__##SYM, &n_##ID::Native, BANJO_HOT_LOGGED(ID), BANJO_HOT_REFERENCE(ID),    \
                   BANJO_HOT_COUNTED(ID), n_##ID::g_hits, uint32_t(std::size(n_##ID::g_hits)), n_##ID::kCode,    \
                   uint32_t(std::size(n_##ID::kCode)), n_##ID::kCodeHash, [] { return bool(REXCVAR_GET(KEY)); }, \
                   SLOT, &n_##ID::kSkip, BULK};                                                                  \
  }                                                                                                              \
  REX_HOOK_RAW(SYM) {                                                                                            \
    if (banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) == 70) [[unlikely]] {                         \
      __imp__##SYM(ctx, base);                                                                                   \
      return;                                                                                                    \
    }                                                                                                            \
    if (banjo::hot::TryCustomOverride<&banjo::hot::n_##ID::Native>(ctx, base)) return;                           \
    banjo::hot::Hook& h = banjo::hot::g_hook_##ID;                                                               \
    uint8_t st = h.state.load(std::memory_order_relaxed);                                                        \
    if (st == banjo::hot::kDirect) [[likely]] {                                                                  \
      banjo::hot::n_##ID::Native(ctx, base);                                                                     \
      BANJO_HOT_POISON(ID);                                                                                      \
      return;                                                                                                    \
    }                                                                                                            \
    if (st != banjo::hot::kOn) [[unlikely]] {                                                                    \
      if (st == banjo::hot::kUninit) st = banjo::hot::InitHook(h, base);                                         \
      if (st == banjo::hot::kDirect) {                                                                           \
        banjo::hot::n_##ID::Native(ctx, base);                                                                   \
        return;                                                                                                  \
      }                                                                                                          \
      if (st == banjo::hot::kCount) {                                                                            \
        banjo::hot::Counted(h, ctx, base);                                                                       \
        return;                                                                                                  \
      }                                                                                                          \
      if (st != banjo::hot::kOn) {                                                                               \
        __imp__##SYM(ctx, base);                                                                                 \
        return;                                                                                                  \
      }                                                                                                          \
    }                                                                                                            \
    if constexpr ((SLOT) < banjo::hot::kCtxSlots) {                                                              \
      uint32_t& counter = ctx.host_counters[SLOT];                                                               \
      if ((counter & banjo::hot::kCountdownMask) == 0) [[unlikely]] {                                            \
        banjo::hot::Check(h, ctx, base, counter);                                                                \
        return;                                                                                                  \
      }                                                                                                          \
      --counter;                                                                                                 \
    } else {                                                                                                     \
      uint32_t counter = h.shared_counter.load(std::memory_order_relaxed);                                       \
      if ((counter & banjo::hot::kCountdownMask) == 0) [[unlikely]] {                                            \
        banjo::hot::Check(h, ctx, base, counter);                                                                \
        h.shared_counter.store(counter, std::memory_order_relaxed);                                              \
        return;                                                                                                  \
      }                                                                                                          \
      h.shared_counter.store(counter - 1, std::memory_order_relaxed);                                            \
    }                                                                                                            \
    banjo::hot::n_##ID::Native(ctx, base);                                                                       \
    BANJO_HOT_POISON(ID);                                                                                        \
  }
#endif
