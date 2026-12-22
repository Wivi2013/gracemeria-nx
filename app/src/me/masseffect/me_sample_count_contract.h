#pragma once

#include <cstdint>
#include <span>

namespace me::native {

constexpr bool IsSupportedHardwareSampleCount(uint32_t count) {
  return count == 1 || count == 2 || count == 4;
}

constexpr bool IsSingleSample(uint32_t count) {
  return count == 1;
}

constexpr uint32_t CommonHardwareSampleCount(std::span<const uint32_t, 5> attachments) {
  uint32_t common = 0;
  for (uint32_t count : attachments) {
    if (!count) continue;
    if (!IsSupportedHardwareSampleCount(count) || (common && common != count)) return 0;
    common = count;
  }
  return common;
}

constexpr bool IsHardwareSampleCountSupportedByMask(uint32_t count, uint32_t mask) {
  return IsSupportedHardwareSampleCount(count) && (mask & count) == count;
}

constexpr bool CanCopyImageSamples(uint32_t source, uint32_t destination) {
  return IsSupportedHardwareSampleCount(source) && source == destination;
}

constexpr bool CanBlitImageSamples(uint32_t source, uint32_t destination) {
  return IsSingleSample(source) && IsSingleSample(destination);
}

constexpr bool CanBufferImageTransferSamples(uint32_t image) {
  return IsSingleSample(image);
}

}
