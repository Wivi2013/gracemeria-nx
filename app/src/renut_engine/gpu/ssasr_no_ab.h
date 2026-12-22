#pragma once
#include <atomic>

namespace banjo::renut_gpu {
struct NoAbWord {
  constexpr int load(std::memory_order = std::memory_order_seq_cst) const { return 0; }
};
inline constexpr NoAbWord g_ab_off{};
inline constexpr int g_ab_off_plain = 0;
}
