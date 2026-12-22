#pragma once
/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2025 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <array>
#include <memory>

#include <rex/ui/vulkan/device.h>

namespace rex {
namespace ui {
namespace vulkan {

class UISamplers {
 public:
  static std::unique_ptr<UISamplers> Create(const VulkanDevice* vulkan_device);

  UISamplers(const UISamplers&) = delete;
  UISamplers& operator=(const UISamplers&) = delete;
  UISamplers(UISamplers&&) = delete;
  UISamplers& operator=(UISamplers&&) = delete;

  ~UISamplers();

  enum SamplerIndex {
    kSamplerIndexNearestRepeat,
    kSamplerIndexNearestClampToEdge,
    kSamplerIndexLinearRepeat,
    kSamplerIndexLinearClampToEdge,

    kSamplerCount,
  };

  const std::array<VkSampler, kSamplerCount>& samplers() const { return samplers_; }

 private:
  explicit UISamplers(const VulkanDevice* vulkan_device);

  const VulkanDevice* vulkan_device_;

  std::array<VkSampler, kSamplerCount> samplers_;
};

}
}
}
