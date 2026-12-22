#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include <plume_render_interface.h>

#include <rex/types.h>

#include "renut_engine/gpu/render/render_scale.h"
#include "renut_engine/gpu/d3d/d3d.h"

namespace renut::gpu {

struct DepthImage {
  std::unique_ptr<plume::RenderTexture> texture;
  plume::RenderTextureLayout layout = plume::RenderTextureLayout::UNKNOWN;
  uint64_t generation = 0;
  std::unique_ptr<plume::RenderTextureView> sample_view;
  uint32_t sample_slot = UINT32_MAX;
  std::unique_ptr<plume::RenderTextureView> stencil_view;
  uint32_t stencil_slot = UINT32_MAX;
  struct View {
    plume::RenderComponentMapping mapping;
    std::unique_ptr<plume::RenderTextureView> view;
    uint32_t slot = UINT32_MAX;
  };
  std::vector<View> views;
  std::vector<View> row_views;
  uint64_t pp_strip = 0;
  plume::RenderRect pp_strip_rect{};
  uint32_t host_width = 0, host_height = 0;
  plume::RenderFormat format = plume::RenderFormat::UNKNOWN;
  plume::RenderSampleCounts samples = plume::RenderSampleCount::COUNT_1;
  u32 format_word = 0;
};

struct HostSurface {
  u32 guest_va = 0;
  u32 size_word = 0;
  u32 info_word = 0;
  u32 format_word = 0;
  u32 color_info_word = 0;
  bool sasrt_fixed16 = false;
  uint64_t write_seq = 0;
  uint64_t restored_from_seq = 0;
  std::vector<HostSurface *> sasrt_restore_candidates;
  uint64_t sasrt_candidates_epoch = 0;
  mutable uint64_t sasrt_alias_epoch = 0;
  mutable std::vector<HostSurface *> sasrt_aliases;
  uint64_t bound_serial = 0;
  uint64_t sasrt_used_frame = 0;
  const HostSurface *synced_view = nullptr;
  uint64_t synced_writes = 0;

  uint32_t width = 0;
  uint32_t height = 0;
  RenderScale scale;
  bool depth = false;
  plume::RenderFormat format = plume::RenderFormat::UNKNOWN;
  plume::RenderSampleCounts samples = plume::RenderSampleCount::COUNT_1;

  std::unique_ptr<plume::RenderTexture> texture;
  plume::RenderTextureLayout layout = plume::RenderTextureLayout::UNKNOWN;
  uint64_t generation = 0;
  uint64_t writes = 0;
  uint64_t blur_draw_seq = 0;
  uint64_t rr_notes = 0;
  uint8_t rr_live = 0, rr_open = 0;
  uint64_t carry_drawn_frame = UINT64_MAX, carry_cleared_frame = UINT64_MAX;
  uint64_t carry_order = 0;
  struct MsSibling {
    uint32_t dest_va = 0;
    uint64_t dest_sig = 0;
    uint64_t generation = 0, writes = 0, clears = 0;
    int32_t left = 0, top = 0, right = 0, bottom = 0;
    uint32_t cleared_count = 0;
    int32_t cleared[4][4] = {};
  } ms_sibling;
  uint64_t rect_clears = 0;
  struct RrEntry {
    uint32_t dest_va = 0;
    uint64_t sig = 0;
    int32_t x1 = 0, y1 = 0, x2 = 0, y2 = 0, dest_x = 0, dest_y = 0;
    uint64_t generation = 0, writes = 0, notes_base = 0;
    int32_t left = 0, top = 0, right = 0, bottom = 0;
  } rr[4];
  uint32_t rr_next = 0;

  std::unique_ptr<plume::RenderTextureView> sample_view;
  uint32_t sample_slot = UINT32_MAX;
  std::unique_ptr<plume::RenderTextureView> stencil_view;
  uint32_t stencil_slot = UINT32_MAX;
  std::vector<DepthImage::View> handover_views;
  std::vector<DepthImage::View> handover_row_views;
  uint64_t pp_strip = 0;
  plume::RenderRect pp_strip_rect{};
  uint64_t pp_strip_writes = 0;
  uint32_t handed = 0;
  uint32_t handover_lost = 0;
  bool stencil_used = false;
  uint64_t es_stencil_generation = 0, es_stencil_order = 0;
  bool clear_known = false;
  uint64_t clear_generation = 0, clear_writes = 0;
  float clear_color[4] = {};
  bool clear_depth_known = false, clear_stencil_known = false;
  float clear_depth = 0.0f;
  uint32_t clear_stencil = 0;
  bool depth_dirty_tracked = false;
  int32_t depth_dirty_x1 = 0, depth_dirty_y1 = 0, depth_dirty_x2 = 0, depth_dirty_y2 = 0;
  bool edram_wiped = false;
  uint64_t edram_wiped_generation = 0, edram_wiped_writes = 0;
  float edram_wiped_color[4] = {};
  uint64_t blur_wiped_seq = 0;
  uint64_t blur_inherit_checked = 0;

  uint32_t profile_labels[3] = {UINT32_MAX, UINT32_MAX, UINT32_MAX};
};

RenderScale ResolutionScale();
void LatchResolutionScaleLocked();
void NoteGpuFrameForDynamicResolution(double gpu_ms);

RenderScale UiScale();
HostSurface *UiSurfaceLocked(HostSurface *scene);
void RedirectToUiSurfaceLocked();
HostSurface *UiDepthSurfaceLocked(HostSurface *scene_depth);
void RedirectDepthToUiLocked();
bool UiRedirectedLocked();
void NoteCompositeLocked();
bool ConsoleDocked();
uint32_t InternalHeightsWord();
HostSurface *GrowDepthToColourLocked(u32 surface_va, HostSurface *depth, uint32_t width, uint32_t height);
extern uint64_t g_surface_write_seq;
extern uint64_t g_blur_color_write_last;
bool EdramInheritSpanLocked(const HostSurface *surface, u32 &bits, u32 &rows);
void EdramInheritSourcesLocked(const HostSurface *target, std::vector<HostSurface *> &out, u32 &skipped);
HostSurface *DepthRestoreSourceLocked(const HostSurface *depth);

HostSurface *GetHostSurfaceLocked(u32 surface_va);
void NoteSurfaceHeader(u32 surface_va);
struct StackHeaderSet {
  u32 count = 0;
  u32 va[5] = {};
  d3d::SurfaceDesc desc[5] = {};
};
void CaptureStackHeaders(const u8 *device, StackHeaderSet &out);
bool CapturedSurfaceDescLocked(u32 surface_va, d3d::SurfaceDesc &out);
int StackHeaderModeNow();
extern const StackHeaderSet *g_replay_stack_headers;
inline void SetReplayStackHeaders(const StackHeaderSet *set) { g_replay_stack_headers = set; }
HostSurface *SampleGridAliasLocked(const HostSurface *surface);
bool OverlapWrittenSinceLocked(const HostSurface *surface, uint64_t seq);
extern uint64_t g_surface_epoch;
[[gnu::always_inline]] inline uint64_t SurfaceEpochLocked() { return g_surface_epoch; }
extern uint64_t g_framebuffer_epoch;
[[gnu::always_inline]] inline uint64_t FramebufferEpochLocked() { return g_framebuffer_epoch; }

HostSurface *FindHostSurfaceLocked(u32 surface_va);
void SweepUnusedTargetsLocked();

void ColorAliasesLocked(const HostSurface *surface, std::vector<HostSurface *> &out);

void DepthColorAliasesLocked(const HostSurface *depth, std::vector<HostSurface *> &out);

void ColorEdramWipedLocked(const HostSurface *surface, const plume::RenderRect &rect, std::vector<HostSurface *> &out);

void SetTilingExtentLocked(uint32_t width, uint32_t height);

void ReleaseHostSurfaceLocked(u32 surface_va);

uint32_t SurfaceSampleSlotLocked(HostSurface *surface);
extern HostSurface *g_pgr3_pending_surface;
void Pgr3PendingBeforeReadLocked();
uint32_t SurfaceStencilSlotLocked(HostSurface *surface);

void TransitionSurfaceSlowLocked(HostSurface *surface, plume::RenderTextureLayout layout);
[[gnu::always_inline]] inline void TransitionSurfaceLocked(HostSurface *surface, plume::RenderTextureLayout layout) {
  if (surface && surface->texture && surface->layout != layout)
    TransitionSurfaceSlowLocked(surface, layout);
}

void SurfaceMemoryLocked(size_t &targets, uint64_t &bytes);

HostSurface *SurfaceByGenerationLocked(uint64_t generation);

void SwapDepthImageLocked(HostSurface &surface, DepthImage &image);
bool MakeDepthImageLocked(const HostSurface &surface, DepthImage &image);
void RetireDepthImageLocked(DepthImage &image);
void TransitionDepthImageLocked(DepthImage &image, plume::RenderTextureLayout layout);
uint32_t DepthImageViewSlotLocked(plume::RenderTexture *texture, plume::RenderFormat format,
                                  std::vector<DepthImage::View> &views, const plume::RenderComponentMapping &mapping);
void DepthHandOverBeforeRetireLocked(HostSurface *surface);
void UiDepthPartialBeforeTransitionLocked(HostSurface *surface, plume::RenderTextureLayout layout);
void UiDepthPartialBeforeRetireLocked(const HostSurface *surface);
void CascadeLayersForgetSurfaceLocked(const HostSurface *surface);
uint64_t NewImageGenerationLocked();

plume::RenderFramebuffer *GetFramebufferLocked(HostSurface *const *colors, uint32_t color_count,
                                               HostSurface *depth);

}
