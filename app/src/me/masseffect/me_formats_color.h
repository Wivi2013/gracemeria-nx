#pragma once

#include <rex/graphics/xenos.h>
#include <rex/math.h>
#include <rex/ui/vulkan/api.h>

#include <cstdint>
#include <cstring>

namespace masseffect::native {

inline VkFormat HostFormatTargetColor(uint32_t format) {
  using F = rex::graphics::xenos::ColorRenderTargetFormat;
  switch (F(format)) {
    case F::k_8_8_8_8:
    case F::k_8_8_8_8_GAMMA:
      return VK_FORMAT_R8G8B8A8_UNORM;
    case F::k_2_10_10_10:
    case F::k_2_10_10_10_AS_10_10_10_10:
      return VK_FORMAT_R16G16B16A16_SFLOAT;
    case F::k_2_10_10_10_FLOAT:
    case F::k_2_10_10_10_FLOAT_AS_16_16_16_16:
    case F::k_16_16_16_16_FLOAT:
      return VK_FORMAT_R16G16B16A16_SFLOAT;
    case F::k_16_16_FLOAT:
      return VK_FORMAT_R16G16_SFLOAT;
    case F::k_32_FLOAT:
      return VK_FORMAT_R32_SFLOAT;
    case F::k_32_32_FLOAT:
      return VK_FORMAT_R32G32_SFLOAT;
    default:
      return VK_FORMAT_UNDEFINED;
  }
}

inline VkFormat HostFormatResolved(uint32_t format) {
  using F = rex::graphics::xenos::ColorFormat;
  switch (F(format)) {
    case F::k_8_8_8_8:
    case F::k_8_8_8_8_A:
    case F::k_8_8_8_8_AS_16_16_16_16:
      return VK_FORMAT_R8G8B8A8_UNORM;
    case F::k_2_10_10_10:
    case F::k_2_10_10_10_AS_16_16_16_16:
      return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case F::k_16_16_16_16_FLOAT:
      return VK_FORMAT_R16G16B16A16_SFLOAT;
    case F::k_16_16_FLOAT:
      return VK_FORMAT_R16G16_SFLOAT;
    case F::k_32_FLOAT:
      return VK_FORMAT_R32_SFLOAT;
    case F::k_32_32_FLOAT:
      return VK_FORMAT_R32G32_SFLOAT;
    case F::k_8:
      return VK_FORMAT_R8_UNORM;
    case F::k_8_8:
      return VK_FORMAT_R8G8_UNORM;
    case F::k_16:
      return VK_FORMAT_R16_UNORM;
    case F::k_16_16:
      return VK_FORMAT_R16G16_UNORM;
    case F::k_16_16_16_16:
      return VK_FORMAT_R16G16B16A16_UNORM;
    case F::k_16_FLOAT:
      return VK_FORMAT_R16_SFLOAT;
    default:
      return VK_FORMAT_UNDEFINED;
  }
}

inline VkClearColorValue ClearValueColor(uint32_t format, uint64_t value) {
  using F = rex::graphics::xenos::ColorRenderTargetFormat;
  VkClearColorValue color{};
  switch (F(format)) {
    case F::k_2_10_10_10:
    case F::k_2_10_10_10_AS_10_10_10_10:
      for (uint32_t j = 0; j < 3; ++j) {
        color.float32[j] = float((value >> (j * 10)) & 0x3FF) * (1.0f / 0x3FF);
      }
      color.float32[3] = float((value >> 30) & 0x3) * (1.0f / 0x3);
      break;
    case F::k_2_10_10_10_FLOAT:
    case F::k_2_10_10_10_FLOAT_AS_16_16_16_16:
      for (uint32_t j = 0; j < 3; ++j) {
        color.float32[j] = rex::graphics::xenos::Float7e3To32(uint32_t(value >> (j * 10)) & 0x3FF);
      }
      color.float32[3] = float((value >> 30) & 0x3) * (1.0f / 0x3);
      break;
    case F::k_16_16_FLOAT:
    case F::k_16_16_16_16_FLOAT:
      for (uint32_t j = 0; j < 4; ++j) {
        color.float32[j] = rex::xenos_half_to_float(uint16_t(value >> (j * 16)));
      }
      break;
    case F::k_32_FLOAT:
    case F::k_32_32_FLOAT: {
      const uint32_t c[2] = {uint32_t(value), uint32_t(value >> 32)};
      std::memcpy(color.float32, c, sizeof(c));
      break;
    }
    default:
      for (uint32_t j = 0; j < 4; ++j) {
        color.float32[j] = float((value >> (j * 8)) & 0xFF) * (1.0f / 255.0f);
      }
      break;
  }
  return color;
}

}
