#pragma once

#include <algorithm>
#include <cstdint>

namespace rex::kernel::xam::wsa_wait {

constexpr uint32_t kInfinite = 0xFFFFFFFFu;
constexpr uint32_t kWaitTimeout = 258;
constexpr uint32_t kWaitIoCompletion = 192;
constexpr uint32_t kWaitFailed = 0xFFFFFFFFu;
constexpr uint32_t kSliceMs = 10;

constexpr uint32_t kStatusAbandoned0 = 0x80, kStatusUserApc = 0xC0, kStatusAlerted = 0x101, kStatusTimeout = 0x102;

constexpr uint32_t NtWaitType(uint32_t wait_all) { return wait_all ? 0u : 1u; }

constexpr uint32_t SliceMs(bool forever, uint32_t left_ms) { return forever ? kSliceMs : std::min(left_ms, kSliceMs); }

struct Step {
  bool done = false;
  bool failed = false;
  uint32_t value = 0;
};

inline Step OnStatus(uint32_t status, bool forever, uint32_t& left_ms, uint32_t slice_ms) {
  if (status == kStatusTimeout) {
    if (!forever) {
      left_ms -= std::min(left_ms, slice_ms);
      if (left_ms == 0) return {true, false, kWaitTimeout};
    }
    return {};
  }
  if (status == kStatusAlerted || status == kStatusUserApc) return {true, false, kWaitIoCompletion};
  if (status & 0x80000000u) return {true, true, kWaitFailed};
  if (status < 64) return {true, false, status};
  if (status >= kStatusAbandoned0 && status < kStatusAbandoned0 + 64) return {true, false, status};
  return {true, false, 0};
}

}
