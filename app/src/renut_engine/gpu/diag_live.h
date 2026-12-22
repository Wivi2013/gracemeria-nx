#pragma once
#include <cstdint>
#include <string>
#include <unordered_set>

namespace banjo::renut_gpu {
#if !defined(__SWITCH__)
struct DiagLive {
  std::unordered_set<uint64_t> skip;
  long log = 0, trace = 0;
  bool log_pending = false, trace_pending = false;
  uint64_t log_frame = 0;
  uint32_t show_va = 0;
  float show_gamma = 1.0f;
};
inline DiagLive g_diag_live;
bool DiagLiveOn();
void DiagLivePoll();
#else
constexpr bool DiagLiveOn() { return false; }
#endif
}
