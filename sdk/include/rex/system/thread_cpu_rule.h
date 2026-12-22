#pragma once

#include <cstdint>

namespace rex::system {

constexpr uint32_t kGuestHardwareThreads = 6;

inline int InheritedThreadCpu(bool on, uint8_t proc_mask, bool parent_is_guest, uint32_t parent_cpu) {
  if (!on || proc_mask != 0 || !parent_is_guest || parent_cpu >= kGuestHardwareThreads)
    return -1;
  return int(parent_cpu);
}

}
