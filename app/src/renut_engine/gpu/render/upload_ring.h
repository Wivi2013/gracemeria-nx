#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include <plume_render_interface.h>

namespace renut::gpu {

constexpr uint32_t kFloatConstantsUboBytes = 256 * 16 + 16 + 15 * 16;
constexpr uint32_t kSharedConstantsUboBytes = 1552;

struct UploadAllocation {
  plume::RenderBufferReference ref;
  void *cpu = nullptr;
  uint64_t gpu_address = 0;
  uint32_t size = 0;
  uint64_t chunk_size = 0;
  plume::RenderDescriptorSet *float_constants_set = nullptr;
  plume::RenderDescriptorSet *shared_constants_set = nullptr;
  explicit operator bool() const { return cpu != nullptr; }
};

class UploadRing {
public:
  static constexpr uint64_t kChunkSize = 16ull << 20;
  size_t CurrentChunk() const { return current_; }
  static constexpr uint32_t kTrimResets = 300;

  bool Init(plume::RenderDevice *device, const char *name, bool constant_sets = false, bool host_cached = false);
  void Publish();
  struct Range {
    plume::RenderBuffer *buffer;
    uint64_t begin, end;
  };
  void HandOff(std::vector<Range> &out);
  void Reset();
  static uint64_t Resets() { return s_resets_; }
  UploadAllocation Allocate(uint64_t size, uint64_t alignment = 256);
  UploadAllocation AllocateWithRoom(uint64_t size, uint64_t room, uint64_t alignment = 256);
  const plume::RenderBuffer *CurrentBuffer() const {
    return current_ < chunks_.size() ? chunks_[current_].buffer.get() : nullptr;
  }
  UploadAllocation BindUsedChunk(size_t index) const {
    if (index > current_ || index >= chunks_.size())
      return {};
    const Chunk &chunk = chunks_[index];
    UploadAllocation binding;
    binding.ref = plume::RenderBufferReference(chunk.buffer.get(), 0);
    binding.cpu = chunk.mapped;
    binding.gpu_address = chunk.address;
    binding.chunk_size = chunk.size;
    return binding;
  }
  bool FitsCurrent(uint64_t size, uint64_t alignment) const {
    alignment = alignment < 16 ? 16 : alignment;
    const uint64_t aligned = (offset_ + alignment - 1) & ~(alignment - 1);
    return current_ < chunks_.size() && aligned + size <= chunks_[current_].size;
  }
  UploadAllocation Upload(const void *data, uint64_t size, uint64_t alignment = 256);
  uint64_t Bytes() const;
  void SetReclaimCallback(std::function<void()> cb) { reclaim_fn_ = std::move(cb); }
  void SetFailInject(uint32_t every) { fail_inject_ = every; }

private:
  struct Chunk {
    std::unique_ptr<plume::RenderBuffer> buffer;
    uint8_t *mapped = nullptr;
    uint64_t size = 0;
    uint64_t address = 0;
    std::unique_ptr<plume::RenderDescriptorSet> float_constants_set, shared_constants_set;
    uint64_t written = 0, published = 0;
  };

  bool AddChunk(uint64_t min_size);

  plume::RenderDevice *device_ = nullptr;
  const char *name_ = "upload";
  bool constant_sets_ = false;
  bool host_cached_ = false;
  std::vector<Chunk> chunks_;
  size_t current_ = 0;
  uint64_t offset_ = 0;
  size_t window_chunks_ = 1;
  uint32_t window_resets_ = 0;
  static inline uint64_t s_resets_ = 1;
  std::function<void()> reclaim_fn_;
  uint32_t fail_inject_ = 0;
  uint64_t chunks_tried_ = 0;
};

}
