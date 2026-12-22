#pragma once

#include <atomic>
#include <cstdint>

namespace me::native {

inline std::atomic<uint64_t> g_verify_differences{0};
inline std::atomic<uint64_t> g_verify_native_checks{0};

inline void VerifyDifference() { g_verify_differences.fetch_add(1, std::memory_order_relaxed); }

inline std::atomic<uint32_t> g_ab_off_target{0};

inline constexpr uint32_t kAbEdramAll = 10;
inline constexpr uint32_t kAbShaders21 = 40;
inline constexpr uint32_t kAbShaders25 = 55;
inline constexpr uint32_t kAbShaders26 = 70;
inline bool AbOn(uint32_t target) {
  const uint32_t off = g_ab_off_target.load(std::memory_order_relaxed);
  return off != target && !(off == kAbEdramAll && target >= 4 && target <= 9) &&
         !(off == kAbShaders21 && (target == 29 || (target >= 37 && target <= 39))) &&
         !(off == kAbShaders25 && target >= 49 && target <= 54) &&
         !(off == kAbShaders26 && target >= 56 && target <= 69);
}

}
