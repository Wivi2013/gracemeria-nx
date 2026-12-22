#include "me_native_system.h"
#include "cpu/banjo_enhancements.h"
#include "renut_engine/gpu/banjo_renut_select.h"
#include "renut_engine/gpu/banjo_shared_hooks.h"

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/memory.h>
#include <rex/system/kernel_state.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <thread>

REXCVAR_DEFINE_BOOL(masseffect_wait_blocking_ring, false, "Mass Effect",
                    "Native renderer: the game's D3D sleeps while waiting for the ring thread to advance "
                    "instead of spinning in sub_821FEBE0")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_notify_no_lock, false, "Mass Effect",
                    "Ring thread: NotifyRingProgress takes the progress mutex only when the game's D3D wait is "
                    "registered as sleeping (sequentially consistent handshake on both sides) instead of on every call "
                    "(one per fence write and per ring segment). Same wake-ups")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(masseffect_wait_ring_max_us, 2000, "Mass Effect",
                     "Native renderer: longest sleep per iteration of the game's D3D GPU wait, in microseconds")
    .range(100, 100000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace me::native {
namespace {

std::mutex g_progress_mutex;
std::condition_variable g_progress_cv;
std::atomic<uint32_t> g_progress{0};
std::atomic<int> g_waiting{0};

}

void NotifyRingProgress() {
  static const bool no_lock = REXCVAR_GET(masseffect_notify_no_lock);
  if (no_lock) {
    g_progress.fetch_add(1, std::memory_order_seq_cst);
    if (g_waiting.load(std::memory_order_seq_cst) <= 0) return;
    { std::lock_guard<std::mutex> lock(g_progress_mutex); }
    g_progress_cv.notify_all();
    return;
  }
  g_progress.fetch_add(1, std::memory_order_acq_rel);
  bool notify;
  {
    std::lock_guard<std::mutex> lock(g_progress_mutex);
    notify = g_waiting.load(std::memory_order_acquire) > 0;
  }
  if (notify) g_progress_cv.notify_all();
}

}

REXCVAR_DEFINE_BOOL(banjo_wait_blocking_ring, true, "Banjo",
                    "Native renderer: the game's D3D GPU waits (sub_82634740 and its six loops) sleep until the ring "
                    "thread advances instead of spinning. Same values seen by the game, less CPU")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace me::native {
namespace {

bool BlockingRingWait() {
  static const bool blocking =
      banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_wait_blocking_ring)) && Enabled();
  return blocking;
}

uint32_t LoadGuest32(uint32_t address) {
  uint32_t value;
  std::memcpy(&value, rex::system::kernel_state()->memory()->TranslateVirtual(address), sizeof(value));
  return __builtin_bswap32(value);
}

uint8_t LoadGuest8(uint32_t address) {
  return *rex::system::kernel_state()->memory()->TranslateVirtual(address);
}

}

void WaitRingProgress() {
  if (!BlockingRingWait()) {
    std::this_thread::yield();
  }
}

}

#if KATAMARI_BANJO_ADDRESS_HOOKS
REX_EXTERN(__imp__sub_82634740);
REX_HOOK_RAW(sub_82634740) {
  BANJO_RENUT_YIELD_SHARED(sub_82634740)
  using namespace me::native;
  if (BlockingRingWait()) {
    const uint32_t record = ctx.r3.u32;
    const uint32_t began = LoadGuest32(record + 20);
    thread_local uint32_t last_record = 0, last_began = 0;
    const bool repeat = record == last_record && began == last_began;
    last_record = record;
    last_began = began;
    const uint32_t device = LoadGuest32(record);
    if (repeat && device && !(LoadGuest8(device + 10941) & 0x02)) {
      static const auto max_wait = std::chrono::microseconds(REXCVAR_GET(masseffect_wait_ring_max_us));
      const uint32_t before = g_progress.load(std::memory_order_seq_cst);
      const uint32_t word = LoadGuest32(device + 10896);
      if (word && LoadGuest32(word) == LoadGuest32(record + 8)) {
        std::unique_lock<std::mutex> lock(g_progress_mutex);
        g_waiting.fetch_add(1, std::memory_order_seq_cst);
        g_progress_cv.wait_for(lock, max_wait,
                               [&] { return g_progress.load(std::memory_order_seq_cst) != before; });
        g_waiting.fetch_sub(1, std::memory_order_seq_cst);
      }
    }
  }
  __imp__sub_82634740(ctx, base);
}
#endif
