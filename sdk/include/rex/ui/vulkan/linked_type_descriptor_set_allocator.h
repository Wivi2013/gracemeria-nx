#pragma once
/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <vector>

#include <rex/assert.h>
#include <rex/ui/vulkan/device.h>

namespace rex {
namespace ui {
namespace vulkan {

class LinkedTypeDescriptorSetAllocator {
 public:
  explicit LinkedTypeDescriptorSetAllocator(const VulkanDevice* const vulkan_device,
                                            const VkDescriptorPoolSize* const descriptor_sizes,
                                            const uint32_t descriptor_size_count,
                                            const uint32_t descriptor_sets_per_page)
      : vulkan_device_(vulkan_device),
        descriptor_pool_sizes_(new VkDescriptorPoolSize[descriptor_size_count]),
        descriptor_pool_size_count_(descriptor_size_count),
        descriptor_sets_per_page_(descriptor_sets_per_page) {
    assert_not_null(vulkan_device);
    assert_not_zero(descriptor_size_count);
    assert_not_zero(descriptor_sets_per_page_);
#ifndef NDEBUG
    for (uint32_t i = 0; i < descriptor_size_count; ++i) {
      const VkDescriptorPoolSize& descriptor_size = descriptor_sizes[i];
      assert_not_zero(descriptor_size.descriptorCount);
      for (uint32_t j = 0; j < i; ++j) {
        assert_true(descriptor_sizes[j].type != descriptor_size.type);
      }
    }
#endif
    std::memcpy(descriptor_pool_sizes_.get(), descriptor_sizes,
                sizeof(VkDescriptorPoolSize) * descriptor_size_count);
  }
  LinkedTypeDescriptorSetAllocator(const LinkedTypeDescriptorSetAllocator& allocator) = delete;
  LinkedTypeDescriptorSetAllocator& operator=(const LinkedTypeDescriptorSetAllocator& allocator) =
      delete;
  ~LinkedTypeDescriptorSetAllocator() { Reset(); }

  void Reset();

  VkDescriptorSet Allocate(VkDescriptorSetLayout descriptor_set_layout,
                           const VkDescriptorPoolSize* descriptor_counts,
                           uint32_t descriptor_type_count);

 private:
  struct Page {
    VkDescriptorPool pool;
    std::unique_ptr<VkDescriptorPoolSize[]> descriptors_remaining;
    uint32_t descriptor_sets_remaining;
  };

  const VulkanDevice* vulkan_device_;

  std::unique_ptr<VkDescriptorPoolSize[]> descriptor_pool_sizes_;
  uint32_t descriptor_pool_size_count_;
  uint32_t descriptor_sets_per_page_;

  std::vector<VkDescriptorPool> pages_full_;
  std::multimap<uint32_t, Page> pages_usable_;
  Page page_usable_latest_ = {};
};

}
}
}
