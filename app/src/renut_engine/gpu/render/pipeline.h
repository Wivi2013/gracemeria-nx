#pragma once

#include <atomic>
#include <cstdint>

#include <plume_render_interface.h>

#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/backend/video.h"

struct ShaderCacheEntry;

namespace renut::gpu {

constexpr uint32_t kDrawRootVertexConstants = 0;
constexpr uint32_t kDrawRootPixelConstants = 1;
constexpr uint32_t kDrawRootSharedConstants = 2;
constexpr uint32_t kDrawRootVertexFetchData = 3;
constexpr uint32_t kDrawRootMemExport = 4;

struct DrawPushConstants {
  uint64_t vertex_constants;
  uint64_t pixel_constants;
  uint64_t shared_constants;
};

constexpr uint32_t kVertexConstantsSet = 5;
constexpr uint32_t kPixelConstantsSet = 6;
constexpr uint32_t kSharedConstantsSet = 7;

bool BuildDrawLayout(VideoState &s);

struct PipelineKey {
  const void *vertex_shader;
  const void *pixel_shader;
  uint64_t layout_hash;
  plume::RenderPrimitiveTopology topology;
  plume::RenderFormat color_formats[d3d::kMaxRenderTargets];
  plume::RenderFormat depth_format;
  uint32_t color_count;
  uint32_t samples;
  uint32_t blend_control[d3d::kMaxRenderTargets];
  uint32_t color_mask;
  uint32_t depth_control;
  uint32_t stencil_ref_mask;
  uint32_t stencil_ref_mask_bf;
  uint32_t mode_control;
  uint32_t alpha_to_coverage;
  uint32_t per_instance_streams;
  uint32_t rectangle_list;
  uint32_t point_sprite;
  uint32_t bool_mask[8];
  uint32_t bool_values[8];
  uint32_t blend_skip;
  uint32_t output_trim;
  uint32_t alpha_func;
  uint32_t reserved;
  uint32_t fetch_types[4];
  uint32_t tess_kind;
  uint32_t fetch_pad;
  uint32_t sasrt_words[36];
  uint32_t bound_fetch_words[16];
  uint32_t fetch_types_hi[12];
};
static_assert(sizeof(PipelineKey) % 8 == 0, "the key is compared and hashed in 8-byte words (port 419 had a pad word)");

uint32_t BlendSkipMode(const PipelineKey &key);

uint32_t OutputTrimMask(const PipelineKey &key);

struct HostVertexLayout;

struct PipelineInputs {
  plume::RenderShader *vertex_shader = nullptr;
  plume::RenderShader *pixel_shader = nullptr;
  const HostVertexLayout *layout = nullptr;
};

plume::RenderPipeline *GetPipelineLocked(const PipelineKey &key, const PipelineInputs &inputs);
uint64_t PipelineLookupsLocked();
extern std::atomic<uint64_t> g_prebuild_epoch;
inline uint64_t PrebuildEpochLocked() { return g_prebuild_epoch.load(std::memory_order_relaxed); }

void SyncPipelineListLocked();

void StartPipelinePrebuild();
void StopPipelinePrebuild();

void PipelineShaderLoaded(const ShaderCacheEntry *entry);

struct PipelineCounts {
  size_t built = 0;
  size_t prebuilt_unused = 0;
  size_t waiting = 0;
  size_t listed = 0;
  size_t released = 0;
};
PipelineCounts PipelineCountsLocked();
bool LastPipelineProvisionalLocked();
void ReleaseIdlePrebuiltPipelines();

}
