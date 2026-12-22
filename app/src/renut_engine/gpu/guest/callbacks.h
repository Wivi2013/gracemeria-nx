#pragma once

#include <atomic>
#include <cstdint>

#include <rex/types.h>

namespace renut::gpu {

void InsertCallback(u32 function, u32 context);

uint64_t LastCallback();

void RunReadyCallbacks();

extern std::atomic<int> g_hook_fast_paths;
bool HookFastPathsInit();
inline bool HookFastPathsOn() {
  const int v = g_hook_fast_paths.load(std::memory_order_relaxed);
  return v ? v > 0 : HookFastPathsInit();
}

}
