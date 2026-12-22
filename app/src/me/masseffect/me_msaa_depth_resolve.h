#pragma once

#include <cstdint>
#include <optional>

namespace me::native {

constexpr std::optional<uint32_t> SanitizeNative2xDepthCopySampleSelect(uint32_t raw) {
  if (raw > 7) return std::nullopt;
  return raw < 4 ? (raw & 1u) : 0u;
}

constexpr std::optional<uint32_t> Native2xDepthHostSample(uint32_t sanitized) {
  if (sanitized > 1) return std::nullopt;
  return sanitized ^ 1u;
}

}
