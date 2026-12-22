#pragma once

#include "renut_engine/gpu/render/texture_int_rule.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <plume_render_interface.h>

#include <rex/types.h>

#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/render/format.h"
#include "renut_engine/gpu/render/render_scale.h"
#include "renut_engine/gpu/render/texture_layout.h"

namespace renut::gpu {

struct DepthImage;
struct HostSurface;

struct HostTexture {
  u32 guest_va = 0;
  u32 base_page = 0;
  u32 desc[6] = {};
  plume::RenderTextureDesc pool_desc{};
  const plume::RenderTexture *pool_texture = nullptr;

  TextureDimension dimension = TextureDimension::Tex2D;
  GpuTextureFormat guest_format = GpuTextureFormat::Fmt8_8_8_8;
  TextureFormatInfo info;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t depth = 1;
  RenderScale scale;
  uint32_t mip_levels = 1;
  uint32_t extra_levels = 0;
  bool mips_pending = false;
  plume::RenderRect mips_rect;
  std::unique_ptr<plume::RenderTextureView> level0_view;
  uint32_t level0_slot = UINT32_MAX;
  bool stacked = false;

  std::unique_ptr<plume::RenderTexture> texture;
  std::unique_ptr<plume::RenderTextureView> view;
  plume::RenderFormat host_format = plume::RenderFormat::UNKNOWN;
  uint32_t alloc_width = 0;
  uint32_t alloc_height = 0;
  uint32_t slot = UINT32_MAX;
  bool render_target = false;
  plume::RenderTextureViewDesc view_desc;
  u32 view_swizzle = 0;
  bool view_swap_red_blue = false;
  struct SwizzleView {
    u32 swizzle = 0;
    std::unique_ptr<plume::RenderTextureView> view;
    uint32_t slot = UINT32_MAX;
  };
  std::vector<SwizzleView> swizzle_views;

  alignas(64) bool gpu_written = false;
  bool uploaded = false;
  bool sample_known = false;
  uint32_t sample_pages[2] = {};
  uint32_t sample_sizes[2] = {};
  uint64_t checked_frame = 0;
  uint64_t used_frame = 0;
  uint64_t hash_interval = UINT64_MAX;
  uint64_t last_hash = 0;
  uint64_t content_hash = 0;
  uint64_t lock_seen = 0;
  plume::RenderTextureLayout layout = plume::RenderTextureLayout::UNKNOWN;
  uint64_t read_interval = UINT64_MAX;
  uint64_t lock_whole_hash = 0;
  bool lock_whole_known = false;
  uint64_t trace_frame = UINT64_MAX;
  bool unlocked = false;
  uint64_t unlock_frame = 0;
  bool lock_driven = false;
  bool dynamic = false;
  uint32_t changes = 0;
  uint64_t verified_frame = 0;
  uint32_t steady_checks = 0;
  bool linear_steady = false;
  uint64_t steady_sample_hash = 0;
  uint32_t check_order = 0;
  uint64_t check_order_frame = 0;
  bool zero_levels = false;
  uint64_t zero_hash = 0;
  uint64_t zero_check_frame = 0;

  std::unique_ptr<HostTexture> words;
  std::unique_ptr<plume::RenderFramebuffer> depth_framebuffer;
  std::unique_ptr<plume::RenderFramebuffer> dmc_depth_float_framebuffer;
  std::vector<std::unique_ptr<plume::RenderTextureView>> slice_views;
  std::vector<std::unique_ptr<plume::RenderFramebuffer>> slice_framebuffers;
  const plume::RenderTexture *slice_images[2] = {};
  std::unique_ptr<plume::RenderFramebuffer> copy_framebuffer;
  uint64_t resolves = 0;
  uint64_t color_resolve_seq = 0;
  bool has_stacked_alias = false;
  std::vector<std::unique_ptr<plume::RenderTextureView>> stacked_layer_views;
  std::vector<std::unique_ptr<plume::RenderFramebuffer>> stacked_layer_framebuffers;
  uint64_t resolve_signature = 0;
  bool words_wanted = false;
  bool words_current = true;
  uint32_t words_probe = 0;
  uint64_t last_source_generation = 0;
  uint64_t last_source_writes = 0;
  int32_t last_src[4] = {};
  int32_t last_dest_x = 0, last_dest_y = 0;
  bool depth_read = false;
  bool depth_skipped = false;
  bool depth_resolved_clean = false;
  int32_t depth_resolved_x1 = 0, depth_resolved_y1 = 0, depth_resolved_x2 = 0, depth_resolved_y2 = 0;
  uint64_t copied_resolve = 0;
  struct WordsView {
    u32 swizzle = 0;
    std::unique_ptr<plume::RenderTextureView> view;
    uint32_t slot = UINT32_MAX;
  };
  std::vector<WordsView> words_views;
  HostSurface *handed_from = nullptr;
  uint64_t handed_generation = 0;
  uint64_t handed_writes = 0;
  std::shared_ptr<DepthImage> held;
  bool held_current = false;
  bool handed_color = false;
  bool handover_seeded = false;
};

struct TextureBinding {
  uint32_t slot = 0;
  TextureDimension dimension = TextureDimension::Tex2D;
  bool stacked = false;
  RenderScale scale;
  RenderScale lod_scale;
  bool hw_srgb = false;
  plume::RenderFormat host_format = plume::RenderFormat::UNKNOWN;
};

constexpr uint32_t kStackedTextureBit = 0x80000000u;
constexpr uint32_t kStackedLayerLinearBit = 0x40000000u;
constexpr uint32_t kStackedLayerWrapBit = 0x20000000u;
constexpr uint32_t kResolutionScaleShift = 26;
constexpr uint32_t kMaxExtraLevels = 3;

void AdvanceTextureFrameLocked();
extern uint64_t g_texture_frame;
inline uint64_t TextureFrameLocked() { return g_texture_frame; }

void NoteTextureUnlocked(u32 resource_va, bool lock_range = true);

void NoteTextureLockRange(u32 resource, u32 guest_address, u32 size);
void NoteTextureUnlockRange(u32 resource);

void FlushTextureFillsLocked();

struct BindEffects {
  HostTexture *transition[2] = {nullptr, nullptr};
  HostSurface *handover_surface = nullptr;
  DepthImage *handover_image = nullptr;
  bool float_sampled = false;
  bool words_viewed = false;
  bool depth_source = false;
  bool slot_texture = false;
};
bool RefreshBindingLocked(u32 texture_va, const TextureFetch &device_fetch, const BindEffects &fx);
constexpr u32 kTextureEpochBuckets = 4096;
extern uint32_t g_texture_page_epochs[kTextureEpochBuckets];
extern uint32_t g_texture_va_epochs[kTextureEpochBuckets];
inline u32 TextureEpochBucket(u32 key) { return (key * 0x9E3779B1u) >> 20; }
extern uint64_t g_texture_bind_gen;
extern u32 g_refresh_kind;
inline void BumpTexturePage(u32 page) {
  ++g_texture_page_epochs[TextureEpochBucket(page)];
  ++g_texture_bind_gen;
}
inline void BumpTextureVa(u32 va) {
  ++g_texture_va_epochs[TextureEpochBucket(va)];
  ++g_texture_bind_gen;
}
inline void BumpTextureBindings(const HostTexture &t) {
  BumpTexturePage(t.base_page);
  BumpTextureVa(t.guest_va);
}
inline uint64_t TextureBindingEpoch(u32 page, u32 va) {
  return uint64_t(g_texture_page_epochs[TextureEpochBucket(page)]) << 32 | g_texture_va_epochs[TextureEpochBucket(va)];
}
extern uint64_t g_texture_epoch;
extern uint64_t g_layout_epoch;
extern uint64_t g_depth_epoch;
TextureBinding BindTextureLocked(u32 texture_va, const TextureFetch &device_fetch, BindEffects *fx = nullptr);

TextureIntHost TextureIntHostOf(plume::RenderFormat format);
uint32_t TextureDataSources(plume::RenderFormat format);

uint32_t DepthHandOverSlotLocked(HostTexture &dest, const plume::RenderComponentMapping &mapping, BindEffects *fx);
void DepthHandOverForgetLocked(HostTexture &dest);
uint32_t CascadeLayersSlotLocked(HostTexture &dest, const plume::RenderComponentMapping &mapping, BindEffects *fx);
void CascadeLayersForgetTextureLocked(const HostTexture &dest);

void TextureGuestExtent(const TextureFetch &fetch, uint32_t pages[2], uint32_t sizes[2]);
void PrefetchTextureGuestExtent(const TextureFetch &fetch);

HostTexture *GetResolveTextureLocked(u32 texture_va, plume::RenderFormat format, RenderScale scale,
                                     const d3d::TextureFetchConstant *header_format = nullptr,
                                     uint32_t cover_pixels = 0);

HostTexture *GetDepthResolveTextureLocked(u32 texture_va, RenderScale scale,
                                          const d3d::TextureFetchConstant *header_format = nullptr);
HostTexture *GetDepthSliceScratchLocked(const HostTexture &like);

HostTexture *FindHostTextureLocked(u32 texture_va);
bool ResolveLockReadbackOn();
void NoteResolvedTextureVa(u32 texture_va);
bool MaybeResolvedTextureVa(u32 texture_va);
void ForgetResolvedTextureVa(u32 texture_va);
uint32_t RawViewSlotLocked(HostTexture &t);

void ReleaseHostTextureLocked(u32 texture_va);
void ReclaimUploadMemoryLocked();

std::string ResolveRemakeReport();
void ReleaseHostTexturesInMemoryLocked(u32 physical, u32 size);

void TransitionTextureSlowLocked(HostTexture *texture, plume::RenderTextureLayout layout);
[[gnu::always_inline]] inline void TransitionTextureLocked(HostTexture *texture, plume::RenderTextureLayout layout) {
  if (texture && texture->texture && texture->layout != layout)
    TransitionTextureSlowLocked(texture, layout);
}
bool ReadOnlyLayout(plume::RenderTextureLayout layout);
void NoteGpuWriteLayoutLocked(plume::RenderTextureLayout layout);
void VertexTextureBarrierLocked();

void UpdateResolveMipsLocked(HostTexture *texture, const plume::RenderRect &rect);
void FlushResolveMipsLocked(HostTexture &t);

HostTexture *ResolveStagingLocked(const HostTexture *dest);
HostTexture *ResolveSourceStagingLocked(plume::RenderFormat format, uint32_t width, uint32_t height);
uint32_t ResolveSourceStagingSlotLocked(plume::RenderFormat format, uint32_t width, uint32_t height);

uint32_t SamplerSlotLocked(const TextureFetch &device_fetch, RenderScale lod_scale = {});
bool ScaleRatioKeysOn();

struct TextureMemory {
  size_t textures = 0;
  uint64_t bytes = 0;
  size_t resolve_targets = 0;
  uint64_t resolve_bytes = 0;
};
TextureMemory TextureMemoryLocked();

}
