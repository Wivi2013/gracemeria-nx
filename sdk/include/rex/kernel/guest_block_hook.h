#pragma once

#include <atomic>
#include <cstdint>

namespace rex::kernel {

inline std::atomic<void (*)()> g_guest_block_hook{nullptr};

inline void SetGuestBlockHook(void (*hook)()) {
  g_guest_block_hook.store(hook, std::memory_order_relaxed);
}

[[gnu::always_inline]] inline void RunGuestBlockHook() {
  if (void (*hook)() = g_guest_block_hook.load(std::memory_order_relaxed)) [[unlikely]]
    hook();
}

enum : uint32_t {
  kWaitGateNotReady = 1u << 31,
  kWaitGateCensus = 1u << 30,
  kWaitGateNotes = 1u << 29,
  kWaitGateTerminate = 1u << 28,
  kWaitGateCallbacks = 1u << 27,
  kWaitGateGeneration = 0x00FFFFFFu,
};
inline std::atomic<uint32_t> g_wait_gate{kWaitGateNotReady | 1u};

inline void SetWaitGate(uint32_t reason, bool on) {
  if (on)
    g_wait_gate.fetch_or(reason, std::memory_order_seq_cst);
  else
    g_wait_gate.fetch_and(~reason, std::memory_order_seq_cst);
}
inline void NextWaitGateGeneration() {
  uint32_t g = g_wait_gate.load(std::memory_order_relaxed), n;
  do {
    n = (g + 1u) & kWaitGateGeneration;
    n = (g & ~kWaitGateGeneration) | (n ? n : 1u);
  } while (!g_wait_gate.compare_exchange_weak(g, n, std::memory_order_seq_cst, std::memory_order_relaxed));
}

}
