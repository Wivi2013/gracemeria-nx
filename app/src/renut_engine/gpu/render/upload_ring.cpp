#include "renut_engine/gpu/render/upload_ring.h"
#include "renut_engine/gpu/render/upload_ring_sizes.h"

#include <algorithm>
#include <cstring>
#include <string>

#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/log.h"

#if defined(__SWITCH__)
#include <unistd.h>
extern "C" char *fake_heap_end;
#endif

namespace renut::gpu {

namespace {
bool HeapRoomShort() {
#if defined(__SWITCH__)
  const char *top = static_cast<const char *>(sbrk(0));
  const uint64_t room = (top && fake_heap_end > top) ? uint64_t(fake_heap_end - top) : 0;
  return room < (uint64_t(256) << 20);
#else
  return false;
#endif
}
constexpr uint32_t kShortHeapTrimResets = 30;
constexpr uint64_t kChunkGuard = 64ull << 10;
}

bool UploadRing::Init(plume::RenderDevice *device, const char *name, bool constant_sets, bool host_cached) {
  device_ = device;
  name_ = name;
  constant_sets_ = constant_sets;
  host_cached_ = host_cached;
  ++s_resets_;
  chunks_.clear();
  current_ = 0;
  offset_ = kChunkGuard;
  return AddChunk(kChunkSize);
}

bool UploadRing::AddChunk(uint64_t min_size) {
  const auto flags = plume::RenderBufferFlag::CONSTANT | plume::RenderBufferFlag::VERTEX |
                     plume::RenderBufferFlag::INDEX | plume::RenderBufferFlag::DEVICE_ADDRESSABLE |
                     (host_cached_ ? plume::RenderBufferFlag::HOST_CACHED : plume::RenderBufferFlag::NONE);
  auto try_create = [&](uint64_t bytes) {
    return device_->createBuffer(plume::RenderBufferDesc::UploadBuffer(bytes, flags));
  };
  uint64_t size = std::max(kChunkSize, min_size);
  const bool inject = fail_inject_ && ++chunks_tried_ % fail_inject_ == 0;
  const uint64_t full = size;
  auto try_sized = [&](uint64_t bytes) {
    return inject && bytes == full ? std::unique_ptr<plume::RenderBuffer>() : try_create(bytes);
  };
  auto buffer = try_sized(size);
  if (!buffer && reclaim_fn_) {
    reclaim_fn_();
    buffer = try_sized(size);
    if (!buffer && size > min_size) {
      uint64_t smaller[4];
      const size_t count = UploadChunkFallbacks(size, min_size, smaller);
      for (size_t i = 0; i < count && !buffer; ++i) {
        if (auto next = try_sized(smaller[i])) {
          size = smaller[i];
          buffer = std::move(next);
        }
      }
    }
  }
  if (inject && buffer) {
    static uint32_t injected = 0;
    if (injected++ < 8)
      RGPU_INFO("Upload ring '{}': dmc_upload_ring_fail_inject: the {}-byte chunk refused, {} bytes made after the "
                "reclaim", name_, full, size);
  }
  if (!buffer) {
    static uint32_t logged = 0;
    if (logged++ < 16)
      RGPU_ERROR("Upload ring '{}': createBuffer({} bytes, at least {}) failed", name_, size, min_size);
    return false;
  }
  void *mapped = buffer->map();
  if (!mapped) {
    RGPU_ERROR("Upload ring '{}': map failed", name_);
    return false;
  }
  buffer->setName(std::string(name_) + " #" + std::to_string(chunks_.size()));
  Chunk chunk;
  chunk.address = buffer->getDeviceAddress();
  chunk.mapped = static_cast<uint8_t *>(mapped);
  chunk.size = size;
  if (constant_sets_) {
    auto make_set = [&](uint32_t range) {
      plume::RenderDescriptorSetBuilder builder;
      builder.begin();
      builder.addConstantBufferDynamic(0);
      builder.end();
      std::unique_ptr<plume::RenderDescriptorSet> set = builder.create(device_);
      if (set)
        set->setBuffer(0, buffer.get(), range);
      return set;
    };
    chunk.float_constants_set = make_set(kFloatConstantsUboBytes);
    chunk.shared_constants_set = make_set(kSharedConstantsUboBytes);
    if (!chunk.float_constants_set || !chunk.shared_constants_set) {
      RGPU_ERROR("Upload ring '{}': constant descriptor sets failed", name_);
      return false;
    }
  }
  chunk.buffer = std::move(buffer);
  chunks_.push_back(std::move(chunk));
  return true;
}

void UploadRing::Reset() {
  ++s_resets_;
  window_chunks_ = std::max(window_chunks_, current_ + 1);
  ++window_resets_;
  if (window_resets_ >= banjo::renut_gpu::UploadTrimResets(kTrimResets, kFramesInFlight) ||
      (window_resets_ >= kShortHeapTrimResets && HeapRoomShort())) {
    if (chunks_.size() > window_chunks_)
      chunks_.resize(std::max<size_t>(window_chunks_, 1));
    window_chunks_ = 1;
    window_resets_ = 0;
  }
  current_ = 0;
  offset_ = kChunkGuard;
  for (Chunk &chunk : chunks_)
    chunk.written = chunk.published = kChunkGuard;
}

void UploadRing::Publish() {
  if (!host_cached_)
    return;
  for (size_t i = 0; i <= current_ && i < chunks_.size(); ++i) {
    Chunk &chunk = chunks_[i];
    if (chunk.written > chunk.published) {
      banjo::renut_gpu::CountRingPublished(chunk.written - chunk.published);
      const plume::RenderRange range(chunk.published, chunk.written);
      chunk.buffer->unmap(0, &range);
      chunk.published = chunk.written;
    }
  }
}

void UploadRing::HandOff(std::vector<Range> &out) {
  if (!host_cached_)
    return;
  for (size_t i = 0; i <= current_ && i < chunks_.size(); ++i) {
    Chunk &chunk = chunks_[i];
    if (chunk.written > chunk.published) {
      banjo::renut_gpu::CountRingPublished(chunk.written - chunk.published);
      out.push_back({chunk.buffer.get(), chunk.published, chunk.written});
      chunk.published = chunk.written;
    }
  }
}

uint64_t UploadRing::Bytes() const {
  uint64_t bytes = 0;
  for (const Chunk &chunk : chunks_)
    bytes += chunk.size;
  return bytes;
}

UploadAllocation UploadRing::Allocate(uint64_t size, uint64_t alignment) {
  UploadAllocation out;
  if (size == 0 || chunks_.empty())
    return out;
  alignment = std::max<uint64_t>(alignment, 16);
  for (;;) {
    Chunk &chunk = chunks_[current_];
    const uint64_t aligned = (offset_ + alignment - 1) & ~(alignment - 1);
    if (aligned + size <= chunk.size) {
      out.ref = plume::RenderBufferReference(chunk.buffer.get(), aligned);
      out.cpu = chunk.mapped + aligned;
      out.gpu_address = chunk.address ? chunk.address + aligned : 0;
      out.size = static_cast<uint32_t>(size);
      out.chunk_size = chunk.size;
      out.float_constants_set = chunk.float_constants_set.get();
      out.shared_constants_set = chunk.shared_constants_set.get();
      offset_ = aligned + size;
      chunk.written = offset_;
      return out;
    }
    if (current_ + 1 >= chunks_.size() && !AddChunk(size + kChunkGuard))
      return out;
    ++current_;
    offset_ = kChunkGuard;
  }
}

UploadAllocation UploadRing::AllocateWithRoom(uint64_t size, uint64_t room, uint64_t alignment) {
  UploadAllocation out;
  if (size == 0 || chunks_.empty())
    return out;
  room = std::max(room, size);
  alignment = std::max<uint64_t>(alignment, 16);
  for (;;) {
    Chunk &chunk = chunks_[current_];
    const uint64_t aligned = (offset_ + alignment - 1) & ~(alignment - 1);
    if (aligned + room <= chunk.size) {
      out.ref = plume::RenderBufferReference(chunk.buffer.get(), aligned);
      out.cpu = chunk.mapped + aligned;
      out.gpu_address = chunk.address ? chunk.address + aligned : 0;
      out.size = static_cast<uint32_t>(size);
      out.chunk_size = chunk.size;
      out.float_constants_set = chunk.float_constants_set.get();
      out.shared_constants_set = chunk.shared_constants_set.get();
      offset_ = aligned + size;
      chunk.written = offset_;
      return out;
    }
    if (current_ + 1 >= chunks_.size() && !AddChunk(room + kChunkGuard))
      return out;
    ++current_;
    offset_ = kChunkGuard;
  }
}

UploadAllocation UploadRing::Upload(const void *data, uint64_t size, uint64_t alignment) {
  UploadAllocation out = Allocate(size, alignment);
  if (out && data)
    std::memcpy(out.cpu, data, size);
  return out;
}

}
