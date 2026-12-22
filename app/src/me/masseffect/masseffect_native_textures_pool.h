#pragma once

#include <rex/ui/vulkan/device.h>

#include <cstdint>
#include <string>
#include <vector>

namespace masseffect::native {

inline constexpr uint32_t kBlockPoolInvalid = UINT32_MAX;

inline constexpr uint64_t kUnitPoolBytes = 64ull * 1024ull;

struct PoolStateTextures {
  bool active = false;
  uint32_t memory_type = UINT32_MAX;
  uint32_t slabs = 0;
  uint64_t bytes_reserved = 0;
  uint64_t bytes_in_usage = 0;
  uint64_t bytes_free = 0;
  uint64_t bytes_greater_gap = 0;
  uint64_t live_textures = 0;
  uint64_t placed_textures = 0;
  uint64_t dedicated_textures = 0;
  uint64_t failed_gaps = 0;
  uint64_t slabs_in_hot = 0;
  uint64_t slabs_failed = 0;
};

class PoolTextures {
 public:
  PoolTextures() = default;
  ~PoolTextures();

  PoolTextures(const PoolTextures&) = delete;
  PoolTextures& operator=(const PoolTextures&) = delete;

  bool Start(const rex::ui::vulkan::VulkanDevice* vulkan_device, int32_t mb_cache_max);

  void Finish();

  bool Active() const { return active_; }

  bool Reserve(const VkMemoryRequirements& requirements, VkDeviceMemory& memory_out,
                VkDeviceSize& offset_out, uint32_t& block_out);

  void Release(uint32_t block);

  void PerFrame(uint64_t frame);

  void NoteDedicated() { ++dedicated_textures_; }

  PoolStateTextures State() const;

  std::string Summary() const;

 private:
  struct Slab {
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint32_t units = 0;
    uint32_t units_in_usage = 0;
    std::vector<uint64_t> busy;
    std::vector<uint32_t> long_value;
  };

  static constexpr uint64_t kSlackBytes = 8ull << 20;
  static constexpr uint64_t kFramesBetweenSlabs = 120;
  static constexpr uint32_t kMaxSlabs = 255;

  bool CreateSlab(bool in_hot);
  bool ChooseMemoryType(uint32_t& out_type, uint64_t& alignment_view_out) const;

  const rex::ui::vulkan::VulkanDevice* vulkan_device_ = nullptr;
  VkDevice device_ = VK_NULL_HANDLE;
  bool active_ = false;
  uint32_t memory_type_ = UINT32_MAX;
  uint64_t slab_bytes_ = 0;
  uint32_t slab_units_ = 0;
  uint32_t slabs_cap_ = 0;
  uint64_t last_growth_ = 0;
  std::vector<Slab> slabs_;

  uint64_t live_textures_ = 0;
  uint64_t placed_textures_ = 0;
  uint64_t dedicated_textures_ = 0;
  uint64_t failed_gaps_ = 0;
  uint64_t slabs_in_hot_ = 0;
  uint64_t slabs_failed_ = 0;
};

}
