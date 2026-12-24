#pragma once
#include <atomic>
#include <cstdint>

namespace rex::audio {

// Samples (48 kHz) given to the console's sound output since the start: it runs on while the game's own threads are
// stuck, and stops with the whole program (HOME menu, sleep).
inline std::atomic<uint64_t> g_played_samples{0};
inline int64_t PlayedUs() {
  return int64_t(g_played_samples.load(std::memory_order_relaxed) * 1000 / 48);
}

}
