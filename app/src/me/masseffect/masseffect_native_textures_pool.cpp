#include "masseffect_native_textures_pool.h"

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ui/vulkan/util.h>

#include <algorithm>
#include <string>

REXCVAR_DEFINE_BOOL(masseffect_native_textures_pool, true, "MASSEFFECT",
                    "Native renderer: textures take pieces of large memory blocks instead of making a "
                    "dedicated allocation each. On Horizon every dedicated allocation costs ~1.9 ms of CPU "
                    "(one nvMapCreate, TWO address reservations and TWO mappings), and the image does not "
                    "change. Turning it off goes back to one allocation per texture")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_INT32(masseffect_native_textures_pool_slab_mb, 32, "MASSEFFECT",
                     "Native renderer: size in MB of each large block of the texture pool. Larger = fewer "
                     "system allocations, but each new block costs a memset of that size")
    .range(4, 256)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace masseffect::native {
namespace {

uint32_t AlignTop(uint32_t value, uint32_t step) {
  if (step <= 1) {
    return value;
  }
  return ((value + step - 1) / step) * step;
}

bool BitBusy(const std::vector<uint64_t>& map, uint32_t i) {
  return ((map[i >> 6] >> (i & 63)) & 1ull) != 0ull;
}

bool FreeRange(const std::vector<uint64_t>& map, uint32_t start, uint32_t n,
                uint32_t& first_busy) {
  for (uint32_t i = start; i < start + n; ++i) {
    if (BitBusy(map, i)) {
      first_busy = i;
      return false;
    }
  }
  return true;
}

void MarkRange(std::vector<uint64_t>& map, uint32_t start, uint32_t n, bool busy) {
  for (uint32_t i = start; i < start + n; ++i) {
    if (busy) {
      map[i >> 6] |= 1ull << (i & 63);
    } else {
      map[i >> 6] &= ~(1ull << (i & 63));
    }
  }
}

bool SearchGap(const std::vector<uint64_t>& map, uint32_t total_units, uint32_t n,
                 uint32_t step, uint32_t& out_start) {
  if (n == 0 || n > total_units) {
    return false;
  }
  uint32_t start = 0;
  while (start + n <= total_units) {
    uint32_t busy = 0;
    if (FreeRange(map, start, n, busy)) {
      out_start = start;
      return true;
    }
    start = AlignTop(busy + 1, step);
  }
  return false;
}

uint32_t GreaterGap(const std::vector<uint64_t>& map, uint32_t total_units) {
  uint32_t best = 0;
  uint32_t actual = 0;
  for (uint32_t i = 0; i < total_units; ++i) {
    if (BitBusy(map, i)) {
      actual = 0;
    } else {
      ++actual;
      best = std::max(best, actual);
    }
  }
  return best;
}

}

PoolTextures::~PoolTextures() { Finish(); }

bool PoolTextures::ChooseMemoryType(uint32_t& out_type, uint64_t& alignment_view_out) const {
  const auto& dfn = vulkan_device_->functions();
  VkImageCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  info.imageType = VK_IMAGE_TYPE_2D;
  info.format = VK_FORMAT_R8G8B8A8_UNORM;
  info.extent = {256, 256, 1};
  info.mipLevels = 1;
  info.arrayLayers = 1;
  info.samples = VK_SAMPLE_COUNT_1_BIT;
  info.tiling = VK_IMAGE_TILING_OPTIMAL;
  info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

  VkImage sample = VK_NULL_HANDLE;
  if (dfn.vkCreateImage(device_, &info, nullptr, &sample) != VK_SUCCESS) {
    return false;
  }
  VkMemoryRequirements requirements{};
  dfn.vkGetImageMemoryRequirements(device_, sample, &requirements);
  dfn.vkDestroyImage(device_, sample, nullptr);

  const uint32_t type = rex::ui::vulkan::util::ChooseMemoryType(
      vulkan_device_->memory_types(), requirements.memoryTypeBits,
      rex::ui::vulkan::util::MemoryPurpose::kDeviceLocal);
  if (type == UINT32_MAX) {
    return false;
  }
  out_type = type;
  alignment_view_out = requirements.alignment;
  return true;
}

bool PoolTextures::Start(const rex::ui::vulkan::VulkanDevice* vulkan_device, int32_t mb_cache_max) {
  if (!REXCVAR_GET(masseffect_native_textures_pool)) {
    REXLOG_INFO("[native] texture pool (masseffect_native_textures_pool) = off; each texture will make its "
                "own dedicated allocation");
    return false;
  }
  if (vulkan_device == nullptr) {
    return false;
  }
  vulkan_device_ = vulkan_device;
  device_ = vulkan_device->device();

  uint64_t alignment_view = 0;
  if (!ChooseMemoryType(memory_type_, alignment_view)) {
    REXLOG_WARN("[native] texture pool: no valid device-local memory type; continuing with one "
                "dedicated allocation per texture");
    vulkan_device_ = nullptr;
    device_ = VK_NULL_HANDLE;
    return false;
  }

  const int32_t slab_mb = std::max<int32_t>(REXCVAR_GET(masseffect_native_textures_pool_slab_mb), 4);
  slab_bytes_ = uint64_t(slab_mb) << 20;
  slab_units_ = uint32_t(slab_bytes_ / kUnitPoolBytes);

  const int32_t mb_max = mb_cache_max > 0 ? mb_cache_max : 384;
  const int32_t mb_initial = std::clamp<int32_t>(mb_max / 2, 64, 256);
  const uint64_t bytes_cap = (uint64_t(mb_max) << 20) + slab_bytes_;
  slabs_cap_ = uint32_t(std::min<uint64_t>((bytes_cap + slab_bytes_ - 1) / slab_bytes_, kMaxSlabs));
  const uint32_t slabs_initial =
      uint32_t(std::min<uint64_t>(((uint64_t(mb_initial) << 20) + slab_bytes_ - 1) / slab_bytes_, slabs_cap_));

  active_ = true;
  for (uint32_t i = 0; i < slabs_initial; ++i) {
    if (!CreateSlab(false)) {
      break;
    }
  }
  if (slabs_.empty()) {
    REXLOG_WARN("[native] texture pool: could not create even one {} MB block; continuing with one "
                "dedicated allocation per texture",
                slab_mb);
    active_ = false;
    vulkan_device_ = nullptr;
    device_ = VK_NULL_HANDLE;
    return false;
  }

  REXLOG_INFO("[native] texture pool ON: {} blocks of {} MB prewarmed ({} MB), cap {} "
              "blocks ({} MB); memory type {}, unit {} KB, driver-requested alignment {} KB",
              slabs_.size(), slab_mb, (slabs_.size() * slab_bytes_) >> 20, slabs_cap_,
              (uint64_t(slabs_cap_) * slab_bytes_) >> 20, memory_type_, kUnitPoolBytes >> 10,
              alignment_view >> 10);
  return true;
}

bool PoolTextures::CreateSlab(bool in_hot) {
  if (!active_ || slabs_.size() >= slabs_cap_ || slabs_.size() >= kMaxSlabs) {
    return false;
  }
  VkMemoryAllocateInfo reserve{};
  reserve.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  reserve.allocationSize = slab_bytes_;
  reserve.memoryTypeIndex = memory_type_;

  VkDeviceMemory memory = VK_NULL_HANDLE;
  if (vulkan_device_->functions().vkAllocateMemory(device_, &reserve, nullptr, &memory) != VK_SUCCESS) {
    ++slabs_failed_;
    return false;
  }

  Slab slab;
  slab.memory = memory;
  slab.units = slab_units_;
  slab.busy.assign((slab_units_ + 63) / 64, 0ull);
  slab.long_value.assign(slab_units_, 0u);
  slabs_.push_back(std::move(slab));
  if (in_hot) {
    ++slabs_in_hot_;
    REXLOG_INFO("[native] texture pool: new block {} created during play; {} MB reserved so far",
                slabs_.size() - 1, (slabs_.size() * slab_bytes_) >> 20);
  }
  return true;
}

void PoolTextures::Finish() {
  if (device_ != VK_NULL_HANDLE) {
    const auto& dfn = vulkan_device_->functions();
    for (Slab& slab : slabs_) {
      if (slab.memory != VK_NULL_HANDLE) {
        dfn.vkFreeMemory(device_, slab.memory, nullptr);
      }
    }
  }
  slabs_.clear();
  active_ = false;
  vulkan_device_ = nullptr;
  device_ = VK_NULL_HANDLE;
}

bool PoolTextures::Reserve(const VkMemoryRequirements& requirements, VkDeviceMemory& memory_out,
                            VkDeviceSize& offset_out, uint32_t& block_out) {
  if (!active_) {
    return false;
  }
  if (((requirements.memoryTypeBits >> memory_type_) & 1u) == 0u) {
    return false;
  }
  if (requirements.size == 0) {
    return false;
  }

  const uint64_t units64 = (requirements.size + kUnitPoolBytes - 1) / kUnitPoolBytes;
  if (units64 > slab_units_) {
    ++failed_gaps_;
    return false;
  }
  const uint32_t units = uint32_t(units64);

  const uint64_t alignment = std::max<uint64_t>(requirements.alignment, kUnitPoolBytes);
  const uint32_t step = uint32_t(std::max<uint64_t>(1, alignment / kUnitPoolBytes));

  for (uint32_t s = 0; s < slabs_.size(); ++s) {
    Slab& slab = slabs_[s];
    uint32_t start = 0;
    if (!SearchGap(slab.busy, slab.units, units, step, start)) {
      continue;
    }
    MarkRange(slab.busy, start, units, true);
    slab.long_value[start] = units;
    slab.units_in_usage += units;

    memory_out = slab.memory;
    offset_out = VkDeviceSize(start) * kUnitPoolBytes;
    block_out = (s << 24) | start;
    ++live_textures_;
    ++placed_textures_;
    return true;
  }

  ++failed_gaps_;
  return false;
}

void PoolTextures::Release(uint32_t block) {
  if (block == kBlockPoolInvalid || !active_) {
    return;
  }
  const uint32_t s = block >> 24;
  const uint32_t start = block & 0x00FFFFFFu;
  if (s >= slabs_.size()) {
    REXLOG_ERROR("[native] texture pool: block {:08X} refers to a large block that does not exist", block);
    return;
  }
  Slab& slab = slabs_[s];
  if (start >= slab.units || slab.long_value[start] == 0u) {
    REXLOG_ERROR("[native] texture pool: block {:08X} was not the start of any allocation (double free?)",
                 block);
    return;
  }
  const uint32_t units = slab.long_value[start];
  MarkRange(slab.busy, start, units, false);
  slab.long_value[start] = 0u;
  slab.units_in_usage -= std::min(slab.units_in_usage, units);
  if (live_textures_ > 0) {
    --live_textures_;
  }
}

void PoolTextures::PerFrame(uint64_t frame) {
  if (!active_ || slabs_.size() >= slabs_cap_) {
    return;
  }
  if (frame < last_growth_ + kFramesBetweenSlabs) {
    return;
  }
  uint64_t free = 0;
  for (const Slab& slab : slabs_) {
    free += uint64_t(slab.units - slab.units_in_usage) * kUnitPoolBytes;
  }
  if (free >= kSlackBytes) {
    return;
  }
  last_growth_ = frame;
  CreateSlab(true);
}

PoolStateTextures PoolTextures::State() const {
  PoolStateTextures e;
  e.active = active_;
  e.memory_type = memory_type_;
  e.slabs = uint32_t(slabs_.size());
  e.bytes_reserved = uint64_t(slabs_.size()) * slab_bytes_;
  uint32_t greater = 0;
  for (const Slab& slab : slabs_) {
    e.bytes_in_usage += uint64_t(slab.units_in_usage) * kUnitPoolBytes;
    greater = std::max(greater, GreaterGap(slab.busy, slab.units));
  }
  e.bytes_free = e.bytes_reserved - e.bytes_in_usage;
  e.bytes_greater_gap = uint64_t(greater) * kUnitPoolBytes;
  e.live_textures = live_textures_;
  e.placed_textures = placed_textures_;
  e.dedicated_textures = dedicated_textures_;
  e.failed_gaps = failed_gaps_;
  e.slabs_in_hot = slabs_in_hot_;
  e.slabs_failed = slabs_failed_;
  return e;
}

std::string PoolTextures::Summary() const {
  if (!active_) {
    return std::string("texture pool off (") + std::to_string(dedicated_textures_) +
           " textures with a dedicated allocation)";
  }
  const PoolStateTextures e = State();
  const uint64_t frag = e.bytes_free > 0 ? 100u - (e.bytes_greater_gap * 100u / e.bytes_free) : 0u;
  return std::string("texture pool: ") + std::to_string(e.slabs) + " blocks (" +
         std::to_string(e.bytes_reserved >> 20) + " MB), " + std::to_string(e.bytes_in_usage >> 20) +
         " MB in use by " + std::to_string(e.live_textures) + " textures; free " +
         std::to_string(e.bytes_free >> 20) + " MB with the largest gap at " +
         std::to_string(e.bytes_greater_gap >> 20) + " MB (fragmentation " + std::to_string(frag) +
         " %); " + std::to_string(e.placed_textures) + " placed and " +
         std::to_string(e.dedicated_textures) + " on the dedicated path (" + std::to_string(e.failed_gaps) +
         " for lack of a gap); blocks created during play " + std::to_string(e.slabs_in_hot) + ", refused " +
         std::to_string(e.slabs_failed);
}

}
