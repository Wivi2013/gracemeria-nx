#include "renut_engine/gpu/guest/callbacks.h"

#include <atomic>
#include <deque>
#include <mutex>
#include <vector>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/ppc.h>
#include <rex/kernel/guest_block_hook.h>
#include <rex/system/xthread.h>

#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/render/textures.h"
#include "renut_engine/gpu/banjo_renut_checks.h"

REXCVAR_DEFINE_BOOL(banjo_renut_callbacks_fast, true, "Banjo/Enhancements",
                    "Renut's renderer: every draw, clear and resolve hook first runs the guest's GPU callbacks the "
                    "render thread has reached; with none waiting (nearly always) it returns without "
                    "taking the two locks it took to find that out. Off: the locks every time")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_callbacks_at_waits, true, "Banjo/Renut",
                    "Renut's renderer: a game thread entering a kernel wait or a sleep first runs the GPU callbacks "
                    "(D3DDevice_InsertCallback) the render thread has reached, as the console's GPU interrupt would; "
                    "off: only Renut's D3D hooks run them")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu {

namespace {

struct Callback {
  uint64_t seq = 0;
  u32 function = 0;
  u32 context = 0;
};

std::mutex g_mutex;
std::deque<Callback> g_callbacks;
uint64_t g_last_seq = 0;
bool g_running = false;
std::atomic<size_t> g_waiting{0};
void SetWaitingLocked() {
  g_waiting.store(g_callbacks.size(), std::memory_order_release);
  rex::kernel::SetWaitGate(rex::kernel::kWaitGateCallbacks, !g_callbacks.empty());
}

}

void InsertCallback(u32 function, u32 context) {
  static std::once_flag wait_hook_once;
  std::call_once(wait_hook_once, [] {
    if (REXCVAR_GET(banjo_renut_callbacks_at_waits))
      rex::system::SetGuestWaitHook(&RunReadyCallbacks);
  });
  uint64_t seq;
  {
    std::lock_guard lock(g_mutex);
    seq = ++g_last_seq;
    g_callbacks.push_back({seq, function, context});
    SetWaitingLocked();
  }
  banjo::renut_gpu::checks::QueueKickFlush();
  render_thread::QueueCallbackMarker(seq);
}

uint64_t LastCallback() {
  std::lock_guard lock(g_mutex);
  return g_last_seq;
}

std::atomic<int> g_hook_fast_paths{0};

bool HookFastPathsInit() {
  const bool on = REXCVAR_GET(banjo_renut_callbacks_fast);
  g_hook_fast_paths.store(on ? 1 : -1, std::memory_order_relaxed);
  return on;
}

void RunReadyCallbacks() {
  if (HookFastPathsOn() && g_waiting.load(std::memory_order_relaxed) == 0)
    return;
  const uint64_t reached = render_thread::CallbacksReached();
  std::vector<Callback> ready;
  {
    std::lock_guard lock(g_mutex);
    if (g_running || g_callbacks.empty() || g_callbacks.front().seq > reached)
      return;
    while (!g_callbacks.empty() && g_callbacks.front().seq <= reached) {
      ready.push_back(g_callbacks.front());
      g_callbacks.pop_front();
    }
    SetWaitingLocked();
    g_running = true;
  }
  for (const Callback &callback : ready) {
    PPCFunc *function = rex::runtime::ResolveIndirectFunction(callback.function);
    if (!function) {
      RGPU_ERROR("InsertCallback: no guest function at {:08X}", callback.function);
      continue;
    }
    rex::ppc::GuestToHostFunction<void>(function, callback.context);
  }
  {
    std::lock_guard lock(g_mutex);
    g_running = false;
  }
  render_thread::CallbacksRun(ready.back().seq);
}

}
