#pragma once

#include <algorithm>
#include <cstdint>

namespace rex::input {

constexpr int32_t kThrottleDeadZone = 32767 * 6 / 100;

constexpr uint8_t ThrottleFromStickX(int32_t x) {
  const int32_t c = std::min<int32_t>(x, 32767);
  const int32_t t = c > kThrottleDeadZone ? (c - kThrottleDeadZone) * 255 / (32767 - kThrottleDeadZone) : 0;
  return static_cast<uint8_t>(std::clamp<int32_t>(t, 0, 255));
}

constexpr uint8_t ThrottleTrigger(uint8_t current, int32_t stick_x) {
  return std::max<uint8_t>(current, ThrottleFromStickX(stick_x));
}

}
