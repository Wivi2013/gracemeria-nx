#pragma once
#include <atomic>

#include <string>

#include <rex/types.h>

#include "renut_engine/gpu/render/draw.h"
#include "renut_engine/gpu/guest/guest_memory.h"

namespace renut::gpu {

[[gnu::always_inline]] inline bool IsRecordingCommandBuffer(u32 device_va) {
  if constexpr (d3d::kDeviceOffsetCommandBuffer == 0)
    return false;
  const auto *word = GuestPtr<const be_u32>(device_va + d3d::kDeviceOffsetCommandBuffer);
  return word && u32(*word) != 0;
}

u32 LastBindingOf(u32 shader_va);
extern std::atomic<uint32_t> g_last_binding_gen;
void NoteDrawBindingsChanged();
void ApplyBindingLocked(u32 id);

void BeginRecording(u32 device_va, u32 command_buffer_va);

void RecordDraw(u32 device_va, const DrawCall &call, u32 up_vertex_bytes, u32 up_index_bytes);

void RecordDeferredDraw(u32 device_va, const DrawCall &call, const u8 *scratch, u32 bytes,
                        const u8 *index_scratch = nullptr, u32 index_bytes = 0);

void RecordClear(u32 device_va, u32 flags, const ClearRect *rect, const float color[4],
                 float depth, u32 stencil);

void RecordResolve(u32 device_va, u32 flags, const ClearRect *source_rect, u32 dest_texture_va,
                   i32 dest_x, i32 dest_y, u32 dest_level, u32 dest_slice,
                   const float clear_color[4], float clear_depth, u32 clear_stencil);

void RecordRun(u32 device_va, u32 command_buffer_va);
std::string ReplayRepeatCensusReport();
std::string PacketCensusReport();
std::string StateSourceReport();
std::string RecordLockReport();

void FlushRecordedVertices(u32 device_va);
extern std::atomic<u32> *const g_recorded_pending_by_device;
inline bool RecordedVerticesNoneFor(u32 device_va) {
  return g_recorded_pending_by_device[(device_va * 2654435761u) >> 26].load(std::memory_order_relaxed) == 0;
}

void QueueRunCommandBuffer(u32 device_va, u32 command_buffer_va);

void ReleaseCommandBuffer(u32 command_buffer_va);

void ReleaseSpareBuffersWhenHeapShort();
void ReleaseSpareBuffersNow();

struct CommandBufferMemory {
  size_t recorded_bytes = 0;
  size_t recorded = 0;
  size_t spare_bytes = 0;
  size_t spare = 0;
  size_t live = 0;
};
CommandBufferMemory CommandBufferMemoryUsage();

std::string TagsReport();
std::string ShadowSortReport();
void NoteShaderSortKey(u32 va, uint64_t hash, bool sortable);

void KeepConstantF4Pending(u32 device_va, bool pixel, u32 start, u32 count);

}
