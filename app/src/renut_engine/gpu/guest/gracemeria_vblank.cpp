#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>

#include <rex/hook.h>
#include <rex/system/function_dispatcher.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>
#include <rex/system/xthread.h>
#include <rex/thread.h>

#include "renut_engine/gpu/banjo_renut_select.h"
#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/guest/guest_memory.h"
#include "renut_engine/gpu/log.h"

using namespace renut::gpu;

namespace {

constexpr u32 kDeviceOffsetVBlankCallback = 0x4090;
constexpr u32 kDeviceOffsetVBlankCount = 0x4094;
constexpr auto kPeriod = std::chrono::nanoseconds(1'000'000'000 / 60);

std::atomic<u32> g_device{0};
std::atomic<bool> g_started{false};
rex::system::object_ref<rex::system::XHostThread> g_thread;

int VBlankLoop() {
  using Clock = std::chrono::steady_clock;
  auto *kernel = REX_KERNEL_STATE();
  auto *thread = rex::system::XThread::GetCurrentThread();
  const u32 data = kernel->memory()->SystemHeapAlloc(12);
  if (!thread || !data)
    return 1;
  thread->SetActiveCpu(2);
  auto next = Clock::now() + kPeriod;
  for (;;) {
    const auto wait = std::chrono::duration_cast<std::chrono::microseconds>(next - Clock::now());
    if (wait.count() > 0)
      rex::thread::Sleep(wait);
    const auto now = Clock::now();
    if (now < next)
      continue;
    next = now - next > kPeriod * 8 ? now + kPeriod : next + kPeriod;
    const u32 device = g_device.load(std::memory_order_acquire);
    auto *count = GuestPtr<be_u32>(device + kDeviceOffsetVBlankCount);
    const auto *callback = GuestPtr<const be_u32>(device + kDeviceOffsetVBlankCallback);
    const auto *swaps = GuestPtr<const be_u32>(device + d3d::kDeviceOffsetSwapCount);
    auto *out = GuestPtr<be_u32>(data);
    if (!device || !count || !callback || !swaps || !out)
      continue;
    *count = u32(*count) + 1;
    const u32 function = *callback;
    if (!function)
      continue;
    out[0] = u32(*count);
    out[1] = u32(*swaps);
    out[2] = 0u;
    uint64_t args[] = {data};
    kernel->function_dispatcher()->ExecuteInterrupt(thread->thread_state(), function, args, 1);
  }
}

void D3DDevice_SetVerticalBlankCallback_hook(u32 device, u32 callback) {
  auto *slot = GuestPtr<be_u32>(device + kDeviceOffsetVBlankCallback);
  if (!device || !slot)
    return;
  *slot = callback;
  g_device.store(device, std::memory_order_release);
  RGPU_INFO("vertical-blank callback {:08X}, 60 a second", callback);
  if (callback && !g_started.exchange(true)) {
    g_thread = rex::system::object_ref<rex::system::XHostThread>(
        new rex::system::XHostThread(REX_KERNEL_STATE(), 128 * 1024, 0, [] { return VBlankLoop(); }));
    g_thread->set_name("D3D vertical blank");
    g_thread->Create();
  }
}

}

BANJO_RENUT_HOOK(sub_821F15A8, D3DDevice_SetVerticalBlankCallback_hook);
