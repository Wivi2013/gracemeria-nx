#include "renut_engine/gpu/render/textures.h"
#include "renut_engine/gpu/render/resolved_va_table.h"
#include "renut_engine/gpu/render/untile_row.h"
#include <rex/latched_switch.h>
#include <rex/kernel/xboxkrnl/io_hooks.h>
#include "renut_engine/gpu/stage_census.h"
#include "renut_engine/gpu/host_batch.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#include <xxhash.h>

#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/ultimate.h"

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/gpu_profile.h"
#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/guest/guest_memory.h"
#include "renut_engine/gpu/log.h"

#include <atomic>
#include <condition_variable>
#include <functional>
#include "renut_engine/gpu/render/draw.h"
#include "renut_engine/gpu/render/graphics_options.h"
#include "renut_engine/gpu/backend/video.h"
#include <rex/cvar.h>
#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>
#endif

REXCVAR_DEFINE_BOOL(f3_depth_resolve_own_address_read, true, "Renut",
                    "A depth resolve destination read as 8_8_8_8 through its own address gets a texture of its own made "
                    "from the resolve's words, and the destination stays (f3-nx). false: the destination dropped and "
                    "the read made from guest memory, which the resolve never wrote")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(nier_resolve_dest_levels, true, "Renut",
                    "A 2D colour resolve destination whose texture has mipmaps gets the texture's levels, so a resolve "
                    "into a level lands in it (with banjo_renut_host_mips off; nier-nx). false: one level, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(renut_static_linear_textures, true, "Renut",
                    "A linear (CPU-written) texture whose whole guest data hashed the same at 60 checks in a row is "
                    "checked by its sampled hash (its ends and eight spans) each frame and by its whole hash every "
                    "16th frame (staggered by address); any change found sends it back to the whole hash every "
                    "frame. Only in a build without store cards (with them, unchanged pages are not hashed at all). "
                    "Not exact: a CPU write the samples miss shows up to 16 frames late (a glyph atlas, a decal "
                    "map); false = the whole hash every frame, as before");
REXCVAR_DEFINE_BOOL(renut_lock_textures_always_checked, true, "Banjo/Renut",
                    "A texture the CPU locked is hash-checked at every bind, not only in the 8 frames after an unlock "
                    "(Fable 2 NX: video planes written without a lock flickered). Cheap with the store cards on. false: "
                    "only while watched or when a verify is due, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_vulkan_upload_rows, true, "Banjo/Renut",
                    "PC, Vulkan: a texture upload whose bytes need no conversion goes through the row buffer, not swapped "
                    "in place in the staging (write-combined there: Gears-NX's uploads 41-142 ms, under 5 after). "
                    "false: in place, as before. deko3d is not affected")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(renut_lock_whole_hash, true, "Renut",
                    "A tiled texture whose guest memory a CPU lock overlapped since its last check is hashed whole, "
                    "not by its sampled ends and probes (which can miss a new video frame that differs in few texels: "
                    "Fable 2 NX's logo). false: the sampled hash, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(renut_two_component_swizzle, true, "Renut",
                    "A two-component texture (8_8, 16_16, 16_16_FLOAT, 32_32_FLOAT, DXN) fetched in Z or W reads its "
                    "second component there, as the Xbox 360 does (RGGG). false: 0 and 1 from the host view, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(sd_renut_scale_ratio_keys, true, "Renut",
                    "The sampler and viewport caches are keyed on a scale code's ratio as well as the code: dynamic "
                    "resolution gives codes 4 and 6 new ratios at run time, and a resolve destination's sampler "
                    "(its LOD range log2 of the ratio) made at the old one was reused, flickering ground textures in "
                    "Sleeping Dogs. false: the code alone, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu {

bool ScaleRatioKeysOn() {
  static std::atomic<int8_t> on_latch{0};
  return ::rex::LatchedFlag(on_latch, [] { return bool(REXCVAR_GET(sd_renut_scale_ratio_keys)); });
}

inline bool LockWholeHash() {
  static std::atomic<int8_t> on_latch{0};
  const bool on = ::rex::LatchedFlag(on_latch, [&] { return bool(REXCVAR_GET(renut_lock_whole_hash)); });
  return on;
}

inline bool LockTexturesAlwaysChecked() {
  static std::atomic<int8_t> on_latch{0};
  const bool on = ::rex::LatchedFlag(on_latch, [&] { return bool(REXCVAR_GET(renut_lock_textures_always_checked)); });
  return on;
}

bool SasrtCarryResolveContentLocked(HostTexture *from, HostTexture *to);

namespace {

constexpr u32 kDescMask[6] = {
    0xFFC003FFu,
    0xFFFFFFFFu,
    0xFFFFFFFFu,
    0x0007FFFFu,
    0x000003FCu,
    0xFFFFFE00u,
};

constexpr uint32_t kMaxTextureSize = 8192;

std::unordered_map<u32, std::unique_ptr<HostTexture>> g_textures;

struct TextureMemo {
  u32 va = 0;
  std::unique_ptr<HostTexture> *slot = nullptr;
};
constexpr u32 kTextureMemoBits = 10;
TextureMemo g_texture_memo[1u << kTextureMemoBits];

TextureMemo &TextureMemoFor(u32 texture_va) {
  return g_texture_memo[(texture_va * 0x9E3779B1u) >> (32 - kTextureMemoBits)];
}

std::unique_ptr<HostTexture> &TextureSlot(u32 texture_va) {
  TextureMemo &memo = TextureMemoFor(texture_va);
  if (memo.slot && memo.va == texture_va)
    return *memo.slot;
  auto &slot = g_textures[texture_va];
  memo = {texture_va, &slot};
  return slot;
}
std::unordered_map<u32, HostTexture *> g_depth_words;
std::unordered_map<u32, HostTexture *> g_resolve_targets;
REXCVAR_DEFINE_BOOL(sasrt_resolve_alias_previous, false, "SASRT/Graphics",
                    "A texture read of memory a resolve wrote, in another format than the page's latest resolve, takes "
                    "an earlier resolve destination of that page with its own description (format, size, memory) instead "
                    "of a texture made from guest memory the GPU never wrote (sasrt-nx's menus' one-frame flash, "
                    "2026-11-20). Off by default outside sasrt-nx")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
std::unordered_map<u32, std::array<HostTexture *, 2>> g_resolve_targets_previous;
REXCVAR_DEFINE_INT32(sasrt_resolve_remake_carry, 1, "SASRT/Graphics",
                     "A resolve destination made again for another render scale or size keeps its content: the old "
                     "image is drawn (scaled) into the new one before it is retired (sasrt-nx 2026-11-21: far shadow "
                     "cascades resolved only at a race's start were lost at the dynamic resolution's steps). 1 depth "
                     "destinations, 2 colour ones too, 0 off (the new image's content undefined, as before)")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
uint64_t g_resolve_carried = 0, g_resolve_carry_failed = 0;
std::unordered_map<uint64_t, uint32_t> g_samplers;
struct ScaledSamplerKey {
  uint64_t bits = 0, ratio = 0;
  bool operator==(const ScaledSamplerKey &) const = default;
};
struct ScaledSamplerKeyHash {
  size_t operator()(const ScaledSamplerKey &k) const noexcept {
    uint64_t h = k.bits ^ (k.ratio * 0x9E3779B97F4A7C15ull);
    h ^= h >> 30;
    h *= 0xBF58476D1CE4E5B9ull;
    h ^= h >> 27;
    return size_t(h);
  }
};
std::unordered_map<ScaledSamplerKey, uint32_t, ScaledSamplerKeyHash> g_scaled_samplers;
std::unordered_map<uint64_t, uint32_t> g_scaled_any;
std::vector<std::unique_ptr<plume::RenderSampler>> g_sampler_objects;
uint64_t g_frame = 1;

std::mutex g_unlocked_mutex;
std::vector<u32> g_unlocked;

constexpr uint64_t kEvictCheckFrames = 120;
constexpr uint64_t kEvictIdleFrames = 600;
constexpr uint64_t kEvictIdleGpuFrames = 3600;
constexpr uint32_t kEvictPressureSlots = kTextureDescriptorCount * 3 / 4;
constexpr double kEvictMemoryShare = 0.85;
REXCVAR_DEFINE_INT32(sasrt_texture_long_idle_frames, 0, "SASRT/Graphics",
                     "Host textures no draw bound for this many frames are released even with the GPU budget and the "
                     "bindless table fine (made again from guest memory if bound again); 0: only under pressure, as "
                     "before. KNOWN TO HANG THE GPU on the Switch (SASRT, 1800): leave 0")
    .range(0, 1000000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_dynamic_texture_rows, true, "Banjo/Renut",
                    "tw2de_nx (exact): a CPU-written (linear, dynamic) texture is uploaded only in the rows whose memory "
                    "pages were written since its last upload (the store cards), not whole every frame (tw2de_nx: two "
                    "768x256 RGBA32F textures written in turn, 3 MB a frame read, swapped and uploaded). Same texels. "
                    "false: the whole texture every frame, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_untile_helpers, true, "Banjo/Renut",
                    "A large texture level (256 KB of guest blocks or more) untiled by the render thread and two helper "
                    "threads (cores 0 and 2, the render thread's priority) in bands (fnxf_xiii: a 4096x4096 DXT1 level "
                    "38 ms on the render thread alone). The same bytes. false: the render thread alone, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_texture_park, false, "Banjo/Renut",
                    "A host texture replaced at its address by another description is kept (up to 64, 96 MB, all "
                    "dropped when memory or the bindless table runs low) and taken back when that address asks for the "
                    "same layout and content again, instead of uploading it again (fnxf_xiii: 35 uploads of 36.7 MB in "
                    "one frame, all content a host texture had already). Off by default (port 181): no texture taken "
                    "back in Blur or Katamari. false: retired at once, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_vertex_texture_barrier, false, "Banjo/Renut",
                    "deko3d: a draw whose vertex shader samples textures waits for all earlier GPU work when anything "
                    "was rendered or resolved since (a vertex shader read a resolve before it had landed)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(blur_renut_texture_pool, true, "Banjo/Renut",
                    "blur-nx (audit #4, exact): a render-target image Retire gives back (a resolve destination made "
                    "again) is kept, once the in-flight frames are done with it, and Create takes one of the same "
                    "description instead of making a new image (Blur's race: 65 new images a second, each a GPU "
                    "address mapping, 24 ms of the render thread a second). A new render target's content is undefined "
                    "either way (ResolveTarget discards it). false: every image made new and destroyed, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(sasrt_gpu_words_probe_kept, true, "SASRT/GPU",
                    "Renut renderer (sasrt-nx's resolve project R2): a resolve destination made again at the same "
                    "address and host format (a dynamic-resolution step) keeps its depth words state "
                    "(banjo_renut_depth_words_lazy), so a destination whose words nothing reads does not write them for "
                    "another 300 resolves. A late reader is served as before (drawn again from an unchanged source, else "
                    "written from then on). Same pixels")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

constexpr uint64_t kLinearVerifyFrames = 30;
constexpr uint64_t kUnlockWatchFrames = 8;
constexpr uint32_t kDynamicChanges = 2;

uint32_t NullSlot(TextureDimension dimension) {
  switch (dimension) {
  case TextureDimension::Tex3D:
    return kNullTexture3DSlot;
  case TextureDimension::Cube:
    return kNullTextureCubeSlot;
  default:
    return kNullTextureSlot;
  }
}

TextureDimension HostDimension(const TextureFetch &fetch) {
  if (fetch.Dimension() == TextureDimension::Tex2D && fetch.Stacked())
    return TextureDimension::Tex3D;
  if (fetch.Dimension() == TextureDimension::Tex1D)
    return TextureDimension::Tex2D;
  return fetch.Dimension();
}

uint32_t StackedLayers(const HostTexture &t) {
  return std::max(t.depth, 2u);
}

bool AllSigned(const TextureFetch &fetch) {
  for (u32 c = 0; c < 4; ++c) {
    if (fetch.Sign(c) != TextureSign::Signed)
      return false;
  }
  return true;
}

plume::RenderSwizzle ViewSwizzle(uint32_t component) {
  switch (component) {
  case 0:
    return plume::RenderSwizzle::R;
  case 1:
    return plume::RenderSwizzle::G;
  case 2:
    return plume::RenderSwizzle::B;
  case 3:
    return plume::RenderSwizzle::A;
  case 4:
    return plume::RenderSwizzle::ZERO;
  default:
    return plume::RenderSwizzle::ONE;
  }
}

bool SingleComponent(plume::RenderFormat format) {
  using F = plume::RenderFormat;
  switch (format) {
  case F::R8_UNORM:
  case F::R8_SNORM:
  case F::R16_UNORM:
  case F::R16_SNORM:
  case F::R16_FLOAT:
  case F::R32_FLOAT:
  case F::R32_UINT:
  case F::BC4_UNORM:
  case F::BC4_SNORM:
    return true;
  default:
    return false;
  }
}

bool TwoComponent(plume::RenderFormat format) {
  using F = plume::RenderFormat;
  switch (format) {
  case F::R8G8_UNORM:
  case F::R8G8_SNORM:
  case F::R16G16_UNORM:
  case F::R16G16_SNORM:
  case F::R16G16_FLOAT:
  case F::R32G32_FLOAT:
  case F::BC5_UNORM:
  case F::BC5_SNORM:
    return true;
  default:
    return false;
  }
}

plume::RenderComponentMapping SwizzleMapping(u32 swizzle, bool swap_red_blue,
                                             plume::RenderFormat format) {
  static std::atomic<int8_t> two_component_on_latch{0};
  const bool two_component_on = ::rex::LatchedFlag(two_component_on_latch, [&] { return bool(REXCVAR_GET(renut_two_component_swizzle)); });
  const bool single = SingleComponent(format);
  const bool two = two_component_on && !single && TwoComponent(format);
  auto component = [&](uint32_t c) {
    uint32_t source = (swizzle >> (c * 3)) & 7;
    if (single && source < 4)
      source = 0;
    else if (two && (source == 2 || source == 3))
      source = 1;
    else if (swap_red_blue && (source == 0 || source == 2))
      source ^= 2;
    return ViewSwizzle(source);
  };
  return plume::RenderComponentMapping(component(0), component(1), component(2), component(3));
}

REXCVAR_DEFINE_BOOL(asura_renut_hw_srgb, false, "Banjo/Renut",
                    "From asura-nx: deko3d samples BC1-BC3 textures with gamma colour signs through an sRGB view and "
                    "the shader leaves those channels alone (the sRGB curve, not the Xenos one). false: as before. "
                    "Read at start")
    .lifecycle(::rex::cvar::Lifecycle::kInitOnly);
plume::RenderFormat SrgbFormatFor(plume::RenderFormat f) {
  switch (f) {
  case plume::RenderFormat::BC1_UNORM:
    return plume::RenderFormat::BC1_UNORM_SRGB;
  case plume::RenderFormat::BC2_UNORM:
    return plume::RenderFormat::BC2_UNORM_SRGB;
  case plume::RenderFormat::BC3_UNORM:
    return plume::RenderFormat::BC3_UNORM_SRGB;
  default:
    return plume::RenderFormat::UNKNOWN;
  }
}

bool WantHardwareSrgb(const TextureFetch &fetch, plume::RenderFormat host_format) {
  static std::atomic<int8_t> on_latch{0};
  const bool on = ::rex::LatchedFlag(on_latch, [&] { return bool(REXCVAR_GET(asura_renut_hw_srgb)); });
  return on && IsDeko3D() && banjo::renut_gpu::TextureSignsOn() &&
         SrgbFormatFor(host_format) != plume::RenderFormat::UNKNOWN && fetch.Sign(0) == TextureSign::Gamma &&
         fetch.Sign(1) == TextureSign::Gamma && fetch.Sign(2) == TextureSign::Gamma &&
         fetch.Sign(3) != TextureSign::Gamma;
}

REXCVAR_DEFINE_BOOL(dmc_renut_hw_srgb_rgba8, false, "Banjo/Renut",
                    "From dmc_devil-nx: deko3d samples RGBA8 / BGRA8 textures (uploaded, not GPU-written) with gamma "
                    "colour signs through an sRGB view and the shader leaves those channels alone (the sRGB curve, not "
                    "the Xenos one). false: as before. Read at start")
    .lifecycle(::rex::cvar::Lifecycle::kInitOnly);
plume::RenderFormat DmcRgba8SrgbFormat(plume::RenderFormat f) {
  static std::atomic<int8_t> on_latch{0};
  const bool on = ::rex::LatchedFlag(on_latch, [&] { return bool(REXCVAR_GET(dmc_renut_hw_srgb_rgba8)); });
  if (!on)
    return plume::RenderFormat::UNKNOWN;
  switch (f) {
  case plume::RenderFormat::R8G8B8A8_UNORM:
    return plume::RenderFormat::R8G8B8A8_UNORM_SRGB;
  case plume::RenderFormat::B8G8R8A8_UNORM:
    return plume::RenderFormat::B8G8R8A8_UNORM_SRGB;
  default:
    return plume::RenderFormat::UNKNOWN;
  }
}
bool DmcWantHardwareSrgbRgba8(const TextureFetch &fetch, const HostTexture &t, bool depth_source, bool stacked_source) {
  return IsDeko3D() && DmcRgba8SrgbFormat(t.host_format) != plume::RenderFormat::UNKNOWN && !t.gpu_written &&
         !depth_source && !stacked_source && t.texture && banjo::renut_gpu::TextureSignsOn() &&
         fetch.Sign(0) == TextureSign::Gamma && fetch.Sign(1) == TextureSign::Gamma &&
         fetch.Sign(2) == TextureSign::Gamma && fetch.Sign(3) != TextureSign::Gamma;
}

uint32_t SlotForSwizzle(HostTexture &t, u32 swizzle, bool srgb = false) {
  if ((!srgb && swizzle == t.view_swizzle) || !t.texture)
    return t.slot;
  const u32 key = srgb ? ((swizzle & 0xFFFu) | 0x1000u) : swizzle;
  for (const HostTexture::SwizzleView &v : t.swizzle_views) {
    if (v.swizzle == key)
      return v.slot;
  }
  plume::RenderTextureViewDesc desc = t.view_desc;
  if (srgb)
    desc.format = DmcRgba8SrgbFormat(t.host_format) != plume::RenderFormat::UNKNOWN ? DmcRgba8SrgbFormat(t.host_format)
                                                                                     : SrgbFormatFor(t.host_format);
  desc.componentMapping = SwizzleMapping(swizzle, t.view_swap_red_blue, t.host_format);
  HostTexture::SwizzleView v;
  v.swizzle = key;
  v.view = t.texture->createTextureView(desc);
  if (!v.view)
    return t.slot;
  v.slot = Video::AllocateTextureSlotLocked();
  if (v.slot == kInvalidDescriptor) {
    Video::RetireLocked(std::move(v.view));
    return t.slot;
  }
  Video::SetTextureSlotLocked(v.slot, t.texture.get(), v.view.get());
  t.swizzle_views.push_back(std::move(v));
  return t.swizzle_views.back().slot;
}

void KnowGuestExtent(const TextureFetch &fetch, HostTexture &t) {
  if (!t.sample_known) {
    TextureGuestExtent(fetch, t.sample_pages, t.sample_sizes);
    t.sample_known = true;
  }
}

void WaitStreamReadsLocked(HostTexture &t) {
  for (u32 i = 0; i < 2; ++i) {
    if (t.sample_pages[i] && t.sample_sizes[i])
      rex::kernel::xboxkrnl::WaitAsyncReadsOver(t.sample_pages[i] << 12, t.sample_sizes[i], 150);
  }
}

constexpr uint32_t kSampleEndBytes = 256;
constexpr uint32_t kSampleProbes = 8;
constexpr uint32_t kSampleProbeBytes = 64;

uint64_t SampleHash(const TextureFetch &fetch, HostTexture &t) {
  KnowGuestExtent(fetch, t);
  alignas(64) uint8_t gathered[2 * (2 * kSampleEndBytes + kSampleProbes * kSampleProbeBytes)];
  uint32_t at = 0;
  for (u32 i = 0; i < 2; ++i) {
    const uint32_t page = t.sample_pages[i], size = t.sample_sizes[i];
    if (!page || !size)
      continue;
    const auto *data = GuestPhysicalPtr<const uint8_t>(page << 12);
    const uint32_t n = std::min<uint32_t>(size, kSampleEndBytes);
    std::memcpy(gathered + at, data, n);
    std::memcpy(gathered + at + n, data + size - n, n);
    at += 2 * n;
    if (size > 2 * n + kSampleProbeBytes) {
      const uint32_t span = size - 2 * n - kSampleProbeBytes;
      for (uint32_t p = 1; p <= kSampleProbes; ++p) {
        const uint32_t offset = n + uint32_t(uint64_t(span) * p / (kSampleProbes + 1));
        std::memcpy(gathered + at, data + offset, kSampleProbeBytes);
        at += kSampleProbeBytes;
      }
    }
  }
  return at ? banjo::renut_gpu::ContentHash64(gathered, at) : 0;
}

uint64_t ContentHash(const TextureFetch &fetch, HostTexture &t) {
  KnowGuestExtent(fetch, t);
  uint64_t hash = 0;
  for (u32 i = 0; i < 2; ++i) {
    const uint32_t page = t.sample_pages[i], size = t.sample_sizes[i];
    if (page && size)
      hash = banjo::renut_gpu::ContentHash64(GuestPhysicalPtr<const uint8_t>(page << 12), size, hash);
  }
  return hash;
}

bool ExtentClean(HostTexture &t, uint64_t proven) {
  bool clean = proven != UINT64_MAX;
  for (u32 i = 0; i < 2; ++i) {
    if (t.sample_pages[i] && t.sample_sizes[i])
      clean &= GuestRangeCardsClean(GuestPhysicalPtr<const u8>(t.sample_pages[i] << 12), t.sample_sizes[i], proven);
  }
  return clean;
}

REXCVAR_DEFINE_BOOL(renut_lock_check_kept, true, "Renut",
                    "renut_lock_whole_hash: the whole hash after a CPU lock is kept beside the sampled one, so a "
                    "texture whose bytes are as at its last lock check is not uploaded again (port 407 uploaded it "
                    "at every lock and at the next check). false: as port 407")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
uint64_t g_lock_checks[2] = {};

struct LockRange {
  std::atomic<uint32_t> first{0}, end{0};
  std::atomic<uint32_t> resource{0};
  std::atomic<uint64_t> serial{0};
};
LockRange g_lock_ranges[64];
std::atomic<uint64_t> g_lock_serial{0};
REXCVAR_DEFINE_BOOL(renut_lock_scan_since, true, "Renut",
                    "Renut's renderer: a texture's content check looks only at the lock ring's slots of the locks made "
                    "since its last check, not all 64. Exact. In-run A/B 512")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool LockScanSinceOn() {
  static const bool on = REXCVAR_GET(renut_lock_scan_since);
  return on && banjo::renut_gpu::g_ab_off_plain != 512;
}

bool LockedSinceCheck(HostTexture &t) {
  const uint64_t now = g_lock_serial.load(std::memory_order_acquire);
  if (now == t.lock_seen)
    return false;
  const uint64_t seen = t.lock_seen;
  t.lock_seen = now;
  if (LockScanSinceOn()) {
    for (uint64_t s = std::max<uint64_t>(seen, now >= 64 ? now - 64 : 0) + 1; s <= now; ++s) {
      const LockRange &r = g_lock_ranges[s & 63];
      if (r.serial.load(std::memory_order_acquire) != s)
        continue;
      const uint32_t first = r.first.load(std::memory_order_relaxed), end = r.end.load(std::memory_order_relaxed);
      for (u32 i = 0; i < 2; ++i) {
        const uint32_t a = t.sample_pages[i] << 12, n = t.sample_sizes[i];
        if (n && a < end && first < a + n)
          return true;
      }
    }
    return false;
  }
  for (const LockRange &r : g_lock_ranges) {
    const uint64_t serial = r.serial.load(std::memory_order_acquire);
    if (serial <= seen || serial > now)
      continue;
    const uint32_t first = r.first.load(std::memory_order_relaxed), end = r.end.load(std::memory_order_relaxed);
    for (u32 i = 0; i < 2; ++i) {
      const uint32_t a = t.sample_pages[i] << 12, n = t.sample_sizes[i];
      if (n && a < end && first < a + n)
        return true;
    }
  }
  return false;
}

REXCVAR_DEFINE_BOOL(mw3_texture_3d_whole_hash, true, "Renut",
                    "A single-level 3D texture the CPU writes is hashed whole, not by its sampled ends and probes "
                    "(which missed Modern Warfare 3's lighting volume updates: black characters). false: sampled, as "
                    "before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(mw3_untile_fused, true, "Renut",
                    "A 2D tiled texture level kept as it is (8in32 4-byte or 8in16 8/16-byte blocks) is untiled and "
                    "byte-swapped into the upload in one pass (port 530, from mw3-nx; the same bytes). false: copied in "
                    "runs, then swapped, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

bool WholeHash3D(const TextureFetch &fetch, const HostTexture &t) {
  static const bool on = REXCVAR_GET(mw3_texture_3d_whole_hash);
  return on && fetch.Dimension() == TextureDimension::Tex3D && !t.gpu_written && t.mip_levels == 1;
}

uint64_t CheckedHash(const TextureFetch &fetch, HostTexture &t, bool sampled) {
  KnowGuestExtent(fetch, t);
  if (sampled && WholeHash3D(fetch, t)) [[unlikely]]
    sampled = false;
  const bool cards = banjo::renut_gpu::StoreCardsOn();
  if (sampled && LockWholeHash() && LockedSinceCheck(t)) [[unlikely]] {
    static std::atomic<int8_t> kept_latch{0};
    const bool kept = ::rex::LatchedFlag(kept_latch, [&] { return bool(REXCVAR_GET(renut_lock_check_kept)); });
    if (kept) {
      const uint64_t whole = ContentHash(fetch, t);
      const uint64_t hash = SampleHash(fetch, t);
      if (whole != t.lock_whole_hash || !t.lock_whole_known) {
        if (t.uploaded && hash == t.content_hash)
          t.content_hash = hash + 1;
        ++g_lock_checks[1];
      } else {
        ++g_lock_checks[0];
      }
      t.lock_whole_hash = whole;
      t.lock_whole_known = true;
      t.last_hash = hash;
      t.hash_interval = cards ? CardsInterval() : UINT64_MAX;
      const uint64_t n = g_lock_checks[0] + g_lock_checks[1];
      if ((n & (n - 1)) == 0 || (n & 0xFFFu) == 0)
        RGPU_INFO("[renut] texture checks after a CPU lock (renut_lock_whole_hash): {} with the bytes as at the last "
                  "one (no upload asked), {} changed or first (uploaded)", g_lock_checks[0], g_lock_checks[1]);
      return hash;
    }
    sampled = false;
    t.hash_interval = UINT64_MAX;
  }
  if (cards && ExtentClean(t, t.hash_interval)) {
    t.hash_interval = CardsInterval();
    uint64_t bytes = 0;
    for (u32 i = 0; i < 2; ++i) {
      const uint32_t size = t.sample_pages[i] ? t.sample_sizes[i] : 0;
      if (!sampled) {
        bytes += size;
      } else if (size) {
        const uint32_t n = std::min<uint32_t>(size, kSampleEndBytes);
        bytes += 2 * n + (size > 2 * n + kSampleProbeBytes ? kSampleProbes * kSampleProbeBytes : 0);
      }
    }
    if (banjo::renut_gpu::StoreCardsVerifyOn()) {
      const uint64_t hash = sampled ? SampleHash(fetch, t) : ContentHash(fetch, t);
      if (hash != t.last_hash) {
        static uint32_t logged = 0;
        if (logged++ < 32)
          RGPU_WARN("[cards] texture {:08X} (physical {:08X}, {} bytes) changed under clean cards: a writer of guest "
                    "memory that marks none (banjo_renut_store_cards_verify)",
                    t.guest_va, t.sample_pages[0] << 12, bytes);
        banjo::renut_gpu::CountTextureCards(bytes, 3);
        t.last_hash = hash;
        return hash;
      }
    }
    banjo::renut_gpu::CountTextureCards(bytes, 0);
    g_refresh_kind = 2;
    return t.last_hash;
  }
  WaitStreamReadsLocked(t);
  const uint64_t hash = sampled ? SampleHash(fetch, t) : ContentHash(fetch, t);
  t.last_hash = hash;
  t.hash_interval = cards ? CardsInterval() : UINT64_MAX;
  if (cards)
    banjo::renut_gpu::CountTextureCards(0, 1);
  return hash;
}

struct LevelSource {
  const uint8_t *base = nullptr;
  uint32_t pitch_blocks = 0;
  uint32_t height_blocks = 0;
  uint32_t x_blocks = 0, y_blocks = 0, z_offset = 0;
};

void ReadLevel(const TextureFormatInfo &info, const TextureFetch &fetch, const LevelSource &src,
               uint32_t blocks_w, uint32_t blocks_h, uint32_t depth, uint8_t *dst,
               uint32_t dst_row_pitch, uint32_t dst_slice_pitch) {
  const uint32_t gbpb = info.guest_block_bytes;
  const uint32_t hbpb = info.host_block_bytes;
  const uint32_t bpb_log2 = uint32_t(std::countr_zero(gbpb));
  const u32 endian = fetch.Endian();
  const bool is_3d = fetch.Dimension() == TextureDimension::Tex3D;
  const uint32_t run = is_3d ? 1 : TiledRunBlocks(bpb_log2);

  static const bool fused_on = REXCVAR_GET(mw3_untile_fused);
  if (fused_on && fetch.Tiled() && !is_3d && depth == 1 && src.z_offset == 0 &&
      info.conversion == TexelConversion::Copy && hbpb == gbpb && UntileRowFits(gbpb, endian, src.x_blocks)) {
    for (uint32_t y = 0; y < blocks_h; ++y)
      UntileSwapRow2D(src.base, src.pitch_blocks, src.x_blocks, y + src.y_blocks, gbpb, bpb_log2, endian, blocks_w,
                      dst + size_t(y) * dst_row_pitch);
    return;
  }
  static const bool staging_readable = !(IsVulkan() && REXCVAR_GET(renut_vulkan_upload_rows));
  const bool direct = staging_readable && info.conversion == TexelConversion::Copy && hbpb == gbpb;
  thread_local std::vector<uint8_t> t_row;
  const size_t row_size = size_t(blocks_w) * gbpb;
  if (!direct && t_row.size() < row_size)
    t_row.resize(row_size);
  for (uint32_t z = 0; z < depth; ++z) {
    for (uint32_t y = 0; y < blocks_h; ++y) {
      const uint32_t sy = y + src.y_blocks;
      const uint32_t sz = z + src.z_offset;
      uint8_t *out = dst + size_t(z) * dst_slice_pitch + size_t(y) * dst_row_pitch;
      uint8_t *row = direct ? out : t_row.data();
      if (fetch.Tiled()) {
        for (uint32_t x = 0; x < blocks_w;) {
          const uint32_t sx = x + src.x_blocks;
          const uint32_t offset =
              is_3d ? TiledOffset3D(sx, sy, sz, src.pitch_blocks, src.height_blocks, bpb_log2)
                    : TiledOffset2D(sx, sy, src.pitch_blocks, bpb_log2);
          const uint32_t count = std::min(run - sx % run, blocks_w - x);
          std::memcpy(row + size_t(x) * gbpb, src.base + offset, size_t(count) * gbpb);
          x += count;
        }
      } else {
        const size_t offset = (size_t(sz) * src.height_blocks + sy) * src.pitch_blocks * gbpb +
                              size_t(src.x_blocks) * gbpb;
        std::memcpy(row, src.base + offset, row_size);
      }
      SwapEndian(endian, row, row, row_size);
      if (direct)
        continue;
      if (info.conversion == TexelConversion::Copy)
        std::memcpy(out, row, size_t(blocks_w) * hbpb);
      else if (info.decoded_blocks)
        DecodeBlockRow(info.conversion, row, out, blocks_w, dst_row_pitch / info.block_size);
      else
        ConvertTexels(info.conversion, row, out, blocks_w);
    }
  }
}


class UntileHelpers {
public:
  static constexpr u32 kParts = 3;

  void Run(const std::function<void(u32)> &fn) {
    Start();
    {
      std::lock_guard lock(mutex_);
      fn_ = &fn;
      busy_ = 0;
      active_ = true;
      ++generation_;
    }
    wake_.notify_all();
    fn(0);
    std::unique_lock lock(mutex_);
    active_ = false;
    done_.wait(lock, [this] { return busy_ == 0; });
    fn_ = nullptr;
  }

  void Loop(u32 index) {
    banjo::renut_gpu::OnCopyHelperStart(index);
    uint64_t seen = 0;
    for (;;) {
      const std::function<void(u32)> *fn;
      {
        std::unique_lock lock(mutex_);
        wake_.wait(lock, [&] { return generation_ != seen; });
        seen = generation_;
        if (!active_)
          continue;
        fn = fn_;
        ++busy_;
      }
      (*fn)(index + 1);
      {
        std::lock_guard lock(mutex_);
        --busy_;
      }
      done_.notify_one();
    }
  }

private:
  void Start();
  bool started_ = false;
  std::mutex mutex_;
  std::condition_variable wake_, done_;
  uint64_t generation_ = 0;
  u32 busy_ = 0;
  bool active_ = false;
  const std::function<void(u32)> *fn_ = nullptr;
};
UntileHelpers g_untile_helpers;

void UntileHelpers::Start() {
  if (started_)
    return;
  started_ = true;
  banjo::renut_gpu::StartLongLivedThread([] { g_untile_helpers.Loop(0); }, 64 << 10);
  banjo::renut_gpu::StartLongLivedThread([] { g_untile_helpers.Loop(1); }, 64 << 10);
}

bool LevelIsLarge(const TextureFormatInfo &info, uint32_t blocks_w, uint32_t blocks_h, uint32_t depth) {
  return depth == 1 && blocks_h >= 3 * 16 && uint64_t(blocks_w) * blocks_h * info.guest_block_bytes >= (256u << 10);
}

void ReadLevelParallel(const TextureFormatInfo &info, const TextureFetch &fetch, const LevelSource &src,
                       uint32_t blocks_w, uint32_t blocks_h, uint32_t depth, uint8_t *dst, uint32_t dst_row_pitch,
                       uint32_t dst_slice_pitch) {
  static const bool on = REXCVAR_GET(banjo_renut_untile_helpers);
  if (!on || !LevelIsLarge(info, blocks_w, blocks_h, depth)) {
    ReadLevel(info, fetch, src, blocks_w, blocks_h, depth, dst, dst_row_pitch, dst_slice_pitch);
    return;
  }
  constexpr u32 kBands = 4 * UntileHelpers::kParts;
  std::atomic<u32> next{0};
  const std::function<void(u32)> part = [&](u32) {
    for (u32 k; (k = next.fetch_add(1, std::memory_order_relaxed)) < kBands;) {
      const uint32_t y0 = blocks_h * k / kBands, y1 = blocks_h * (k + 1) / kBands;
      if (y1 <= y0)
        continue;
      LevelSource band = src;
      band.y_blocks += y0;
      ReadLevel(info, fetch, band, blocks_w, y1 - y0, 1, dst + size_t(y0) * dst_row_pitch, dst_row_pitch,
                dst_slice_pitch);
    }
  };
  g_untile_helpers.Run(part);
}
struct PendingFill {
  TextureFormatInfo info;
  TextureFetch fetch;
  LevelSource src;
  uint32_t blocks_w, blocks_h, depth;
  uint8_t *dst;
  uint32_t row_pitch, slice_pitch;
};
std::vector<PendingFill> g_pending_fills;

static bool GuestLevelZero(const uint8_t *p, size_t bytes) {
  if (!p || !bytes)
    return false;
  bytes = std::min<size_t>(bytes, 64 * 1024);
  size_t i = 0;
  for (; i + 8 <= bytes; i += 8) {
    uint64_t w;
    std::memcpy(&w, p + i, 8);
    if (w)
      return false;
  }
  for (; i < bytes; ++i)
    if (p[i])
      return false;
  return true;
}
uint64_t g_zero_rechecks = 0, g_zero_reuploads = 0, g_zero_marked = 0;

bool Upload(HostTexture &t, const TextureFetch &fetch, bool defer_read) {
  ::renut::gpu::census::Scope census_scope(::renut::gpu::census::kUpload);
  KnowGuestExtent(fetch, t);
  WaitStreamReadsLocked(t);
  if (::renut::gpu::host_batch::CensusOn()) {
    const uint64_t bytes = uint64_t(t.width) * t.height * 4;
    ::renut::gpu::host_batch::Add(::renut::gpu::host_batch::kUploadCalls);
    ::renut::gpu::host_batch::Add(::renut::gpu::host_batch::kUploadBytes, bytes);
    ::renut::gpu::host_batch::NoteUpload(t.guest_va, t.width, t.height, uint32_t(t.guest_format), bytes);
  }
  FlushResolveMipsLocked(t);
  t.read_interval = CardsInterval() + (defer_read ? 1 : 0);
  t.resolve_signature = 0;
  u32 block_width, block_height;
  FormatBlockSize(fetch.Format(), block_width, block_height);

  auto &s = State();
  plume::RenderCommandList *cmd = s.command_list;
  static const uint32_t kProfileLabel = gpu_profile::Label("texture uploads");
  gpu_profile::Mark(s, kProfileLabel);
  cmd->barriers(plume::RenderBarrierStage::COPY,
                plume::RenderTextureBarrier(t.texture.get(), plume::RenderTextureLayout::COPY_DEST));
  t.layout = plume::RenderTextureLayout::COPY_DEST;

  const bool is_3d_data = fetch.Dimension() == TextureDimension::Tex3D;
  const bool zero_check = fetch.Tiled() && banjo::renut_gpu::ZeroLevelRecheckOn();
  bool any_zero = false;
  const uint32_t slices = is_3d_data ? 1 : t.stacked ? StackedLayers(t) : t.depth;
  const uint32_t bs = t.info.block_size;
  uint64_t total_upload_bytes = 0;
  for (uint32_t level = 0; level < t.mip_levels; ++level) {
    const uint32_t w = std::max(1u, t.width >> level);
    const uint32_t h = std::max(1u, t.height >> level);
    const uint32_t d = is_3d_data ? std::max(1u, t.depth >> level) : 1;
    const uint32_t blocks_w = (w + bs - 1) / bs;
    const uint32_t blocks_h = (h + bs - 1) / bs;

    const TextureLevelLayout layout = GetTextureLevelLayout(fetch, level);
    const uint32_t page = layout.page;
    if (!page)
      continue;
    LevelSource src;
    src.pitch_blocks = layout.pitch_texels / block_width;
    src.height_blocks = layout.height / block_height;
    src.x_blocks = layout.tail_x_blocks;
    src.y_blocks = layout.tail_y_blocks;
    src.z_offset = layout.tail_z;
    const uint32_t level_offset = layout.offset;

    const uint32_t row_bytes = blocks_w * t.info.host_block_bytes;
    const uint32_t row_align = t.info.decoded_blocks ? 256u * bs : 256u;
    const uint32_t row_pitch = (row_bytes + row_align - 1) / row_align * row_align;
    const uint32_t slice_pitch = row_pitch * blocks_h;
    for (uint32_t slice = 0; slice < slices; ++slice) {
      const uint32_t guest_slice = std::min(slice, t.depth - 1);
      src.base = GuestPhysicalPtr<const uint8_t>((page << 12) + level_offset +
                                                 guest_slice * layout.slice_bytes);
      UploadAllocation staging = s.uploads[s.frame].Allocate(uint64_t(slice_pitch) * d, 512);
      if (!staging)
        return false;
      total_upload_bytes += uint64_t(slice_pitch) * d;
      auto *dst = static_cast<uint8_t *>(staging.cpu);
      if (defer_read)
        g_pending_fills.push_back({t.info, fetch, src, blocks_w, blocks_h, d, dst, row_pitch, slice_pitch});
      else
        ReadLevelParallel(t.info, fetch, src, blocks_w, blocks_h, d, dst, row_pitch, slice_pitch);
      if (zero_check && !any_zero)
        any_zero = GuestLevelZero(src.base, size_t(src.pitch_blocks) * src.height_blocks * t.info.guest_block_bytes *
                                                std::max(1u, layout.depth));
      const uint32_t copy_w = std::min(blocks_w * bs, std::max(1u, t.alloc_width >> level));
      const uint32_t copy_h = std::min(blocks_h * bs, std::max(1u, t.alloc_height >> level));
      const plume::RenderBox level_box(0, 0, int32_t(copy_w), int32_t(copy_h), 0, int32_t(d));
      const bool vulkan = UsesVulkanBindings();
      const uint32_t row_texels = row_pitch / t.info.host_block_bytes * bs;
      if (is_3d_data && t.stacked) {
        for (uint32_t z = 0; z < d; ++z) {
          cmd->copyTextureRegion(
              plume::RenderTextureCopyLocation::Subresource(t.texture.get(), level, z),
              plume::RenderTextureCopyLocation::PlacedFootprint(
                  staging.ref.ref, t.info.host, copy_w, copy_h, 1, row_texels,
                  staging.ref.offset + uint64_t(z) * slice_pitch),
              0, 0, 0, nullptr);
        }
      } else if (vulkan && d > 1 && copy_h != blocks_h * bs) {
        for (uint32_t z = 0; z < d; ++z) {
          cmd->copyTextureRegion(
              plume::RenderTextureCopyLocation::Subresource(t.texture.get(), level, slice),
              plume::RenderTextureCopyLocation::PlacedFootprint(
                  staging.ref.ref, t.info.host, copy_w, copy_h, 1, row_texels,
                  staging.ref.offset + uint64_t(z) * slice_pitch),
              0, 0, z, nullptr);
        }
      } else {
        cmd->copyTextureRegion(
            plume::RenderTextureCopyLocation::Subresource(t.texture.get(), level, slice),
            plume::RenderTextureCopyLocation::PlacedFootprint(
                staging.ref.ref, t.info.host, vulkan ? copy_w : blocks_w * bs,
                vulkan ? copy_h : blocks_h * bs, d, row_texels, staging.ref.offset),
            0, 0, 0, !vulkan && t.info.decoded_blocks ? &level_box : nullptr);
      }
    }
  }
  const bool was_zero = t.zero_levels;
  t.zero_levels = zero_check && any_zero;
  if (t.zero_levels) {
    t.zero_hash = ContentHash(fetch, t);
    t.zero_check_frame = g_frame;
    if (!was_zero)
      ++g_zero_marked;
  }
  banjo::renut_gpu::NoteWorkloadTexUpload(total_upload_bytes);
  return true;
}

uint32_t ExtraLevels(RenderScale scale) {
  const float factor = scale.Factor();
  return factor > 4.0f ? 3 : factor > 2.0f ? 2 : factor > 1.0f ? 1 : 0;
}

REXCVAR_DEFINE_BOOL(asura_renut_stacked_resolve_alias, false, "Banjo/Renut",
                    "From asura-nx: a stacked texture over a colour resolve's tiled slices takes them from the resolve "
                    "(UE3's colour-grading LUT), and tall 32-wide colour targets stay at 1x. false: as before. Read at "
                    "start")
    .lifecycle(::rex::cvar::Lifecycle::kInitOnly);
inline bool AsuraStackedResolveAliasOn() {
  static std::atomic<int8_t> on_latch{0};
  const bool on = ::rex::LatchedFlag(on_latch, [&] { return bool(REXCVAR_GET(asura_renut_stacked_resolve_alias)); });
  return on;
}

bool Create(HostTexture &t, const TextureFetch &fetch, bool render_target,
            plume::RenderFormat rt_format, bool swap_red_blue = false, RenderScale scale = {},
            bool host_levels = false) {
  const bool own_format =
      render_target || (AsuraStackedResolveAliasOn() && rt_format != plume::RenderFormat::UNKNOWN);
  ++g_texture_epoch;
  t.base_page = fetch.BasePage();
  BumpTextureBindings(t);
  u32 width, height, depth;
  fetch.Size(width, height, depth);
  t.dimension = HostDimension(fetch);
  t.guest_format = fetch.Format();
  t.info = GetTextureFormatInfo(fetch.Format(), AllSigned(fetch));
  if (banjo::renut_gpu::DiagFormatsOn()) {
    static std::vector<uint32_t> seen;
    const plume::RenderFormat host = own_format ? rt_format : t.info.host;
    const uint32_t key = u32(fetch.Format()) << 16 | u32(host) << 1 | (render_target ? 1u : 0u);
    if (seen.size() < 96 && std::find(seen.begin(), seen.end(), key) == seen.end()) {
      seen.push_back(key);
      RGPU_INFO("[formats] first {} of guest format {} ({}): host format {}, {}x{}",
                render_target ? "resolve destination" : "texture", u32(fetch.Format()),
                GpuTextureFormatName(u32(fetch.Format())), int(host), width, height);
    }
  }
  t.width = width;
  t.height = height;
  t.depth = depth;
  t.scale = scale;
  const u32 largest = std::max({width, height, fetch.Dimension() == TextureDimension::Tex3D ? depth : 1u});
  const u32 size_levels = 32 - u32(std::countl_zero(largest));
  t.mip_levels = own_format ? 1 : std::min(fetch.MaxMipLevel() + 1, size_levels);
  t.render_target = render_target;
  plume::RenderFormat format = own_format ? rt_format : t.info.host;
  if (format == plume::RenderFormat::UNKNOWN)
    return false;

  plume::RenderDevice *device = Video::Device();
  plume::RenderTextureDesc desc;
  plume::RenderTextureViewDesc view_desc;
  const uint32_t bs = render_target || t.info.decoded_blocks ? 1 : t.info.block_size;
  const uint32_t w = scale.Size((t.width + bs - 1) / bs * bs);
  const uint32_t h = scale.Size((t.height + bs - 1) / bs * bs);
  t.extra_levels = 0;
  static const bool dest_levels = REXCVAR_GET(nier_resolve_dest_levels);
  if (dest_levels && render_target && host_levels && t.dimension == TextureDimension::Tex2D && !fetch.Stacked() &&
      !banjo::renut_gpu::HostMipsOn())
    t.mip_levels = std::max(1u, std::min({fetch.MaxMipLevel() + 1, size_levels,
                                          32 - u32(std::countl_zero(std::max(w, h)))}));
  if (render_target && host_levels && t.dimension == TextureDimension::Tex2D &&
      State().texture_mip_ps && banjo::renut_gpu::HostMipsOn()) {
    const uint32_t host_levels_max = 32 - uint32_t(std::countl_zero(std::max(w, h)));
    t.extra_levels = std::min(ExtraLevels(scale), host_levels_max - 1);
    t.mip_levels += t.extra_levels;
  }
  t.stacked = fetch.Dimension() == TextureDimension::Tex2D && fetch.Stacked();
  if (IsDeko3D() && !render_target && fetch.Dimension() == TextureDimension::Tex3D && t.mip_levels == 1 &&
      t.depth >= 2 && banjo::renut_gpu::Deko3DVolumeAsArrayOn())
    t.stacked = true;
  switch (t.dimension) {
  case TextureDimension::Tex3D:
    if (t.stacked) {
      desc = plume::RenderTextureDesc::Texture(plume::RenderTextureDimension::TEXTURE_2D, w, h, 1,
                                               t.mip_levels, StackedLayers(t), format);
      view_desc = plume::RenderTextureViewDesc::Texture2D(format);
    } else {
      desc = plume::RenderTextureDesc::Texture3D(w, h, t.depth, t.mip_levels, format);
      view_desc = plume::RenderTextureViewDesc::Texture3D(format);
    }
    break;
  case TextureDimension::Cube:
    desc = plume::RenderTextureDesc::Texture(plume::RenderTextureDimension::TEXTURE_2D, w, h, 1,
                                             t.mip_levels, 6, format,
                                             plume::RenderTextureFlag::CUBE);
    view_desc = plume::RenderTextureViewDesc::TextureCube(format);
    t.depth = 6;
    break;
  default:
    desc = plume::RenderTextureDesc::Texture2D(w, h, t.mip_levels, format);
    view_desc = plume::RenderTextureViewDesc::Texture2D(format);
    t.depth = 1;
    break;
  }
  if (render_target || (own_format && IsDeko3D() && t.stacked))
    desc.flags |= plume::RenderTextureFlag::RENDER_TARGET;
  if (t.dimension == TextureDimension::Tex3D) {
    static std::atomic<bool> logged_stacked{false}, logged_volume{false};
    std::atomic<bool> &logged = t.stacked ? logged_stacked : logged_volume;
    if (!logged.exchange(true, std::memory_order_relaxed))
      RGPU_INFO("[textures] first {} texture: {}x{}x{}, {} levels, host format {}",
                t.stacked ? "stacked (2D array)" : "volume (3D)", w, h, t.depth, t.mip_levels, int(format));
  }
  t.host_format = format;
  t.alloc_width = w;
  t.alloc_height = h;
  const uint32_t max_size = scale.Factor() > 1.0f ? kMaxTextureSize * 2 : kMaxTextureSize;
  if (w > max_size || h > max_size || t.depth > kMaxTextureSize)
    return false;
  static const bool pool = REXCVAR_GET(blur_renut_texture_pool);
  t.pool_texture = nullptr;
  if (pool && render_target)
    t.texture = Video::TakePooledLocked(desc);
  const bool pooled = t.texture != nullptr;
  if (!pooled)
    t.texture = device->createTexture(desc);
  if (!TextureCreated(t.texture.get())) {
    t.texture.reset();
    ReportDeviceLost(device);
    return false;
  }
  if (pool && render_target) {
    t.pool_desc = desc;
    t.pool_texture = t.texture.get();
  }
  if (!pooled)
    t.texture->setName("renut texture");

  view_desc.mipLevels = t.mip_levels;
  view_desc.componentMapping = SwizzleMapping(fetch.Swizzle(), swap_red_blue, format);
  t.view_desc = view_desc;
  t.view_swizzle = fetch.Swizzle();
  t.view_swap_red_blue = swap_red_blue;
  t.view = t.texture->createTextureView(view_desc);
  if (!t.view)
    return false;
  t.layout = plume::RenderTextureLayout::UNKNOWN;
  t.slot = Video::AllocateTextureSlotLocked();
  if (t.slot == kInvalidDescriptor)
    return false;
  Video::SetTextureSlotLocked(t.slot, t.texture.get(), t.view.get());
  return true;
}

void MaskedDesc(const TextureFetch &fetch, u32 out[6]) {
  for (int i = 0; i < 6; ++i)
    out[i] = fetch.dword[i] & kDescMask[i];
}

void Retire(HostTexture &t) {
  t.mips_pending = false;
  ++g_texture_epoch;
  BumpTextureBindings(t);
  DepthHandOverForgetLocked(t);
  CascadeLayersForgetTextureLocked(t);
  if (t.slot != UINT32_MAX && t.slot != kInvalidDescriptor)
    Video::FreeTextureSlotLocked(t.slot);
  t.slot = UINT32_MAX;
  for (HostTexture::SwizzleView &v : t.swizzle_views) {
    Video::FreeTextureSlotLocked(v.slot);
    Video::RetireLocked(std::move(v.view));
  }
  t.swizzle_views.clear();
  if (t.level0_slot != UINT32_MAX && t.level0_slot != kInvalidDescriptor)
    Video::FreeTextureSlotLocked(t.level0_slot);
  t.level0_slot = UINT32_MAX;
  Video::RetireLocked(std::move(t.level0_view));
  Video::RetireLocked(std::move(t.copy_framebuffer));
  if (t.dmc_depth_float_framebuffer) [[unlikely]]
    Video::RetireLocked(std::move(t.dmc_depth_float_framebuffer));
  if (!t.stacked_layer_framebuffers.empty() || !t.stacked_layer_views.empty()) [[unlikely]] {
    for (auto &fb : t.stacked_layer_framebuffers)
      Video::RetireLocked(std::move(fb));
    t.stacked_layer_framebuffers.clear();
    for (auto &lv : t.stacked_layer_views)
      Video::RetireLocked(std::move(lv));
    t.stacked_layer_views.clear();
  }
  Video::RetireLocked(std::move(t.view));
  if (t.texture && t.pool_texture == t.texture.get())
    Video::RetirePooledLocked(std::move(t.texture), t.pool_desc);
  else
    Video::RetireLocked(std::move(t.texture));
  t.pool_texture = nullptr;
  if (t.words) {
    for (HostTexture::WordsView &v : t.words_views) {
      if (v.slot != UINT32_MAX && v.slot != kInvalidDescriptor)
        Video::FreeTextureSlotLocked(v.slot);
      Video::RetireLocked(std::move(v.view));
    }
    t.words_views.clear();
    Video::RetireLocked(std::move(t.depth_framebuffer));
    Retire(*t.words);
    t.words.reset();
    std::erase_if(g_depth_words, [&t](const auto &entry) { return entry.second == &t; });
  }
  if (t.render_target) {
    std::erase_if(g_resolve_targets, [&t](const auto &entry) { return entry.second == &t; });
    for (auto it = g_resolve_targets_previous.begin(); it != g_resolve_targets_previous.end();) {
      auto &p = it->second;
      if (p[1] == &t)
        p[1] = nullptr;
      if (p[0] == &t) {
        p[0] = p[1];
        p[1] = nullptr;
      }
      it = p[0] ? std::next(it) : g_resolve_targets_previous.erase(it);
    }
  }
}

bool SameData(const u32 a[6], const u32 b[6]) {
  constexpr u32 kDimensionMask = 0x600u;
  return a[1] == b[1] && a[2] == b[2] && (a[5] & kDimensionMask) == (b[5] & kDimensionMask);
}

u32 BaseOfTwin(u32 format) {
  switch (format) {
  case 50: return 6;
  case 54: return 7;
  case 55: return 16;
  case 56: return 17;
  default: return format;
  }
}

bool SameDataOrTwin(const u32 a[6], const u32 b[6]) {
  if (SameData(a, b))
    return true;
  constexpr u32 kFormatBits = 0x3Fu;
  constexpr u32 kDimensionMask = 0x600u;
  return ((a[1] ^ b[1]) & ~kFormatBits) == 0 && BaseOfTwin(a[1] & kFormatBits) == BaseOfTwin(b[1] & kFormatBits) &&
         a[2] == b[2] && (a[5] & kDimensionMask) == (b[5] & kDimensionMask);
}

bool SignsOnly(const u32 a[6], const u32 b[6]) {
  constexpr u32 kSigns = 0x3FCu;
  if (((a[0] ^ b[0]) & ~kSigns) != 0 || std::memcmp(a + 1, b + 1, 5 * sizeof(u32)) != 0)
    return false;
  const auto all_signed = [](u32 w) { return (w & kSigns) == 0x154u; };
  return all_signed(a[0]) == all_signed(b[0]) && banjo::renut_gpu::TextureKeepOnSignsOn();
}

HostTexture *DepthWordsSource(const TextureFetch &fetch);

HostTexture *ResolvedAlias(u32 texture_va, const TextureFetch &fetch, const u32 desc[6]) {
  auto it = g_resolve_targets.find(fetch.BasePage());
  if (it == g_resolve_targets.end())
    return nullptr;
  HostTexture *resolved = it->second;
  if (resolved->guest_va == texture_va || !resolved->texture)
    return nullptr;
  if (SameDataOrTwin(resolved->desc, desc))
    return resolved;
  if (banjo::renut_gpu::ExpandAliasOn()) {
    constexpr u32 kFormatBits = 0x3Fu;
    constexpr u32 kDimensionMask = 0x600u;
    const u32 a = resolved->desc[1] & kFormatBits, b = desc[1] & kFormatBits;
    const auto twins = [](u32 x, u32 y) { return x >= 27 && x <= 29 && y == x + 3; };
    const bool half = resolved->host_format == plume::RenderFormat::R16_FLOAT ||
                      resolved->host_format == plume::RenderFormat::R16G16_FLOAT ||
                      resolved->host_format == plume::RenderFormat::R16G16B16A16_FLOAT;
    if (half && (twins(a, b) || twins(b, a)) && ((resolved->desc[1] ^ desc[1]) & ~kFormatBits) == 0 &&
        resolved->desc[2] == desc[2] && ((resolved->desc[5] ^ desc[5]) & kDimensionMask) == 0) {
      static uint32_t logged = 0;
      if (logged++ < 8)
        RGPU_INFO("[renut] texture {:08X} (format {}) reads resolve destination {:08X} ({}x{} format {}) through its "
                  "texture (blur_renut_expand_alias)", texture_va, b, resolved->guest_va, resolved->width,
                  resolved->height, a);
      return resolved;
    }
  }
  if (!g_resolve_targets_previous.empty() && !(resolved->words && DepthWordsSource(fetch) == resolved)) {
    auto p = g_resolve_targets_previous.find(fetch.BasePage());
    if (p != g_resolve_targets_previous.end()) {
      for (HostTexture *earlier : p->second) {
        if (earlier && earlier->texture && earlier->guest_va != texture_va && SameData(earlier->desc, desc)) {
          static uint32_t logged = 0;
          if (logged++ < 16)
            RGPU_INFO("[renut] texture {:08X} (format {}) reads the earlier resolve destination {:08X} ({}x{}) of its "
                      "page, not the latest {:08X} (format {}) (sasrt_resolve_alias_previous)", texture_va,
                      u32(fetch.Format()), earlier->guest_va, earlier->width, earlier->height, resolved->guest_va,
                      u32(resolved->guest_format));
          return earlier;
        }
      }
    }
  }
  return nullptr;
}

HostTexture *DepthWordsSource(const TextureFetch &fetch) {
  if (fetch.Format() != GpuTextureFormat::Fmt8_8_8_8 || g_depth_words.empty())
    return nullptr;
  auto it = g_depth_words.find(fetch.BasePage());
  if (it == g_depth_words.end())
    return nullptr;
  HostTexture *source = it->second;
  u32 width, height, depth;
  fetch.Size(width, height, depth);
  if (!source->words || source->width != width || source->height != height)
    return nullptr;
  return source;
}

uint32_t WordsViewSlot(HostTexture &t, HostTexture &source, u32 swizzle) {
  if (!banjo::renut_gpu::DepthWordsViewOn() || !source.words || !source.words->texture ||
      t.host_format != kDepthResolveWordsFormat || t.dimension != TextureDimension::Tex2D || t.stacked ||
      t.mip_levels != 1 || t.alloc_width != source.words->alloc_width || t.alloc_height != source.words->alloc_height)
    return UINT32_MAX;
  for (const HostTexture::WordsView &v : source.words_views) {
    if (v.swizzle == swizzle)
      return v.slot;
  }
  plume::RenderTextureViewDesc desc = t.view_desc;
  desc.mipLevels = 1;
  desc.componentMapping = SwizzleMapping(swizzle, t.view_swap_red_blue, t.host_format);
  HostTexture::WordsView v;
  v.swizzle = swizzle;
  v.view = source.words->texture->createTextureView(desc);
  if (!v.view)
    return UINT32_MAX;
  v.slot = Video::AllocateTextureSlotLocked();
  if (v.slot == kInvalidDescriptor) {
    Video::RetireLocked(std::move(v.view));
    return UINT32_MAX;
  }
  Video::SetTextureSlotLocked(v.slot, source.words->texture.get(), v.view.get());
  ++g_texture_epoch;
  source.words_views.push_back(std::move(v));
  return source.words_views.back().slot;
}

void CopyDepthWords(HostTexture &t, HostTexture &source) {
  if (t.copied_resolve == source.resolves)
    return;
  FlushResolveMipsLocked(t);
  ++g_texture_epoch;
  plume::RenderCommandList *cmd = State().command_list;
  TransitionTextureLocked(source.words.get(), plume::RenderTextureLayout::COPY_SOURCE);
  TransitionTextureLocked(&t, plume::RenderTextureLayout::COPY_DEST);
  const uint32_t copy_w = std::min({t.scale.Size(t.width), t.alloc_width, source.words->alloc_width});
  const uint32_t copy_h = std::min({t.scale.Size(t.height), t.alloc_height, source.words->alloc_height});
  if (copy_w != t.scale.Size(t.width) || copy_h != t.scale.Size(t.height)) {
    static uint32_t logged = 0;
    if (logged++ < 16)
      RGPU_WARN("[renut] depth words copy into {:08X} clamped to {}x{} (its image {}x{}, the words {}x{}, the scale's "
                "size {}x{})", t.guest_va, copy_w, copy_h, t.alloc_width, t.alloc_height, source.words->alloc_width,
                source.words->alloc_height, t.scale.Size(t.width), t.scale.Size(t.height));
  }
  const plume::RenderBox box(0, 0, int32_t(copy_w), int32_t(copy_h));
  t.resolve_signature = 0;
  cmd->copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(t.texture.get(), 0, 0),
                         plume::RenderTextureCopyLocation::Subresource(source.words->texture.get()),
                         0, 0, 0, &box);
  t.copied_resolve = source.resolves;
  t.uploaded = true;
}

HostTexture *StackedResolveSource(const TextureFetch &fetch) {
  if (fetch.Dimension() != TextureDimension::Tex2D || !fetch.Stacked() ||
      !fetch.Tiled() || g_resolve_targets.empty())
    return nullptr;
  auto it = g_resolve_targets.find(fetch.BasePage());
  if (it == g_resolve_targets.end() || !it->second)
    return nullptr;
  HostTexture *source = it->second;
  if (!source->texture || source->dimension != TextureDimension::Tex2D ||
      source->stacked || source->words ||
      source->guest_format != fetch.Format())
    return nullptr;
  u32 width, height, depth;
  fetch.Size(width, height, depth);
  const u32 slice_stride = (height + 31u) & ~31u;
  if (width == 0 || height == 0 || depth < 2 || source->width != width ||
      source->height < slice_stride * (depth - 1u) + height)
    return nullptr;
  return source;
}

uint32_t Level0Slot(HostTexture &t);

void CopyStackedResolve(HostTexture &t, HostTexture &source) {
  if (source.color_resolve_seq == 0 ||
      t.copied_resolve == source.color_resolve_seq)
    return;
  FlushResolveMipsLocked(source);
  auto &s = State();
  plume::RenderCommandList *cmd = s.command_list;
  if (!cmd || !t.texture || !source.texture)
    return;
  const uint32_t slice_stride = (t.height + 31u) & ~31u;
  const uint32_t copy_w =
      std::min({t.scale.Size(t.width), t.alloc_width, source.alloc_width});
  const uint32_t copy_h = std::min(t.scale.Size(t.height), t.alloc_height);
  const uint32_t layers = StackedLayers(t);
  if (IsDeko3D() && s.resolve_copy_ps && s.present_vs && t.stacked &&
      t.host_format == source.host_format && layers > 0 && copy_w > 0 &&
      copy_h > 0) {
    auto &pipeline = s.resolve_copy_pipelines[uint32_t(t.host_format)];
    if (!pipeline) {
      plume::RenderGraphicsPipelineDesc pdesc;
      pdesc.pipelineLayout = s.utility_layout.get();
      pdesc.vertexShader = s.present_vs.get();
      pdesc.pixelShader = s.resolve_copy_ps.get();
      pdesc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
      pdesc.cullMode = plume::RenderCullMode::NONE;
      pdesc.renderTargetCount = 1;
      pdesc.renderTargetFormat[0] = t.host_format;
      pdesc.renderTargetBlend[0] = plume::RenderBlendDesc::Copy();
      pdesc.depthTargetFormat = plume::RenderFormat::UNKNOWN;
      pipeline = s.device->createGraphicsPipeline(pdesc);
      if (pipeline)
        pipeline->setName("renut resolve copy");
    }
    const uint32_t source_slot = Level0Slot(source);
    bool ready = pipeline != nullptr && source_slot != kInvalidDescriptor;
    if (ready && t.stacked_layer_framebuffers.size() < layers) {
      t.stacked_layer_views.reserve(layers);
      t.stacked_layer_framebuffers.reserve(layers);
      for (uint32_t z = uint32_t(t.stacked_layer_framebuffers.size());
           z < layers; ++z) {
        plume::RenderTextureViewDesc vdesc =
            plume::RenderTextureViewDesc::Texture2D(t.host_format);
        vdesc.mipSlice = 0;
        vdesc.mipLevels = 1;
        vdesc.arrayIndex = z;
        vdesc.arraySize = 1;
        auto lv = t.texture->createTextureView(vdesc);
        if (!lv) {
          ready = false;
          break;
        }
        const plume::RenderTexture *att = t.texture.get();
        const plume::RenderTextureView *att_view = lv.get();
        plume::RenderFramebufferDesc fbdesc(&att, 1);
        fbdesc.colorAttachmentViews = &att_view;
        auto fb = s.device->createFramebuffer(fbdesc);
        if (!fb) {
          Video::RetireLocked(std::move(lv));
          ready = false;
          break;
        }
        t.stacked_layer_views.push_back(std::move(lv));
        t.stacked_layer_framebuffers.push_back(std::move(fb));
      }
    }
    if (ready) {
      static uint32_t kCopyStackedLabel = UINT32_MAX;
      const bool timed = gpu_profile::Timed();
      if (timed) {
        if (kCopyStackedLabel == UINT32_MAX)
          kCopyStackedLabel = gpu_profile::Label("CopyStackedResolve (3D)");
        gpu_profile::Mark(s, kCopyStackedLabel);
      }
      TransitionTextureLocked(&source, plume::RenderTextureLayout::SHADER_READ);
      TransitionTextureLocked(&t, plume::RenderTextureLayout::COLOR_WRITE);
      bool bound = false;
      for (uint32_t z = 0; z < layers; ++z) {
        const uint32_t src_z = std::min(z, t.depth - 1u);
        const uint32_t src_y = source.scale.Size(src_z * slice_stride);
        if (src_y >= source.alloc_height)
          break;
        const uint32_t h = std::min(copy_h, source.alloc_height - src_y);
        if (h == 0)
          break;
        cmd->setFramebuffer(t.stacked_layer_framebuffers[z].get());
        if (!bound) {
          cmd->setViewports(plume::RenderViewport(
              0.0f, 0.0f, float(t.alloc_width), float(t.alloc_height)));
          cmd->setGraphicsPipelineLayout(s.utility_layout.get());
          cmd->setPipeline(pipeline.get());
          cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
          cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);
          bound = true;
        }
        cmd->setScissors(plume::RenderRect(0, 0, int32_t(copy_w), int32_t(h)));
        UtilityPush push{};
        push.scale[0] = 1.0f;
        push.scale[1] = 1.0f;
        push.translate[0] = 0.0f;
        push.translate[1] = float(src_y);
        push.texture_index = source_slot;
        push.sampler_index = kPointClampSamplerSlot;
        cmd->setGraphicsPushConstants(0, &push, 0, sizeof(push));
        if (timed)
          gpu_profile::CountDraw(s, kCopyStackedLabel);
        cmd->drawInstanced(3, 1, 0, 0);
      }
      TransitionTextureLocked(&t, plume::RenderTextureLayout::SHADER_READ);
      if (bound)
        ForgetBoundGraphicsStateLocked();
      t.copied_resolve = source.color_resolve_seq;
      t.uploaded = true;
      static uint32_t logged_3d = 0;
      if (logged_3d++ < 8)
        RGPU_INFO("[renut] copied {} slices ({}x{}, stride {}) via 3D draw "
                  "from 2D resolve {:08X} ({}x{}) into stacked {:08X}",
                  t.depth, copy_w, copy_h, slice_stride, source.guest_va,
                  source.width, source.height, t.guest_va);
      return;
    }
  }
  TransitionTextureLocked(&source, plume::RenderTextureLayout::COPY_SOURCE);
  TransitionTextureLocked(&t, plume::RenderTextureLayout::COPY_DEST);
  for (uint32_t z = 0; z < layers; ++z) {
    const uint32_t src_z = std::min(z, t.depth - 1u);
    const uint32_t src_y = source.scale.Size(src_z * slice_stride);
    if (src_y >= source.alloc_height)
      break;
    const uint32_t h = std::min(copy_h, source.alloc_height - src_y);
    if (h == 0 || copy_w == 0)
      break;
    const plume::RenderBox box(0, int32_t(src_y), int32_t(copy_w),
                               int32_t(src_y + h));
    cmd->copyTextureRegion(
        plume::RenderTextureCopyLocation::Subresource(t.texture.get(), 0, z),
        plume::RenderTextureCopyLocation::Subresource(source.texture.get(), 0,
                                                      0),
        0, 0, 0, &box);
  }
  t.copied_resolve = source.color_resolve_seq;
  t.uploaded = true;
  static uint32_t logged = 0;
  if (logged++ < 8)
    RGPU_INFO("[renut] copied {} slices ({}x{}, stride {}) from 2D resolve "
              "{:08X} ({}x{}) into stacked {:08X}",
              t.depth, copy_w, copy_h, slice_stride, source.guest_va,
              source.width, source.height, t.guest_va);
}

bool ConvertibleResolveFormat(plume::RenderFormat f) {
  switch (f) {
  case plume::RenderFormat::R8G8B8A8_UNORM:
  case plume::RenderFormat::B8G8R8A8_UNORM:
  case plume::RenderFormat::R16G16B16A16_UNORM:
  case plume::RenderFormat::R10G10B10A2_UNORM:
  case plume::RenderFormat::R16G16B16A16_FLOAT:
  case plume::RenderFormat::R16G16_UNORM:
  case plume::RenderFormat::R16G16_FLOAT:
  case plume::RenderFormat::R16_FLOAT:
  case plume::RenderFormat::R32_FLOAT:
  case plume::RenderFormat::R32G32_FLOAT:
    return true;
  case plume::RenderFormat::R11G11B10_FLOAT: {
    static const bool on = REXCVAR_QUERY(bool, asura_renut_fixed16_bias);
    return on;
  }
  default:
    return false;
  }
}

std::atomic<uint64_t> g_rt_made[8];
std::atomic<uint64_t> g_rt_released_memory{0}, g_rt_released_idle{0}, g_rt_released_cold{0};
void CountRtRelease(const HostTexture *t, std::atomic<uint64_t> &n) {
  if (t && t->render_target)
    n.fetch_add(1, std::memory_order_relaxed);
}

HostTexture *ResolveTarget(u32 texture_va, plume::RenderFormat format, RenderScale scale,
                           const d3d::TextureFetchConstant *header_format, bool depth,
                           TextureFetch &fetch, uint32_t cover_pixels = 0) {
  if (!texture_va)
    return nullptr;
  if (!header_format) {
    const auto *header = GuestPtr<const d3d::BaseTexture>(texture_va);
    if (!header)
      return nullptr;
    header_format = &header->Format;
  }
  fetch = TextureFetch::FromHeader(*header_format);
  if (!fetch.IsTexture())
    return nullptr;
  u32 desc[6];
  MaskedDesc(fetch, desc);

  auto &slot = TextureSlot(texture_va);
  const bool keep_other_format =
      slot && !depth && cover_pixels != 0 && slot->render_target && slot->texture && slot->host_format != format &&
      std::memcmp(slot->desc, desc, sizeof(desc)) == 0 && slot->scale == scale &&
      slot->alloc_width == scale.Size(slot->width) && slot->alloc_height == scale.Size(slot->height) &&
      cover_pixels < slot->width * slot->height && slot->dimension == TextureDimension::Tex2D && !slot->stacked &&
      ConvertibleResolveFormat(format) && ConvertibleResolveFormat(slot->host_format) &&
      banjo::renut_gpu::ResolveKeepDestOn();
  if (keep_other_format) {
    static uint32_t logged = 0;
    if (logged++ < 8)
      RGPU_INFO("[renut] resolve of {} pixels (format {}) into {:08X} ({}x{} format {}) keeps it and converts "
                "(blur_renut_resolve_keep_dest)", cover_pixels, u32(format), texture_va, slot->width, slot->height,
                u32(slot->host_format));
  } else if (slot && !depth && cover_pixels != 0 && slot->render_target && slot->host_format != format &&
             cover_pixels < slot->width * slot->height) {
    static uint32_t logged = 0;
    if (logged++ < 8)
      RGPU_INFO("[renut] resolve of {} pixels (format {}) into {:08X} ({}x{} format {}) makes it again: desc {} scale "
                "{} formats {}/{}", cover_pixels, u32(format), texture_va, slot->width, slot->height,
                u32(slot->host_format), std::memcmp(slot->desc, desc, sizeof(desc)) == 0 ? "same" : "differs",
                slot->scale == scale ? "same" : "differs", ConvertibleResolveFormat(format),
                ConvertibleResolveFormat(slot->host_format));
  }
  static const bool probe_kept = REXCVAR_GET(sasrt_gpu_words_probe_kept);
  bool carry_words = false, carried_wanted = false;
  uint32_t carried_probe = 0;
  std::unique_ptr<HostTexture> carry_from;
  {
    uint32_t why = 0;
    if (!slot)
      why = 1;
    else if (!keep_other_format) {
      if (!slot->render_target)
        why = 2;
      else if (std::memcmp(slot->desc, desc, sizeof(desc)) != 0)
        why = 3;
      else if (!slot->texture)
        why = 4;
      else if (slot->host_format != format)
        why = 5;
      else if (slot->scale != scale)
        why = 6;
      else if (slot->alloc_width != scale.Size(slot->width) || slot->alloc_height != scale.Size(slot->height))
        why = 7;
    }
    if (why)
      g_rt_made[why].fetch_add(1, std::memory_order_relaxed);
  }
  if (slot && !keep_other_format && (!slot->render_target || std::memcmp(slot->desc, desc, sizeof(desc)) != 0 ||
               !slot->texture || slot->host_format != format || slot->scale != scale ||
               slot->alloc_width != scale.Size(slot->width) || slot->alloc_height != scale.Size(slot->height))) {
    if (probe_kept && slot->host_format == format) {
      carry_words = true;
      carried_wanted = slot->words_wanted;
      carried_probe = slot->words_probe;
    }
    static const int32_t carry_mode = REXCVAR_GET(sasrt_resolve_remake_carry);
    if (carry_mode > 0 && (depth || carry_mode >= 2) && slot->render_target && slot->texture &&
        slot->host_format == format && std::memcmp(slot->desc, desc, sizeof(desc)) == 0 && slot->resolves > 0 &&
        slot->dimension == TextureDimension::Tex2D && !slot->stacked && slot->mip_levels == 1 &&
        slot->extra_levels == 0)
      carry_from = std::move(slot);
    if (slot) {
      Retire(*slot);
      slot.reset();
    }
  }
  if (!slot) {
    slot = std::make_unique<HostTexture>();
    slot->guest_va = texture_va;
    std::memcpy(slot->desc, desc, sizeof(desc));
    if (!Create(*slot, fetch, true, format, !depth && (fetch.Swizzle() & 7) != 0, scale, !depth)) {
      RGPU_ERROR("Resolve destination {:08X}: {}x{} target creation failed", texture_va,
                 slot->width, slot->height);
      Retire(*slot);
      if (carry_from)
        Retire(*carry_from);
      return nullptr;
    }
    if (carry_words) {
      slot->words_wanted = carried_wanted;
      slot->words_probe = carried_probe;
      static uint64_t kept_n = 0;
      if (const uint64_t n = ++kept_n; n <= 4 || (n & (n - 1)) == 0)
        RGPU_INFO("[renut] resolve destination {:08X} made again kept its depth words state (wanted {}, probe {}; {} "
                  "so far, sasrt_gpu_words_probe_kept)", texture_va, carried_wanted, carried_probe, n);
    }
    if (plume::RenderCommandList *cmd = Video::CommandListLocked()) {
      TransitionTextureLocked(slot.get(), plume::RenderTextureLayout::COLOR_WRITE);
      cmd->discardTexture(slot->texture.get());
    }
    if (carry_from) {
      const bool carried = SasrtCarryResolveContentLocked(carry_from.get(), slot.get());
      ++(carried ? g_resolve_carried : g_resolve_carry_failed);
      const uint64_t n = g_resolve_carried + g_resolve_carry_failed;
      if (n <= 8 || (n & (n - 1)) == 0)
        RGPU_INFO("[renut] resolve destination {:08X} ({}x{}, {}) made again at {}x{}: its content {} ({} carried, {} "
                  "not, so far; sasrt_resolve_remake_carry)", texture_va, slot->width, slot->height,
                  depth ? "depth" : "colour", slot->alloc_width, slot->alloc_height,
                  carried ? "drawn into the new image" : "NOT carried", g_resolve_carried, g_resolve_carry_failed);
      if (carried)
        slot->resolves = carry_from->resolves;
      Retire(*carry_from);
      carry_from.reset();
    }
  }
  slot->gpu_written = true;
  NoteResolvedTextureVa(texture_va);
  slot->uploaded = true;
  slot->used_frame = g_frame;
  HostTexture *&entry = g_resolve_targets[fetch.BasePage()];
  if (entry != slot.get()) {
    static const bool keep_previous = REXCVAR_GET(sasrt_resolve_alias_previous);
    if (keep_previous && entry) {
      auto &p = g_resolve_targets_previous[fetch.BasePage()];
      if (p[0] != entry) {
        p[1] = p[0] == slot.get() ? p[1] : p[0];
        p[0] = entry;
      }
      if (p[1] == slot.get() || p[1] == p[0])
        p[1] = nullptr;
    }
    entry = slot.get();
    ++g_texture_epoch;
    BumpTexturePage(fetch.BasePage());
  }
  return slot.get();
}

}

namespace {

void ApplyUnlocksLocked() {
  std::vector<u32> unlocked;
  {
    std::lock_guard lock(g_unlocked_mutex);
    if (g_unlocked.empty())
      return;
    unlocked.swap(g_unlocked);
  }
  for (u32 va : unlocked) {
    auto it = g_textures.find(va);
    if (it != g_textures.end() && it->second) {
      it->second->unlocked = true;
      it->second->unlock_frame = g_frame;
      it->second->lock_driven = true;
    }
  }
}

uint64_t g_row_uploads[3] = {};
bool UploadDirtyRowsLocked(HostTexture &t, const TextureFetch &fetch) {
  static const bool on = REXCVAR_GET(banjo_renut_dynamic_texture_rows);
  if (!on || !banjo::renut_gpu::StoreCardsOn() || banjo::renut_gpu::StoreCardsVerifyOn() || !t.uploaded ||
      t.read_interval == UINT64_MAX || !t.texture)
    return false;
  if (t.mip_levels != 1 || t.depth != 1 || t.stacked || fetch.Tiled() || fetch.Dimension() != TextureDimension::Tex2D ||
      t.info.decoded_blocks || t.info.block_size != 1 || t.info.host == plume::RenderFormat::UNKNOWN ||
      t.height < 16 || t.alloc_width != t.width || t.alloc_height != t.height)
    return false;
  u32 block_width, block_height;
  FormatBlockSize(fetch.Format(), block_width, block_height);
  const TextureLevelLayout layout = GetTextureLevelLayout(fetch, 0);
  if (block_width != 1 || block_height != 1 || !layout.page || layout.in_tail || layout.pitch_texels < t.width)
    return false;
  const uint32_t pitch_bytes = layout.pitch_texels * t.info.guest_block_bytes;
  const uint64_t base = (uint64_t(layout.page) << 12) + layout.offset;
  const uint32_t rows = t.height;
  const uint32_t first_page = u32(base >> 12), last_page = u32((base + uint64_t(rows) * pitch_bytes - 1) >> 12);
  struct Run {
    uint32_t y0, y1;
  };
  Run runs[16];
  uint32_t run_count = 0, dirty_rows = 0;
  for (uint32_t page = first_page; page <= last_page; ++page) {
    if (GuestRangeCardsClean(GuestPhysicalPtr<const u8>(page << 12), 4096, t.read_interval))
      continue;
    const uint64_t p0 = uint64_t(page) << 12, p1 = p0 + 4096;
    const uint32_t y0 = p0 > base ? u32((p0 - base) / pitch_bytes) : 0;
    const uint32_t y1 = u32(std::min<uint64_t>(rows, (p1 - base + pitch_bytes - 1) / pitch_bytes));
    if (y1 <= y0)
      continue;
    if (run_count && y0 <= runs[run_count - 1].y1 + 4) {
      if (y1 > runs[run_count - 1].y1) {
        dirty_rows += y1 - std::max(y0, runs[run_count - 1].y1);
        runs[run_count - 1].y1 = y1;
      }
      continue;
    }
    if (run_count == 16)
      return false;
    runs[run_count++] = {y0, y1};
    dirty_rows += y1 - y0;
  }
  if (!run_count || uint64_t(dirty_rows) * 4 > uint64_t(rows) * 3)
    return false;
  auto &s = State();
  plume::RenderCommandList *cmd = s.command_list;
  const uint32_t row_bytes = t.width * t.info.host_block_bytes;
  const uint32_t row_pitch = (row_bytes + 255u) / 256u * 256u;
  UploadAllocation staging[16];
  for (uint32_t i = 0; i < run_count; ++i) {
    staging[i] = s.uploads[s.frame].Allocate(uint64_t(row_pitch) * (runs[i].y1 - runs[i].y0), 512);
    if (!staging[i])
      return false;
  }
  t.read_interval = CardsInterval();
  t.resolve_signature = 0;
  static const uint32_t kProfileLabel = gpu_profile::Label("texture uploads");
  gpu_profile::Mark(s, kProfileLabel);
  cmd->barriers(plume::RenderBarrierStage::COPY,
                plume::RenderTextureBarrier(t.texture.get(), plume::RenderTextureLayout::COPY_DEST));
  t.layout = plume::RenderTextureLayout::COPY_DEST;
  const uint32_t row_texels = row_pitch / t.info.host_block_bytes;
  for (uint32_t i = 0; i < run_count; ++i) {
    const uint32_t n = runs[i].y1 - runs[i].y0;
    LevelSource src;
    src.pitch_blocks = layout.pitch_texels;
    src.height_blocks = layout.height;
    src.x_blocks = layout.tail_x_blocks;
    src.y_blocks = layout.tail_y_blocks + runs[i].y0;
    src.z_offset = layout.tail_z;
    src.base = GuestPhysicalPtr<const uint8_t>(u32(base));
    g_pending_fills.push_back({t.info, fetch, src, t.width, n, 1, static_cast<uint8_t *>(staging[i].cpu), row_pitch,
                               row_pitch * n});
    cmd->copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(t.texture.get(), 0, 0),
                           plume::RenderTextureCopyLocation::PlacedFootprint(staging[i].ref.ref, t.info.host, t.width, n,
                                                                             1, row_texels, staging[i].ref.offset),
                           0, runs[i].y0, 0, nullptr);
  }
  ++g_row_uploads[0];
  g_row_uploads[1] += dirty_rows;
  g_row_uploads[2] += rows;
  if ((g_row_uploads[0] & 0x3FFF) == 1)
    RGPU_INFO("[renut] banjo_renut_dynamic_texture_rows: {} row uploads so far, {} of {} rows sent", g_row_uploads[0],
              g_row_uploads[1], g_row_uploads[2]);
  return true;
}

uint64_t g_steady_linear[3] = {};
constexpr uint32_t kSteadyChecks = 60;
constexpr uint64_t kSteadyWholeEvery = 16;

bool SteadyLinearOn() {
  static std::atomic<int8_t> latch{0};
  return ::rex::LatchedFlag(latch, [] { return bool(REXCVAR_GET(renut_static_linear_textures)); }) &&
         !banjo::renut_gpu::StoreCardsOn();
}

void RefreshLinearLocked(HostTexture &t, const TextureFetch &fetch) {
  ApplyUnlocksLocked();
  auto upload = [&](uint64_t hash) {
    t.content_hash = hash;
    t.uploaded = Upload(t, fetch, true);
  };
  const bool verify_due = g_frame - t.verified_frame >= kLinearVerifyFrames;
  if (!t.uploaded) {
    upload(CheckedHash(fetch, t, false));
    t.verified_frame = g_frame;
  } else if (t.lock_driven) {
    const bool watched = g_frame - t.unlock_frame < kUnlockWatchFrames;
    if (t.unlocked) {
      upload(CheckedHash(fetch, t, false));
    } else if (watched || verify_due || LockTexturesAlwaysChecked()) {
      const uint64_t hash = CheckedHash(fetch, t, false);
      if (hash != t.content_hash) {
        upload(hash);
        t.lock_driven = watched;
      }
      if (verify_due)
        t.verified_frame = g_frame;
    }
  } else if (t.dynamic) {
    if (verify_due) {
      const uint64_t hash = CheckedHash(fetch, t, false);
      t.dynamic = hash != t.content_hash;
      t.changes = 0;
      t.content_hash = hash;
      t.verified_frame = g_frame;
    }
    KnowGuestExtent(fetch, t);
    if (banjo::renut_gpu::StoreCardsOn() && !banjo::renut_gpu::StoreCardsVerifyOn() &&
        ExtentClean(t, t.read_interval)) {
      banjo::renut_gpu::CountTextureCards(uint64_t(t.sample_sizes[0]) + t.sample_sizes[1], 2);
    } else if (!UploadDirtyRowsLocked(t, fetch)) {
      t.uploaded = Upload(t, fetch, true);
    }
  } else {
    const bool steady = t.linear_steady && SteadyLinearOn();
    bool sampled_same = false;
    if (steady && ((g_frame + (t.guest_va >> 12)) % kSteadyWholeEvery) != 0) {
      sampled_same = SampleHash(fetch, t) == t.steady_sample_hash;
      if (sampled_same) {
        ++g_steady_linear[0];
      } else {
        t.linear_steady = false;
        t.steady_checks = 0;
        ++g_steady_linear[2];
      }
    } else if (steady) {
      ++g_steady_linear[1];
    }
    if (!sampled_same) {
      const uint64_t hash = CheckedHash(fetch, t, false);
      if (hash != t.content_hash) {
        upload(hash);
        t.dynamic = ++t.changes >= kDynamicChanges;
        t.verified_frame = g_frame;
        if (t.linear_steady)
          ++g_steady_linear[2];
        t.linear_steady = false;
        t.steady_checks = 0;
      } else {
        t.changes = 0;
        if (!t.linear_steady && SteadyLinearOn() && ++t.steady_checks >= kSteadyChecks) {
          t.linear_steady = true;
          t.steady_sample_hash = SampleHash(fetch, t);
        }
      }
    }
    const uint64_t n = g_steady_linear[0] + g_steady_linear[1];
    if (steady && (n & (n - 1)) == 0 && n >= 4096)
      RGPU_INFO("[renut] renut_static_linear_textures: {} checks of steady linear textures by their samples, {} by "
                "their whole hash, {} changes found",
                g_steady_linear[0], g_steady_linear[1], g_steady_linear[2]);
  }
  t.unlocked = false;
}

uint64_t HostTextureBytes(const HostTexture &t);
namespace {
uint64_t ParkContentKey(const u32 desc[6], uint64_t hash) {
  const u32 words[5] = {desc[0], desc[1] & 0xFFFu, desc[2], desc[5] & 0xFFFu, desc[3]};
  return XXH3_64bits_withSeed(words, sizeof(words), hash);
}
struct ParkedTexture {
  u32 va = 0;
  uint64_t key = 0, bytes = 0;
  std::unique_ptr<HostTexture> t;
};
constexpr size_t kParkCount = 64;
constexpr uint64_t kParkBytes = 96ull << 20;
std::vector<ParkedTexture> g_parked;
uint64_t g_parked_bytes = 0;
uint64_t g_parked_taken = 0, g_parked_taken_bytes = 0;

bool ParkOn() {
  static const bool on = REXCVAR_GET(banjo_renut_texture_park);
  return on;
}

bool Parkable(const HostTexture &t) {
  return ParkOn() && t.texture && t.uploaded && t.content_hash && !t.gpu_written && !t.render_target && !t.words &&
         !t.dynamic && !t.lock_driven && !t.zero_levels;
}

void UnparkAtLocked(size_t i, bool retire) {
  if (retire && g_parked[i].t)
    Retire(*g_parked[i].t);
  g_parked_bytes -= g_parked[i].bytes;
  g_parked.erase(g_parked.begin() + std::ptrdiff_t(i));
}

void ParkLocked(u32 va, std::unique_ptr<HostTexture> &slot) {
  ++g_texture_epoch;
  BumpTextureBindings(*slot);
  DepthHandOverForgetLocked(*slot);
  ParkedTexture p;
  p.va = va;
  p.key = ParkContentKey(slot->desc, slot->content_hash);
  p.bytes = HostTextureBytes(*slot);
  p.t = std::move(slot);
  g_parked_bytes += p.bytes;
  g_parked.push_back(std::move(p));
  while (!g_parked.empty() && (g_parked.size() > kParkCount || g_parked_bytes > kParkBytes))
    UnparkAtLocked(0, true);
}

bool TakeParkedLocked(u32 va, std::unique_ptr<HostTexture> &slot, const u32 desc[6], uint64_t hash) {
  if (g_parked.empty() || !slot)
    return false;
  const uint64_t key = ParkContentKey(desc, hash);
  for (size_t i = g_parked.size(); i-- > 0;) {
    ParkedTexture &p = g_parked[i];
    if (p.va != va || p.key != key || !p.t || p.t->scale != slot->scale ||
        std::memcmp(p.t->desc, desc, 6 * sizeof(u32)) != 0)
      continue;
    std::unique_ptr<HostTexture> back = std::move(p.t);
    const uint64_t bytes = p.bytes;
    UnparkAtLocked(i, false);
    HostTexture &now = *slot;
    back->last_hash = now.last_hash;
    back->hash_interval = now.hash_interval;
    back->content_hash = hash;
    back->uploaded = true;
    back->checked_frame = g_frame;
    back->used_frame = g_frame;
    if (Parkable(now)) {
      ParkLocked(va, slot);
    } else {
      Retire(now);
      slot.reset();
    }
    slot = std::move(back);
    ++g_texture_epoch;
    BumpTextureBindings(*slot);
    ++g_parked_taken;
    g_parked_taken_bytes += bytes;
    if ((g_parked_taken & (g_parked_taken - 1)) == 0)
      RGPU_INFO("[park] {} parked textures taken back ({} MB not uploaded again; banjo_renut_texture_park)",
                g_parked_taken, g_parked_taken_bytes >> 20);
    return true;
  }
  return false;
}
}

void DropParkedTexturesLocked() {
  while (!g_parked.empty())
    UnparkAtLocked(g_parked.size() - 1, true);
}

REXCVAR_DEFINE_BOOL(renut_texture_evict_lru, true, "Renut",
                    "With the bindless texture table three quarters full, release the least recently bound idle host "
                    "textures only, down to five eighths of the table, instead of every idle one at once (Theft4-NX: "
                    "~5,000 a time, made again on the render thread when back in view). false: all of them, as before");
namespace {
constexpr uint32_t kEvictTargetSlots = kTextureDescriptorCount * 5 / 8;
void KeepOldestForTable(std::vector<u32> &list) {
  static const bool lru = REXCVAR_GET(renut_texture_evict_lru);
  if (!lru || list.empty())
    return;
  const uint32_t in_use = Video::TextureSlotsInUseLocked();
  const size_t need = in_use > kEvictTargetSlots ? size_t(in_use - kEvictTargetSlots) : 1;
  if (list.size() <= need)
    return;
  std::vector<std::pair<uint64_t, u32>> aged;
  aged.reserve(list.size());
  for (u32 va : list) {
    const auto it = g_textures.find(va);
    aged.emplace_back(it != g_textures.end() && it->second ? it->second->used_frame : 0, va);
  }
  std::nth_element(aged.begin(), aged.begin() + std::ptrdiff_t(need), aged.end());
  list.resize(need);
  for (size_t i = 0; i < need; ++i)
    list[i] = aged[i].second;
}
}
void EvictIdleTexturesLocked() {
  const bool slots = Video::TextureSlotsInUseLocked() >= kEvictPressureSlots;
  GpuMemoryUsage memory;
  static const uint64_t long_idle = uint64_t(std::max(0, int(REXCVAR_GET(sasrt_texture_long_idle_frames))));
  bool long_only = false;
  if (!slots) {
    memory = QueryGpuMemory(State().device.get());
    if (!memory.valid || !memory.local_budget ||
        double(memory.local_used) < double(memory.local_budget) * kEvictMemoryShare) {
      if (!long_idle)
        return;
      long_only = true;
    }
  }
  if (!long_only)
    DropParkedTexturesLocked();
  std::vector<u32> idle;
  const bool keep_gpu_written = banjo::renut_gpu::KeepGpuWritten();
  for (const auto &[va, t] : g_textures) {
    if (t && t->gpu_written && keep_gpu_written)
      continue;
    uint64_t limit = t && t->gpu_written ? kEvictIdleGpuFrames : kEvictIdleFrames;
    if (long_only)
      limit = std::max(limit, long_idle);
    if (!t || g_frame - t->used_frame >= limit)
      idle.push_back(va);
  }
  if (slots)
    KeepOldestForTable(idle);
  for (u32 va : idle) {
    if (auto it = g_textures.find(va); it != g_textures.end())
      CountRtRelease(it->second.get(), g_rt_released_idle);
    ReleaseHostTextureLocked(va);
  }
  if (long_only) {
    static uint32_t long_logged = 0;
    if (!idle.empty() && long_logged++ < 32)
      RGPU_INFO("[renut] {} host textures no draw bound for {} frames released (sasrt_texture_long_idle_frames)",
                idle.size(), long_idle);
  } else if (slots) {
    RGPU_WARN("Textures: bindless table nearly full; {} idle host textures released ({} of {} "
              "slots in use)",
              idle.size(), Video::TextureSlotsInUseLocked(), kTextureDescriptorCount);
  } else if (!idle.empty()) {
    RGPU_WARN("Textures: video memory near its budget ({} of {} MB); {} idle host textures "
              "released",
              memory.local_used >> 20, memory.local_budget >> 20, idle.size());
  }
}

constexpr uint64_t kColdCheckFrames = 32;
constexpr uint64_t kColdFrames = 120;
constexpr uint64_t kColdFramesUrgent = 8;
bool g_memory_pressure = false;

void EvictColdTexturesLocked(uint64_t reserve, bool force = false) {
  const bool slots = Video::TextureSlotsInUseLocked() >= kEvictPressureSlots;
  uint64_t left = 0, used = 0, budget = 0;
  bool low = false;
  if (!slots) {
    const GpuMemoryUsage memory = QueryGpuMemory(State().device.get());
    if (memory.valid) {
      const bool local = memory.local_budget != 0;
      budget = local ? memory.local_budget : memory.shared_budget;
      used = local ? memory.local_used : memory.shared_used;
      left = budget > used ? budget - used : 0;
    } else if (!force) {
      return;
    }
    if (!force && !budget)
      return;
    low = banjo::renut_gpu::MemoryLow();
    g_memory_pressure = force || left < reserve || low;
    if (!force && left >= reserve && !low)
      return;
    DropParkedTexturesLocked();
    if (const size_t pooled = Video::DropTexturePoolLocked()) {
      static uint32_t pool_logged = 0;
      if (pool_logged++ < 8)
        RGPU_WARN("Textures: memory short (banjo_renut_memory_policy): {} pooled render-target images released "
                  "(blur_renut_texture_pool)", pooled);
    }
  }
  const uint64_t cold_frames =
      !slots && (force || left < reserve / 2 || (low && banjo::renut_gpu::MemoryCritical())) ? kColdFramesUrgent
                                                                                              : kColdFrames;
  const bool keep_gpu_written = banjo::renut_gpu::KeepGpuWritten();
  std::vector<u32> cold;
  for (const auto &[va, t] : g_textures) {
    if (t && t->gpu_written && keep_gpu_written)
      continue;
    const uint64_t limit = t && t->gpu_written ? kEvictIdleGpuFrames : cold_frames;
    if (!t || g_frame - t->used_frame >= limit)
      cold.push_back(va);
  }
  if (slots && !force)
    KeepOldestForTable(cold);
  for (u32 va : cold) {
    if (auto it = g_textures.find(va); it != g_textures.end())
      CountRtRelease(it->second.get(), g_rt_released_cold);
    ReleaseHostTextureLocked(va);
  }
  banjo::renut_gpu::CountReserveEviction(cold.size());
  static uint32_t logged = 0;
  if (!cold.empty() && logged++ < 32) {
    if (slots) {
      RGPU_WARN("Textures: bindless table three quarters full (banjo_renut_memory_policy); {} cold host textures "
                "released ({} of {} slots in use)",
                cold.size(), Video::TextureSlotsInUseLocked(), kTextureDescriptorCount);
    } else if (low && left >= reserve) {
      RGPU_WARN("Textures: {} MB free in the heap and GPU region (sasrt_memory_governor); {} cold host textures "
                "released", banjo::renut_gpu::g_heap_free_mb.load(std::memory_order_relaxed), cold.size());
    } else {
      RGPU_WARN("Textures: {} MB of the GPU memory budget left ({} of {} MB used), under the {} MB reserve "
                "(banjo_renut_memory_policy); {} cold host textures released",
                left >> 20, used >> 20, budget >> 20, reserve >> 20, cold.size());
    }
  }
}

}

uint64_t g_texture_frame = 1;

uint64_t g_texture_epoch = 1;
uint64_t g_layout_epoch = 1;
uint64_t g_depth_epoch = 1;

void AdvanceTextureFrameLocked() {
  ++g_frame;
  g_texture_frame = g_frame;
  ApplyUnlocksLocked();
  if (g_frame % kEvictCheckFrames == 0)
    EvictIdleTexturesLocked();
  if (const uint64_t reserve = banjo::renut_gpu::TextureReserveBytes(); reserve) {
    static std::chrono::steady_clock::time_point last;
    bool due = g_frame % kColdCheckFrames == 0;
    if (!due && g_memory_pressure) {
      const auto now = std::chrono::steady_clock::now();
      due = now - last >= std::chrono::seconds(1);
    }
    if (due) {
      last = std::chrono::steady_clock::now();
      EvictColdTexturesLocked(reserve);
    }
  }
}

void ReclaimUploadMemoryLocked() {
  static uint32_t logged = 0;
  if (logged < 8 || (logged & (logged - 1)) == 0)
    RGPU_WARN("Upload ring: an upload chunk could not be made: textures released and GPU memory given back "
              "(dmc_upload_ring_reclaim; {} so far)", logged + 1);
  ++logged;
  EvictColdTexturesLocked(banjo::renut_gpu::TextureReserveBytes(), true);
#if defined(PLUME_DEKO3D)
  plume::Deko3DReleaseEmptyImageChunks();
  plume::Deko3DRegionGiveBack();
#endif
}

void ReleaseHostTexturesInMemoryLocked(u32 physical, u32 size) {
  if (!size)
    return;
  const u32 first_page = (physical & 0x1FFFFFFFu) >> 12;
  const u32 end_page = first_page + ((size + 0xFFFu) >> 12);
  auto inside = [&](u32 page) { return page >= first_page && page < end_page; };
  std::vector<u32> gone;
  for (const auto &[va, t] : g_textures) {
    if (!t)
      continue;
    const u32 base_page = t->desc[1] >> 12;
    const u32 mip_page = t->desc[5] >> 12;
    if (inside(base_page) || (mip_page && inside(mip_page)))
      gone.push_back(va);
  }
  for (u32 va : gone) {
    if (auto it = g_textures.find(va); it != g_textures.end())
      CountRtRelease(it->second.get(), g_rt_released_memory);
    ReleaseHostTextureLocked(va);
  }
}

std::string ResolveRemakeReport() {
  uint64_t made[8];
  uint64_t total = 0;
  for (int i = 1; i < 8; ++i)
    total += made[i] = g_rt_made[i].exchange(0, std::memory_order_relaxed);
  const uint64_t by_memory = g_rt_released_memory.exchange(0, std::memory_order_relaxed);
  const uint64_t by_idle = g_rt_released_idle.exchange(0, std::memory_order_relaxed);
  const uint64_t by_cold = g_rt_released_cold.exchange(0, std::memory_order_relaxed);
  std::string pool = Video::TexturePoolReportLocked();
  if (!total && pool.empty())
    return {};
  return fmt::format("resolve destinations made: {} (none at the address {}, a texture there {}, another fetch "
                     "description {}, no image {}, another host format {}, another scale {}, another size {}); target "
                     "textures released: {} with their memory, {} idle, {} cold{}{}",
                     total, made[1], made[2], made[3], made[4], made[5], made[6], made[7], by_memory, by_idle, by_cold,
                     pool.empty() ? "" : "; ", pool);
}

void NoteTextureLockRange(u32 resource, u32 guest_address, u32 size) {
  if (!size || !LockWholeHash())
    return;
  const uint32_t first = guest_address >= 0xE0000000u ? guest_address - 0xE0000000u + 0x1000u : guest_address & 0x1FFFFFFFu;
  const uint64_t serial = g_lock_serial.fetch_add(1, std::memory_order_acq_rel) + 1;
  LockRange &r = g_lock_ranges[serial & 63];
  r.serial.store(0, std::memory_order_relaxed);
  r.first.store(first, std::memory_order_relaxed);
  r.end.store(first + size, std::memory_order_relaxed);
  r.resource.store(resource, std::memory_order_relaxed);
  r.serial.store(serial, std::memory_order_release);
}

void NoteTextureUnlockRange(u32 resource) {
  if (!LockWholeHash())
    return;
  uint64_t best = 0;
  uint32_t first = 0, end = 0;
  for (const LockRange &r : g_lock_ranges) {
    const uint64_t serial = r.serial.load(std::memory_order_acquire);
    if (serial > best && r.resource.load(std::memory_order_relaxed) == resource) {
      best = serial;
      first = r.first.load(std::memory_order_relaxed);
      end = r.end.load(std::memory_order_relaxed);
    }
  }
  if (best && end > first)
    NoteTextureLockRange(resource, first, end - first);
}

void NoteTextureUnlocked(u32 resource_va, bool lock_range) {
  if (lock_range)
    NoteTextureUnlockRange(resource_va);
  std::lock_guard lock(g_unlocked_mutex);
  g_unlocked.push_back(resource_va);
}

void FlushTextureFillsLocked() {
  for (const PendingFill &f : g_pending_fills) {
    ReadLevelParallel(f.info, f.fetch, f.src, f.blocks_w, f.blocks_h, f.depth, f.dst, f.row_pitch,
                      f.slice_pitch);
  }
  g_pending_fills.clear();
}

REXCVAR_DEFINE_BOOL(f3_resolve_lock_readback, false, "Renut",
                    "A CPU lock of a texture a resolve has written reads the resolved image back into guest memory "
                    "first, where the game reads it (Fallout 3's save thumbnails; f3-nx). Off: an early form was seen "
                    "with objects floating after autosaves in Fallout 3, and the read waits for the GPU")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
namespace {
thumbnail::ResolvedVaTable<1024> g_resolved_vas;
}
bool ResolveLockReadbackOn() {
  static const bool on = REXCVAR_GET(f3_resolve_lock_readback);
  return on;
}
void NoteResolvedTextureVa(u32 texture_va) {
  if (ResolveLockReadbackOn())
    g_resolved_vas.Note(texture_va);
}
bool MaybeResolvedTextureVa(u32 texture_va) { return ResolveLockReadbackOn() && g_resolved_vas.Maybe(texture_va); }
void ForgetResolvedTextureVa(u32 texture_va) { g_resolved_vas.Forget(texture_va); }

HostTexture *FindHostTextureLocked(u32 texture_va) {
  auto it = g_textures.find(texture_va);
  return it != g_textures.end() ? it->second.get() : nullptr;
}

uint32_t RawViewSlotLocked(HostTexture &t) {
  constexpr u32 kRawKey = 0x80000688u;
  if (!t.texture)
    return kInvalidDescriptor;
  for (const HostTexture::SwizzleView &v : t.swizzle_views) {
    if (v.swizzle == kRawKey)
      return v.slot;
  }
  plume::RenderTextureViewDesc desc = t.view_desc;
  desc.componentMapping = SwizzleMapping(0x688, false, t.host_format);
  HostTexture::SwizzleView v;
  v.swizzle = kRawKey;
  v.view = t.texture->createTextureView(desc);
  if (!v.view)
    return kInvalidDescriptor;
  v.slot = Video::AllocateTextureSlotLocked();
  if (v.slot == kInvalidDescriptor) {
    Video::RetireLocked(std::move(v.view));
    return kInvalidDescriptor;
  }
  Video::SetTextureSlotLocked(v.slot, t.texture.get(), v.view.get());
  t.swizzle_views.push_back(std::move(v));
  return t.swizzle_views.back().slot;
}

void ReleaseHostTextureLocked(u32 texture_va) {
  if (!(texture_va & 3))
    ReleaseHostTextureLocked(texture_va | 2);
  auto it = g_textures.find(texture_va);
  if (it == g_textures.end())
    return;
  Retire(*it->second);
  if (TextureMemo &memo = TextureMemoFor(texture_va); memo.va == texture_va)
    memo = {};
  g_textures.erase(it);
}

bool ReadOnlyLayout(plume::RenderTextureLayout layout) {
  return layout == plume::RenderTextureLayout::SHADER_READ || layout == plume::RenderTextureLayout::DEPTH_READ ||
         layout == plume::RenderTextureLayout::COPY_SOURCE || layout == plume::RenderTextureLayout::RESOLVE_SOURCE;
}

namespace {
uint64_t g_gpu_writes_since_vertex_barrier = 0;
bool WriteLayout(plume::RenderTextureLayout layout) {
  return layout == plume::RenderTextureLayout::COLOR_WRITE || layout == plume::RenderTextureLayout::DEPTH_WRITE ||
         layout == plume::RenderTextureLayout::COPY_DEST || layout == plume::RenderTextureLayout::RESOLVE_DEST ||
         layout == plume::RenderTextureLayout::GENERAL;
}
}

void NoteGpuWriteLayoutLocked(plume::RenderTextureLayout layout) {
  if (WriteLayout(layout))
    ++g_gpu_writes_since_vertex_barrier;
}

void VertexTextureBarrierLocked() {
  static const bool on = REXCVAR_GET(banjo_deko3d_vertex_texture_barrier);
  if (!on || !IsDeko3D() || g_gpu_writes_since_vertex_barrier == 0)
    return;
  plume::RenderCommandList *cmd = Video::CommandListLocked();
  if (!cmd)
    return;
  cmd->barriers(plume::RenderBarrierStage::GRAPHICS_AND_COMPUTE,
                plume::RenderTextureBarrier(nullptr, plume::RenderTextureLayout::SHADER_READ));
  g_gpu_writes_since_vertex_barrier = 0;
}

void TransitionTextureSlowLocked(HostTexture *texture, plume::RenderTextureLayout layout) {
  ++g_layout_epoch;
  NoteGpuWriteLayoutLocked(layout);
  if (IsDeko3D() && banjo::renut_gpu::Deko3DBarrierLeanOn() && ReadOnlyLayout(texture->layout) &&
      ReadOnlyLayout(layout)) {
    texture->layout = layout;
    return;
  }
  plume::RenderCommandList *cmd = Video::CommandListLocked();
  if (!cmd)
    return;
  const bool copy = layout == plume::RenderTextureLayout::COPY_DEST ||
                    layout == plume::RenderTextureLayout::COPY_SOURCE ||
                    layout == plume::RenderTextureLayout::RESOLVE_DEST;
  const bool from_copy = IsDeko3D() && banjo::renut_gpu::Deko3DCopyWaitOn() &&
                         (texture->layout == plume::RenderTextureLayout::COPY_DEST ||
                          texture->layout == plume::RenderTextureLayout::COPY_SOURCE ||
                          texture->layout == plume::RenderTextureLayout::RESOLVE_DEST ||
                          texture->layout == plume::RenderTextureLayout::RESOLVE_SOURCE);
  cmd->barriers(copy || from_copy ? plume::RenderBarrierStage::COPY : plume::RenderBarrierStage::GRAPHICS,
                plume::RenderTextureBarrier(texture->texture.get(), layout));
  texture->layout = layout;
}

TextureIntHost TextureIntHostOf(plume::RenderFormat format) {
  using F = plume::RenderFormat;
  switch (format) {
  case F::R8_UNORM:
  case F::R8G8_UNORM:
  case F::R8G8B8A8_UNORM:
  case F::B8G8R8A8_UNORM:
  case F::R4G4B4A4_UNORM:
  case F::R16_UNORM:
  case F::R16G16_UNORM:
  case F::R16G16B16A16_UNORM:
    return TextureIntHost::Unorm;
  case F::R8_SNORM:
  case F::R8G8_SNORM:
  case F::R8G8B8A8_SNORM:
  case F::R16_SNORM:
  case F::R16G16_SNORM:
  case F::R16G16B16A16_SNORM:
    return TextureIntHost::Snorm;
  default:
    return TextureIntHost::Other;
  }
}
uint32_t TextureDataSources(plume::RenderFormat format) {
  if (SingleComponent(format))
    return 0xFu;
  if (TwoComponent(format)) {
    static const bool repeated = REXCVAR_GET(renut_two_component_swizzle);
    return repeated ? 0xFu : 0x3u;
  }
  return 0xFu;
}

TextureBinding BindTextureLocked(u32 texture_va, const TextureFetch &device_fetch, BindEffects *fx) {
  TextureBinding binding;
  binding.dimension = HostDimension(device_fetch);
  binding.slot = NullSlot(binding.dimension);
  if (!texture_va) {
    if (!device_fetch.IsTexture() || !banjo::renut_gpu::TextureFetchOnlyOn())
      return binding;
    u32 key_desc[6];
    MaskedDesc(device_fetch, key_desc);
    u32 key_hash = 0;
    for (const u32 word : key_desc)
      key_hash = (key_hash ^ word) * 0x9E3779B1u;
    texture_va = 2u | (device_fetch.Stacked() ? 1u : 0u) | (key_hash >> 22) << 2 | u32(device_fetch.BasePage()) << 12;
  }
  const auto *header = (texture_va & 2u) ? nullptr : GuestPtr<const d3d::BaseTexture>(texture_va);
  if (!header && !(texture_va & 2u))
    return binding;
  TextureFetch fetch = header ? TextureFetch::FromHeader(header->Format) : device_fetch;
  const bool as_stacked = device_fetch.Stacked() && !fetch.Stacked() && fetch.IsTexture();
  if (as_stacked)
    fetch.dword[1] |= 1u << 10;
  if (!fetch.IsTexture() || fetch.BasePage() != device_fetch.BasePage())
    fetch = device_fetch;
  if (!fetch.IsTexture())
    return binding;

  u32 desc[6];
  MaskedDesc(fetch, desc);
  if (device_fetch.IsTexture() && std::memcmp(fetch.dword, device_fetch.dword, sizeof(fetch.dword)) != 0) {
    u32 device_desc[6];
    MaskedDesc(device_fetch, device_desc);
    if (!SameData(desc, device_desc)) {
      static uint32_t logged = 0;
      if (logged++ < 16)
        RGPU_INFO("[flash] frame {}: texture {:08X} bound by the device's fetch constant: its header describes other "
                  "data (desc {:08X} {:08X} {:08X} vs the device's {:08X} {:08X} {:08X})",
                  g_frame, texture_va, desc[1], desc[2], desc[5], device_desc[1], device_desc[2], device_desc[5]);
      fetch = device_fetch;
      std::memcpy(desc, device_desc, sizeof(desc));
    } else {
      u32 differ = 0;
      for (int i = 0; i < 6; ++i)
        differ |= desc[i] != device_desc[i] ? 1u << i : 0u;
      if (differ) {
        banjo::renut_gpu::CountHeaderDescDiffer(differ);
        if (fetch.Swizzle() != device_fetch.Swizzle())
          banjo::renut_gpu::CountDeviceSwizzle(uint32_t(g_frame));
        if (differ & 0x29u) {
          static uint32_t logged = 0;
          if (logged++ < 16)
            RGPU_INFO("[flash] frame {}: texture {:08X} sampled through the device's fetch constant{}: its header (same "
                      "data) is stale: dword0 {:08X}/{:08X} dword3 {:08X}/{:08X} dword5 {:08X}/{:08X} (header/device)",
                      g_frame, texture_va, banjo::renut_gpu::DeviceSwizzleOn() ? "" : " NOT (key off)", desc[0],
                      device_desc[0], desc[3], device_desc[3], desc[5], device_desc[5]);
          if (banjo::renut_gpu::DeviceSwizzleOn()) {
            fetch = device_fetch;
            std::memcpy(desc, device_desc, sizeof(desc));
          }
        }
      }
    }
  }
  const u32 swizzle = fetch.Swizzle();
  if (const int adjust = fetch.ExpAdjust())
    banjo::renut_gpu::CountExpAdjust(adjust);
  if (HostTexture *resolved = ResolvedAlias(texture_va, fetch, desc)) {
    resolved->used_frame = g_frame;
    if (resolved->words) {
      banjo::renut_gpu::CountDepthFloatSampled();
      DepthResolveReadLocked(*resolved, 1);
    }
    FlushResolveMipsLocked(*resolved);
    TransitionTextureLocked(resolved, plume::RenderTextureLayout::SHADER_READ);
    if (fx) {
      fx->transition[0] = resolved;
      fx->float_sampled = resolved->words != nullptr;
    }
    binding.dimension = resolved->dimension;
    binding.slot = SlotForSwizzle(*resolved, swizzle);
    binding.host_format = resolved->words ? plume::RenderFormat::UNKNOWN : resolved->host_format;
    if (resolved->handed_from || resolved->held_current) {
      const uint32_t handed = DepthHandOverSlotLocked(
          *resolved, SwizzleMapping(swizzle, resolved->view_swap_red_blue, resolved->host_format), fx);
      if (handed != UINT32_MAX) {
        binding.slot = handed;
        binding.host_format = plume::RenderFormat::UNKNOWN;
      }
    }
    if (resolved->stacked) {
      const uint32_t layered = CascadeLayersSlotLocked(
          *resolved, SwizzleMapping(swizzle, resolved->view_swap_red_blue, resolved->host_format), fx);
      if (layered != UINT32_MAX)
        binding.slot = layered;
    }
    binding.stacked = resolved->stacked;
    binding.scale = resolved->scale;
    binding.lod_scale = resolved->extra_levels ? resolved->scale : RenderScale{};
    return binding;
  }
  const auto other_data = [&](const HostTexture &t) {
    return std::memcmp(t.desc, desc, sizeof(desc)) != 0 && !(t.gpu_written && SameDataOrTwin(t.desc, desc)) &&
           !SignsOnly(t.desc, desc);
  };
  u32 slot_key = as_stacked ? texture_va | 1 : texture_va;
  static const bool own_address_read = REXCVAR_GET(f3_depth_resolve_own_address_read);
  if (own_address_read && !as_stacked && !(texture_va & 3)) {
    const std::unique_ptr<HostTexture> &own = TextureSlot(texture_va);
    if (own && own->gpu_written && own->words && other_data(*own) && DepthWordsSource(fetch) == own.get()) {
      slot_key = texture_va | 2;
      static uint32_t logged = 0;
      if (logged++ < 8)
        RGPU_INFO("[depth read] texture {:08X}: its depth resolve ({}x{}) read as 8_8_8_8 through its own address: the "
                  "depth words, the resolve destination kept (f3_depth_resolve_own_address_read)", texture_va,
                  own->width, own->height);
    }
  }
  auto &slot = TextureSlot(slot_key);
  if (slot && other_data(*slot)) {
    if (slot->gpu_written) {
      static uint32_t logged = 0;
      if (logged++ < 64)
        RGPU_WARN("[flash] frame {}: resolve destination {:08X} ({}x{} fmt {}) dropped for a fetch of other data "
                  "(desc {:08X} {:08X} {:08X} {:08X} {:08X} {:08X} -> {:08X} {:08X} {:08X} {:08X} {:08X} {:08X})",
                  g_frame, texture_va, slot->width, slot->height, u32(slot->guest_format), slot->desc[0],
                  slot->desc[1], slot->desc[2], slot->desc[3], slot->desc[4], slot->desc[5], desc[0], desc[1], desc[2],
                  desc[3], desc[4], desc[5]);
    }
    if (Parkable(*slot)) {
      ParkLocked(slot_key, slot);
    } else {
      Retire(*slot);
      slot.reset();
    }
  }
  HostTexture *depth_source = !(slot && slot->gpu_written) ? DepthWordsSource(fetch) : nullptr;
  if (depth_source) {
    EnsureDepthWordsLocked(*depth_source);
    if (fx)
      fx->depth_source = true;
  }
  HostTexture *stacked_source = AsuraStackedResolveAliasOn() && !depth_source && !(slot && slot->gpu_written)
                                    ? StackedResolveSource(fetch)
                                    : nullptr;
  if (stacked_source)
    stacked_source->has_stacked_alias = true;
  const RenderScale scale = depth_source     ? depth_source->scale
                            : stacked_source ? stacked_source->scale
                                             : RenderScale{};
  if (slot && !slot->gpu_written && slot->scale != scale) {
    Retire(*slot);
    slot.reset();
  }
  if (banjo::renut_gpu::TextureScaleSizeCheckOn() && slot && !slot->gpu_written && slot->texture && depth_source &&
      scale.code != 0 && plume::RenderFormatBlockWidth(slot->host_format) <= 1 &&
      (slot->alloc_width != scale.Size(slot->width) || slot->alloc_height != scale.Size(slot->height))) {
    static uint64_t remade = 0;
    if (const uint64_t n = ++remade; n <= 8 || (n & (n - 1)) == 0)
      RGPU_INFO("[renut] texture {:08X} over a depth resolve made again: {}x{} host, its scale's size now {}x{} (the "
                "code's size changed; sasrt_texture_scale_size_check; {} so far)", texture_va, slot->alloc_width,
                slot->alloc_height, scale.Size(slot->width), scale.Size(slot->height), n);
    Retire(*slot);
    slot.reset();
  }
  if (stacked_source && slot && !slot->gpu_written &&
      (slot->host_format != stacked_source->host_format ||
       slot->view_swap_red_blue != stacked_source->view_swap_red_blue || slot->mip_levels != 1 ||
       slot->alloc_width != scale.Size(slot->width) || slot->alloc_height != scale.Size(slot->height))) {
    Retire(*slot);
    slot.reset();
  }
  if (!slot) {
    if (!depth_source && !stacked_source) {
      auto it = g_resolve_targets.find(fetch.BasePage());
      if (it != g_resolve_targets.end() && it->second && it->second->texture) {
        static uint32_t logged = 0;
        const HostTexture &r = *it->second;
        if (logged++ < 64)
          RGPU_WARN("[flash] frame {}: texture {:08X} (format {}) made from guest memory over resolve destination "
                    "{:08X} ({}x{} format {}; desc {:08X} {:08X} {:08X} vs {:08X} {:08X} {:08X})",
                    g_frame, texture_va, u32(fetch.Format()), r.guest_va, r.width, r.height, u32(r.guest_format),
                    r.desc[1], r.desc[2], r.desc[5], desc[1], desc[2], desc[5]);
      }
    }
    slot = std::make_unique<HostTexture>();
    slot->guest_va = texture_va;
    std::memcpy(slot->desc, desc, sizeof(desc));
    if (!Create(*slot, fetch, false, stacked_source ? stacked_source->host_format : plume::RenderFormat::UNKNOWN,
                stacked_source ? stacked_source->view_swap_red_blue : false, scale)) {
      static uint32_t logged = 0;
      if (logged++ < 16) {
        RGPU_WARN("Texture {:08X}: format {} {}x{}x{} not supported", texture_va,
                  u32(fetch.Format()), slot->width, slot->height, slot->depth);
      }
      Retire(*slot);
      return binding;
    }
  }
  HostTexture &t = *slot;
  if (banjo::renut_gpu::ResolveTraceOn() && t.gpu_written && t.trace_frame != g_frame) {
    t.trace_frame = g_frame;
    RGPU_INFO("[trace] sample resolved {:08X} ({}x{} levels {} fmt {})", texture_va, t.width, t.height,
              t.extra_levels ? 1 + t.extra_levels : 1, u32(t.host_format));
  }
  if (!t.texture)
    return binding;
  t.used_frame = g_frame;

  if (depth_source && !t.gpu_written) {
    if (const uint32_t words_slot = (slot_key & 2) ? UINT32_MAX : WordsViewSlot(t, *depth_source, swizzle);
        words_slot != UINT32_MAX) {
      t.copied_resolve = 0;
      TransitionTextureLocked(depth_source->words.get(), plume::RenderTextureLayout::SHADER_READ);
      banjo::renut_gpu::CountDepthWords(true);
      if (fx) {
        fx->transition[0] = depth_source->words.get();
        fx->words_viewed = true;
      }
      if (banjo::renut_gpu::ResolveTraceOn() && t.trace_frame != g_frame) {
        t.trace_frame = g_frame;
        RGPU_INFO("[trace] sample depth words (view) {:08X} ({}x{}) from the resolve of {:08X}", texture_va, t.width,
                  t.height, depth_source->guest_va);
      }
      binding.dimension = t.dimension;
      binding.slot = words_slot;
      binding.stacked = false;
      binding.scale = t.scale;
      binding.lod_scale = RenderScale{};
      return binding;
    }
    banjo::renut_gpu::CountDepthWords(false);
    if (banjo::renut_gpu::ResolveTraceOn() && t.trace_frame != g_frame) {
      t.trace_frame = g_frame;
      RGPU_INFO("[trace] sample depth words {:08X} ({}x{}) from the resolve of {:08X}", texture_va, t.width, t.height,
                depth_source->guest_va);
    }
    CopyDepthWords(t, *depth_source);
  } else if (stacked_source && !t.gpu_written) {
    CopyStackedResolve(t, *stacked_source);
  } else if (!t.gpu_written && t.checked_frame != g_frame) {
    t.checked_frame = g_frame;
    if (!fetch.Tiled()) {
      RefreshLinearLocked(t, fetch);
    } else {
      const uint64_t hash = CheckedHash(fetch, t, true);
      if ((!t.uploaded || hash != t.content_hash) && hash &&
          TakeParkedLocked(slot_key, slot, desc, hash))
        return BindTextureLocked(texture_va, device_fetch, fx);
      if (!t.uploaded || hash != t.content_hash) {
        t.content_hash = hash;
        t.uploaded = Upload(t, fetch, false);
      } else if (t.zero_levels && g_frame - t.zero_check_frame >= 8) {
        static uint64_t budget_frame = 0;
        static uint32_t budget = 0;
        if (budget_frame != g_frame) {
          budget_frame = g_frame;
          budget = 24;
        }
        if (budget) {
          --budget;
          ++g_zero_rechecks;
          t.zero_check_frame = g_frame;
          if (ContentHash(fetch, t) != t.zero_hash) {
            ++g_zero_reuploads;
            t.uploaded = Upload(t, fetch, false);
          }
        }
        static uint64_t report_frame = 0;
        if (g_frame - report_frame >= 600) {
          report_frame = g_frame;
          RGPU_INFO("[levels] textures with an all-zero level: {} marked, {} whole-data checks, {} uploaded again after "
                    "their data came in (dishonored_renut_zero_level_recheck)",
                    g_zero_marked, g_zero_rechecks, g_zero_reuploads);
        }
      }
    }
    if (!t.gpu_written && !t.uploaded) {
      static uint32_t logged = 0;
      if (logged++ < 32)
        RGPU_WARN("[flash] frame {}: texture {:08X} ({}x{} format {}{}) sampled with nothing written to it (the "
                  "upload from guest memory failed)",
                  g_frame, texture_va, t.width, t.height, u32(fetch.Format()), fetch.Tiled() ? ", tiled" : "");
    }
  }
  if (t.words)
    DepthResolveReadLocked(t);
  FlushResolveMipsLocked(t);
  TransitionTextureLocked(&t, plume::RenderTextureLayout::SHADER_READ);
  if (t.words)
    banjo::renut_gpu::CountDepthFloatSampled();
  if (fx) {
    fx->transition[0] = &t;
    fx->float_sampled = t.words != nullptr;
    fx->slot_texture = !depth_source && !stacked_source;
  }
  binding.dimension = t.dimension;
  const bool want_srgb = !(t.handed_from || t.held_current) &&
                         (WantHardwareSrgb(fetch, t.host_format) ||
                          DmcWantHardwareSrgbRgba8(fetch, t, depth_source != nullptr, stacked_source != nullptr));
  binding.slot = SlotForSwizzle(t, swizzle, want_srgb);
  binding.hw_srgb = want_srgb && binding.slot != t.slot;
  binding.host_format = t.words ? plume::RenderFormat::UNKNOWN : t.host_format;
  if (t.handed_from || t.held_current) {
    const uint32_t handed = DepthHandOverSlotLocked(
        t, SwizzleMapping(swizzle, t.view_swap_red_blue, t.host_format), fx);
    if (handed != UINT32_MAX) {
      binding.slot = handed;
      binding.hw_srgb = false;
      binding.host_format = plume::RenderFormat::UNKNOWN;
    }
  }
  if (t.stacked) {
    const uint32_t layered =
        CascadeLayersSlotLocked(t, SwizzleMapping(swizzle, t.view_swap_red_blue, t.host_format), fx);
    if (layered != UINT32_MAX)
      binding.slot = layered;
  }
  binding.stacked = t.stacked;
  binding.scale = t.scale;
  binding.lod_scale = t.extra_levels ? t.scale : RenderScale{};
  return binding;
}

uint32_t g_texture_page_epochs[kTextureEpochBuckets] = {};
uint64_t g_texture_bind_gen = 1;
uint32_t g_texture_va_epochs[kTextureEpochBuckets] = {};

u32 g_refresh_kind = 0;

REXCVAR_DEFINE_BOOL(renut_texture_check_ahead, false, "Renut",
                    "Renut's renderer: the textures' content checks kept in their order a frame, and each check "
                    "prefetches the record and store cards of the texture checked after it in the last frame. "
                    "Prefetches only. In-run A/B 513 (off by default: no gain on the console)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
namespace {
struct CheckAhead {
  HostTexture *t;
  u32 pages[2], counts[2];
};
std::vector<CheckAhead> g_checks_now, g_checks_last;
uint64_t g_checks_frame = 0;
uint64_t g_check_ahead_asked = 0, g_check_ahead_met = 0;
uint64_t g_checks_last_count = 0;
HostTexture *g_check_ahead_expect = nullptr;
bool CheckAheadOn() {
  static const bool on = REXCVAR_GET(renut_texture_check_ahead);
  return on && banjo::renut_gpu::g_ab_off_plain != 513;
}
void CheckAheadStep(HostTexture &t) {
  if (g_checks_frame != g_frame) {
    std::swap(g_checks_now, g_checks_last);
    g_checks_now.clear();
    g_checks_frame = g_frame;
    g_checks_last_count = g_checks_last.size();
  }
  g_check_ahead_met += g_check_ahead_expect == &t;
  const bool placed = t.check_order_frame + 1 == g_frame && t.check_order < g_checks_last.size() &&
                      g_checks_last[t.check_order].t == &t;
  const u32 next = placed ? t.check_order + 1 : UINT32_MAX;
  t.check_order = u32(g_checks_now.size());
  t.check_order_frame = g_frame;
  const u32 pages0 = t.sample_sizes[0] ? (t.sample_sizes[0] + 4095u) >> 12 : 0u;
  const u32 pages1 = t.sample_sizes[1] ? (t.sample_sizes[1] + 4095u) >> 12 : 0u;
  g_checks_now.push_back({&t, {t.sample_pages[0], t.sample_pages[1]}, {pages0, pages1}});
  g_check_ahead_expect = nullptr;
  if (next < g_checks_last.size()) {
    const CheckAhead &n = g_checks_last[next];
    __builtin_prefetch(&n.t->gpu_written);
    __builtin_prefetch(&n.t->hash_interval);
    __builtin_prefetch(&n.t->checked_frame);
    __builtin_prefetch(&n.t->sample_known);
    for (u32 i = 0; i < 2; ++i)
      if (n.pages[i] && n.counts[i])
        PrefetchCardRange(n.pages[i], n.counts[i]);
    g_check_ahead_expect = n.t;
    ++g_check_ahead_asked;
  }
}
}
std::string CheckAheadReport() {
  const std::string out = fmt::format("texture checks asked for ahead (renut_texture_check_ahead, A/B 513): {}, {} of them "
                                      "checked next; {} checks last frame",
                                      g_check_ahead_asked, g_check_ahead_met, g_checks_last_count);
  g_check_ahead_asked = g_check_ahead_met = 0;
  return out;
}

bool RefreshBindingLocked(u32 texture_va, const TextureFetch &device_fetch, const BindEffects &fx) {
  ::renut::gpu::census::Scope census_scope(::renut::gpu::census::kRefreshBinding);
  g_refresh_kind = 0;
  HostTexture *t = fx.transition[0];
  if (!t || fx.depth_source || fx.words_viewed || fx.handover_surface || fx.handover_image || fx.transition[1])
    return false;
  t->used_frame = g_frame;
  if (!fx.slot_texture || t->gpu_written || t->checked_frame == g_frame)
    return true;
  const auto *header = texture_va ? GuestPtr<const d3d::BaseTexture>(texture_va) : nullptr;
  if (!header && (texture_va || !banjo::renut_gpu::TextureFetchOnlyOn()))
    return false;
  TextureFetch fetch = header ? TextureFetch::FromHeader(header->Format) : device_fetch;
  if (!fetch.IsTexture() || fetch.BasePage() != device_fetch.BasePage())
    fetch = device_fetch;
  if (!fetch.IsTexture())
    return false;
  if (device_fetch.IsTexture() && std::memcmp(fetch.dword, device_fetch.dword, sizeof(fetch.dword)) != 0) {
    u32 desc[6], device_desc[6];
    MaskedDesc(fetch, desc);
    MaskedDesc(device_fetch, device_desc);
    if (!SameData(desc, device_desc)) {
      fetch = device_fetch;
    } else {
      u32 differ = 0;
      for (int i = 0; i < 6; ++i)
        differ |= desc[i] != device_desc[i] ? 1u << i : 0u;
      if ((differ & 0x29u) && banjo::renut_gpu::DeviceSwizzleOn())
        fetch = device_fetch;
    }
  }
  t->checked_frame = g_frame;
  if (!fetch.Tiled()) {
    g_refresh_kind = 1;
    RefreshLinearLocked(*t, fetch);
  } else {
    g_refresh_kind = 3;
    const uint64_t hash = CheckedHash(fetch, *t, true);
    if (!t->uploaded || hash != t->content_hash) {
      t->content_hash = hash;
      t->uploaded = Upload(*t, fetch, false);
      g_refresh_kind = 4;
    }
  }
  if (CheckAheadOn())
    CheckAheadStep(*t);
  return true;
}

namespace {
struct ExtentEntry {
  uint32_t key[6];
  uint32_t pages[2];
  uint32_t sizes[2];
  bool valid;
};
ExtentEntry g_extent_memo[2048];

ExtentEntry &ExtentSlot(const uint32_t key[6]) {
  uint32_t hash = 0;
  for (int i = 0; i < 6; ++i)
    hash = (hash ^ key[i]) * 0x9E3779B1u;
  return g_extent_memo[hash >> 21];
}
}

void PrefetchTextureGuestExtent(const TextureFetch &fetch) {
  __builtin_prefetch(&ExtentSlot(fetch.dword));
}

void TextureGuestExtent(const TextureFetch &fetch, uint32_t pages[2], uint32_t sizes[2]) {
  using Entry = ExtentEntry;
  static_assert(sizeof(fetch.dword) == sizeof(Entry::key));
  uint32_t key[6];
  std::memcpy(key, fetch.dword, sizeof(key));
  Entry &entry = ExtentSlot(key);
  if (entry.valid && std::memcmp(entry.key, key, sizeof(key)) == 0) {
    std::memcpy(pages, entry.pages, sizeof(entry.pages));
    std::memcpy(sizes, entry.sizes, sizeof(entry.sizes));
    return;
  }

  uint32_t base_bytes, mip_bytes;
  GetTextureDataSizes(fetch, base_bytes, mip_bytes);
  pages[0] = fetch.BasePage();
  sizes[0] = base_bytes;
  pages[1] = mip_bytes ? fetch.MipPage() : 0;
  sizes[1] = mip_bytes;
  std::memcpy(entry.key, key, sizeof(key));
  std::memcpy(entry.pages, pages, sizeof(entry.pages));
  std::memcpy(entry.sizes, sizes, sizeof(entry.sizes));
  entry.valid = true;
}

HostTexture *GetResolveTextureLocked(u32 texture_va, plume::RenderFormat format, RenderScale scale,
                                     const d3d::TextureFetchConstant *header_format, uint32_t cover_pixels) {
  TextureFetch fetch;
  return ResolveTarget(texture_va, format, scale, header_format, false, fetch, cover_pixels);
}

HostTexture *GetDepthResolveTextureLocked(u32 texture_va, RenderScale scale,
                                          const d3d::TextureFetchConstant *header_format) {
  TextureFetch fetch;
  HostTexture *t =
      ResolveTarget(texture_va, kDepthResolveFormat, scale, header_format, true, fetch);
  if (!t)
    return nullptr;
  if (!t->words) {
    auto words = std::make_unique<HostTexture>();
    words->width = t->width;
    words->height = t->height;
    words->scale = t->scale;
    words->alloc_width = t->alloc_width;
    words->alloc_height = t->alloc_height;
    words->host_format = kDepthResolveWordsFormat;
    plume::RenderTextureDesc desc = plume::RenderTextureDesc::Texture2D(
        t->alloc_width, t->alloc_height, 1, kDepthResolveWordsFormat);
    desc.flags |= plume::RenderTextureFlag::RENDER_TARGET;
    plume::RenderDevice *device = Video::Device();
    words->texture = device->createTexture(desc);
    if (!TextureCreated(words->texture.get())) {
      ReportDeviceLost(device);
      return nullptr;
    }
    words->texture->setName("renut depth resolve words");
    const plume::RenderTexture *targets[] = {t->texture.get(), words->texture.get()};
    t->depth_framebuffer = device->createFramebuffer(plume::RenderFramebufferDesc(targets, 2));
    if (!t->depth_framebuffer) {
      Video::RetireLocked(std::move(words->texture));
      return nullptr;
    }
    if (plume::RenderCommandList *cmd = Video::CommandListLocked()) {
      TransitionTextureLocked(words.get(), plume::RenderTextureLayout::COLOR_WRITE);
      cmd->discardTexture(words->texture.get());
    }
    t->words = std::move(words);
  }
  HostTexture *&words_entry = g_depth_words[fetch.BasePage()];
  if (words_entry != t) {
    words_entry = t;
    ++g_texture_epoch;
    BumpTexturePage(fetch.BasePage());
  }
  ++g_depth_epoch;
  ++t->resolves;
  return t;
}

HostTexture *GetDepthSliceScratchLocked(const HostTexture &like) {
  static std::unordered_map<uint64_t, std::unique_ptr<HostTexture>> scratch;
  const uint64_t key = (uint64_t(like.alloc_width) << 40) ^ (uint64_t(like.alloc_height) << 16) ^
                       uint64_t(like.host_format);
  auto &slot = scratch[key];
  if (slot && slot->texture && slot->words && slot->depth_framebuffer)
    return slot.get();
  plume::RenderDevice *device = Video::Device();
  auto t = std::make_unique<HostTexture>();
  t->width = like.width;
  t->height = like.height;
  t->scale = like.scale;
  t->alloc_width = like.alloc_width;
  t->alloc_height = like.alloc_height;
  t->host_format = like.host_format;
  t->render_target = true;
  plume::RenderTextureDesc desc =
      plume::RenderTextureDesc::Texture2D(like.alloc_width, like.alloc_height, 1, like.host_format);
  desc.flags |= plume::RenderTextureFlag::RENDER_TARGET;
  t->texture = device->createTexture(desc);
  if (!TextureCreated(t->texture.get()))
    return nullptr;
  t->texture->setName("ssasr depth slice scratch");
  auto words = std::make_unique<HostTexture>();
  words->width = t->width;
  words->height = t->height;
  words->scale = t->scale;
  words->alloc_width = t->alloc_width;
  words->alloc_height = t->alloc_height;
  words->host_format = kDepthResolveWordsFormat;
  plume::RenderTextureDesc wdesc =
      plume::RenderTextureDesc::Texture2D(t->alloc_width, t->alloc_height, 1, kDepthResolveWordsFormat);
  wdesc.flags |= plume::RenderTextureFlag::RENDER_TARGET;
  words->texture = device->createTexture(wdesc);
  if (!TextureCreated(words->texture.get())) {
    Video::RetireLocked(std::move(t->texture));
    return nullptr;
  }
  words->texture->setName("ssasr depth slice scratch words");
  const plume::RenderTexture *targets[] = {t->texture.get(), words->texture.get()};
  t->depth_framebuffer = device->createFramebuffer(plume::RenderFramebufferDesc(targets, 2));
  if (!t->depth_framebuffer) {
    Video::RetireLocked(std::move(words->texture));
    Video::RetireLocked(std::move(t->texture));
    return nullptr;
  }
  t->words = std::move(words);
  slot = std::move(t);
  RGPU_INFO("[renut] depth resolve slice scratch made: {}x{} (format {}; ssasr-nx, the stacked shadow cascades)",
            slot->alloc_width, slot->alloc_height, u32(slot->host_format));
  return slot.get();
}

namespace {

struct ScratchTarget {
  HostTexture target;
  std::unique_ptr<plume::RenderFramebuffer> framebuffer;
  std::unique_ptr<plume::RenderTextureView> view;
  uint32_t slot = UINT32_MAX;
};

uint32_t ScratchSlot(ScratchTarget &scratch) {
  if (scratch.slot != UINT32_MAX)
    return scratch.slot;
  scratch.view = scratch.target.texture->createTextureView(
      plume::RenderTextureViewDesc::Texture2D(scratch.target.host_format));
  if (!scratch.view)
    return kInvalidDescriptor;
  scratch.slot = Video::AllocateTextureSlotLocked();
  if (scratch.slot != kInvalidDescriptor)
    Video::SetTextureSlotLocked(scratch.slot, scratch.target.texture.get(), scratch.view.get());
  return scratch.slot;
}
std::unordered_map<uint64_t, std::unique_ptr<ScratchTarget>> g_scratch_targets;
std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> g_mip_pipelines;

ScratchTarget *GetScratchTarget(plume::RenderFormat format, uint32_t width, uint32_t height) {
  const uint64_t key = uint64_t(format) << 40 | uint64_t(width) << 20 | height;
  auto &entry = g_scratch_targets[key];
  if (entry)
    return entry.get();
  auto scratch = std::make_unique<ScratchTarget>();
  HostTexture &t = scratch->target;
  plume::RenderTextureDesc desc = plume::RenderTextureDesc::Texture2D(width, height, 1, format);
  desc.flags |= plume::RenderTextureFlag::RENDER_TARGET;
  plume::RenderDevice *device = Video::Device();
  t.texture = device->createTexture(desc);
  if (!TextureCreated(t.texture.get())) {
    t.texture.reset();
    ReportDeviceLost(device);
    return nullptr;
  }
  t.texture->setName("renut scratch target");
  t.host_format = format;
  t.width = t.alloc_width = width;
  t.height = t.alloc_height = height;
  const plume::RenderTexture *targets[] = {t.texture.get()};
  scratch->framebuffer = device->createFramebuffer(plume::RenderFramebufferDesc(targets, 1));
  if (!scratch->framebuffer) {
    Video::RetireLocked(std::move(t.texture));
    return nullptr;
  }
  if (plume::RenderCommandList *cmd = Video::CommandListLocked()) {
    TransitionTextureLocked(&t, plume::RenderTextureLayout::COLOR_WRITE);
    cmd->discardTexture(t.texture.get());
  }
  entry = std::move(scratch);
  return entry.get();
}

plume::RenderPipeline *MipPipeline(plume::RenderFormat format) {
  auto &pipeline = g_mip_pipelines[uint32_t(format)];
  if (pipeline)
    return pipeline.get();
  auto &s = State();
  plume::RenderGraphicsPipelineDesc desc;
  desc.pipelineLayout = s.utility_layout.get();
  desc.vertexShader = s.present_vs.get();
  desc.pixelShader = s.texture_mip_ps.get();
  desc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
  desc.cullMode = plume::RenderCullMode::NONE;
  desc.renderTargetCount = 1;
  desc.renderTargetFormat[0] = format;
  desc.renderTargetBlend[0] = plume::RenderBlendDesc::Copy();
  desc.depthTargetFormat = plume::RenderFormat::UNKNOWN;
  pipeline = s.device->createGraphicsPipeline(desc);
  if (!pipeline) {
    RGPU_ERROR("Texture mip pipeline creation failed (format {})", uint32_t(format));
    return nullptr;
  }
  pipeline->setName("renut texture mip");
  return pipeline.get();
}

uint32_t Level0Slot(HostTexture &t) {
  if (t.level0_slot != UINT32_MAX)
    return t.level0_slot;
  plume::RenderTextureViewDesc desc = t.view_desc;
  desc.mipSlice = 0;
  desc.mipLevels = 1;
  desc.componentMapping = plume::RenderComponentMapping();
  t.level0_view = t.texture->createTextureView(desc);
  if (!t.level0_view)
    return kInvalidDescriptor;
  t.level0_slot = Video::AllocateTextureSlotLocked();
  if (t.level0_slot != kInvalidDescriptor)
    Video::SetTextureSlotLocked(t.level0_slot, t.texture.get(), t.level0_view.get());
  return t.level0_slot;
}

}

HostTexture *ResolveStagingLocked(const HostTexture *dest) {
  ScratchTarget *scratch = GetScratchTarget(dest->host_format, dest->alloc_width, dest->alloc_height);
  return scratch ? &scratch->target : nullptr;
}

HostTexture *ResolveSourceStagingLocked(plume::RenderFormat format, uint32_t width, uint32_t height) {
  ScratchTarget *scratch = GetScratchTarget(format, width, height);
  return scratch ? &scratch->target : nullptr;
}

uint32_t ResolveSourceStagingSlotLocked(plume::RenderFormat format, uint32_t width, uint32_t height) {
  ScratchTarget *scratch = GetScratchTarget(format, width, height);
  return scratch ? ScratchSlot(*scratch) : kInvalidDescriptor;
}

REXCVAR_DEFINE_BOOL(renut_resolve_mips_one_barrier, true, "Renut",
                    "A scaled resolve destination's host levels: the scratch targets made copy sources together before "
                    "the copies (one barrier). false: one before each copy, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

void UpdateResolveMipsLocked(HostTexture *texture, const plume::RenderRect &rect) {
  auto &s = State();
  plume::RenderCommandList *cmd = Video::CommandListLocked();
  if (!texture || !texture->texture || !texture->extra_levels || !cmd || !s.texture_mip_ps)
    return;
  HostTexture &t = *texture;
  plume::RenderPipeline *pipeline = MipPipeline(t.host_format);
  const uint32_t source_slot = Level0Slot(t);
  if (!pipeline || source_slot == kInvalidDescriptor)
    return;
  static const uint32_t kProfileLabel = gpu_profile::Label("resolve host mip levels");
  gpu_profile::Mark(s, kProfileLabel);

  struct Level {
    ScratchTarget *scratch;
    plume::RenderRect region;
  };
  Level levels[kMaxExtraLevels] = {};
  const uint32_t count = std::min(t.extra_levels, uint32_t(std::size(levels)));
  const int32_t align = 1 << count;
  const plume::RenderRect aligned(rect.left & ~(align - 1), rect.top & ~(align - 1),
                                  (rect.right + align - 1) & ~(align - 1),
                                  (rect.bottom + align - 1) & ~(align - 1));
  TransitionTextureLocked(&t, plume::RenderTextureLayout::SHADER_READ);
  uint32_t source = source_slot;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t level = i + 1;
    const int32_t span = 1 << level;
    const uint32_t width = std::max(1u, t.alloc_width >> level);
    const uint32_t height = std::max(1u, t.alloc_height >> level);
    Level &l = levels[i];
    l.region = plume::RenderRect(std::min(aligned.left >> level, int32_t(width)),
                                 std::min(aligned.top >> level, int32_t(height)),
                                 std::min((aligned.right + span - 1) >> level, int32_t(width)),
                                 std::min((aligned.bottom + span - 1) >> level, int32_t(height)));
    if (l.region.right <= l.region.left || l.region.bottom <= l.region.top)
      break;
    l.scratch = GetScratchTarget(t.host_format, width, height);
    if (!l.scratch || source == kInvalidDescriptor) {
      l.scratch = nullptr;
      break;
    }
    if (i > 0) {
      TransitionTextureLocked(&levels[i - 1].scratch->target, plume::RenderTextureLayout::SHADER_READ);
    }
    TransitionTextureLocked(&l.scratch->target, plume::RenderTextureLayout::COLOR_WRITE);
    cmd->setFramebuffer(l.scratch->framebuffer.get());
    cmd->setGraphicsPipelineLayout(s.utility_layout.get());
    cmd->setPipeline(pipeline);
    cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
    cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);
    cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height)));
    cmd->setScissors(l.region);
    UtilityPush push{};
    push.scale[0] = push.scale[1] = 1.0f;
    push.texture_index = source;
    push.sampler_index = kPointClampSamplerSlot;
    push.param0 = 2.0f;
    cmd->setGraphicsPushConstants(0, &push, 0, sizeof(push));
    cmd->drawInstanced(3, 1, 0, 0);
    source = ScratchSlot(*l.scratch);
  }

  TransitionTextureLocked(&t, plume::RenderTextureLayout::COPY_DEST);
  static const bool one_barrier = REXCVAR_GET(renut_resolve_mips_one_barrier);
  if (one_barrier) {
    for (uint32_t i = 0; i < count; ++i) {
      if (levels[i].scratch)
        TransitionTextureLocked(&levels[i].scratch->target, plume::RenderTextureLayout::COPY_SOURCE);
    }
  }
  for (uint32_t i = 0; i < count; ++i) {
    const Level &l = levels[i];
    if (!l.scratch)
      continue;
    if (!one_barrier)
      TransitionTextureLocked(&l.scratch->target, plume::RenderTextureLayout::COPY_SOURCE);
    const plume::RenderBox box(l.region.left, l.region.top, l.region.right, l.region.bottom);
    cmd->copyTextureRegion(
        plume::RenderTextureCopyLocation::Subresource(t.texture.get(), i + 1, 0),
        plume::RenderTextureCopyLocation::Subresource(l.scratch->target.texture.get()),
        uint32_t(l.region.left), uint32_t(l.region.top), 0, &box);
  }
  TransitionTextureLocked(&t, plume::RenderTextureLayout::SHADER_READ);
}

namespace {

uint64_t HostTextureBytes(const HostTexture &t) {
  if (!t.texture)
    return 0;
  const uint32_t block = std::max(plume::RenderFormatBlockWidth(t.host_format), 1u);
  const uint64_t block_bytes = plume::RenderFormatSize(t.host_format);
  const uint32_t layers = t.stacked ? StackedLayers(t) : t.depth;
  uint64_t bytes = 0;
  for (uint32_t level = 0; level < t.mip_levels; ++level) {
    const uint64_t w = std::max(1u, t.alloc_width >> level);
    const uint64_t h = std::max(1u, t.alloc_height >> level);
    const uint64_t d = t.dimension == TextureDimension::Tex3D && !t.stacked
                           ? std::max(1u, t.depth >> level)
                           : layers;
    bytes += (w + block - 1) / block * ((h + block - 1) / block) * block_bytes * d;
  }
  if (t.words)
    bytes += HostTextureBytes(*t.words);
  return bytes;
}

}

TextureMemory TextureMemoryLocked() {
  TextureMemory usage;
  for (const auto &[va, t] : g_textures) {
    if (!t || !t->texture)
      continue;
    const uint64_t bytes = HostTextureBytes(*t);
    ++usage.textures;
    usage.bytes += bytes;
    if (t->render_target) {
      ++usage.resolve_targets;
      usage.resolve_bytes += bytes;
    }
  }
  return usage;
}

namespace {
uint32_t SamplerSlotUncached(const TextureFetch &fetch, RenderScale lod_scale);
}

uint32_t SamplerSlotLocked(const TextureFetch &fetch, RenderScale lod_scale) {
  struct Memo {
    bool valid = false;
    u32 words[4] = {};
    RenderScale lod_scale;
    uint32_t min_anisotropy = 1;
    bool f32_point = false;
    uint64_t ratio = 0;
    uint32_t slot = 0;
  };
  static Memo memo[256];
  const uint32_t min_anisotropy = MinAnisotropy();
  const u32 words[4] = {fetch.dword[0], fetch.dword[3], fetch.dword[4], fetch.dword[5]};
  const bool f32_point = banjo::renut_gpu::Float32PointFilterOn() && IsFloat32TextureFormat(fetch.Format());
  const uint64_t ratio = ScaleRatioKeysOn() ? lod_scale.Ratio() : 0;
  Memo &entry = memo[(words[0] * 0x9E3779B1u ^ words[1] * 0x85EBCA6Bu ^ words[2] * 0xC2B2AE35u ^
                      words[3] ^ lod_scale.code * 0x27D4EB2Fu ^ (f32_point ? 0x5BD1E995u : 0u)) >> 24];
  if (entry.valid && entry.lod_scale == lod_scale && entry.min_anisotropy == min_anisotropy &&
      entry.f32_point == f32_point && entry.ratio == ratio && std::memcmp(entry.words, words, sizeof(words)) == 0)
    return entry.slot;
  const uint32_t slot = SamplerSlotUncached(fetch, lod_scale);
  entry.valid = true;
  std::memcpy(entry.words, words, sizeof(words));
  entry.lod_scale = lod_scale;
  entry.ratio = ratio;
  entry.min_anisotropy = min_anisotropy;
  entry.f32_point = f32_point;
  entry.slot = slot;
  return slot;
}

namespace {

uint32_t SamplerSlotUncached(const TextureFetch &fetch, RenderScale lod_scale) {
  auto address = [](TextureAddress mode) {
    switch (mode) {
    case TextureAddress::Wrap:
      return plume::RenderTextureAddressMode::WRAP;
    case TextureAddress::Mirror:
      return plume::RenderTextureAddressMode::MIRROR;
    case TextureAddress::Border:
    case TextureAddress::MirrorOnceBorder:
      return plume::RenderTextureAddressMode::BORDER;
    case TextureAddress::MirrorOnce:
    case TextureAddress::MirrorOnceBorderHalf:
      return plume::RenderTextureAddressMode::MIRROR_ONCE;
    default:
      return plume::RenderTextureAddressMode::CLAMP;
    }
  };
  auto filter = [](TextureFilter f) {
    return f == TextureFilter::Point ? plume::RenderFilter::NEAREST : plume::RenderFilter::LINEAR;
  };

  plume::RenderSamplerDesc desc;
  desc.addressU = address(fetch.Address(0));
  desc.addressV = address(fetch.Address(1));
  desc.addressW = address(fetch.Address(2));
  desc.magFilter = filter(fetch.MagFilter());
  desc.minFilter = filter(fetch.MinFilter());
  desc.mipmapMode = fetch.MipFilter() == TextureFilter::Point ? plume::RenderMipmapMode::NEAREST
                                                              : plume::RenderMipmapMode::LINEAR;
  const uint32_t aniso = fetch.Anisotropy();
  desc.anisotropyEnabled = aniso > 1 && aniso <= 5;
  desc.maxAnisotropy = desc.anisotropyEnabled ? (1u << (aniso - 1)) : 1;
  const uint32_t min_anisotropy = MinAnisotropy();
  if (min_anisotropy > desc.maxAnisotropy && lod_scale.code == 0 &&
      desc.minFilter == plume::RenderFilter::LINEAR &&
      desc.magFilter == plume::RenderFilter::LINEAR &&
      fetch.MipFilter() != TextureFilter::BaseMap && fetch.MaxMipLevel() > fetch.MinMipLevel()) {
    desc.anisotropyEnabled = true;
    desc.maxAnisotropy = min_anisotropy;
  }
  {
    static uint64_t made[6] = {};
    ++made[std::min<uint32_t>(aniso, 5u)];
    const uint64_t total = made[0] + made[1] + made[2] + made[3] + made[4] + made[5];
    if ((total & (total - 1)) == 0 && total >= 16)
      RGPU_INFO("[renut] samplers made: {} without anisotropy, {} at 2:1, {} at 4:1, {} at 8:1, {} at 16:1 (the game's "
                "own; banjo_renut_anisotropy_cap {})",
                made[0] + made[1], made[2], made[3], made[4], made[5], AnisotropyCap());
    const uint32_t cap = AnisotropyCap();
    if (cap && desc.anisotropyEnabled && desc.maxAnisotropy > cap) {
      desc.maxAnisotropy = cap;
      desc.anisotropyEnabled = cap > 1;
    }
  }
  if (banjo::renut_gpu::Float32PointFilterOn() && IsFloat32TextureFormat(fetch.Format())) {
    const bool asked = desc.minFilter == plume::RenderFilter::LINEAR || desc.magFilter == plume::RenderFilter::LINEAR ||
                       desc.mipmapMode == plume::RenderMipmapMode::LINEAR || desc.anisotropyEnabled;
    if (asked && banjo::renut_gpu::DiagFormatsOn()) {
      static uint32_t logged = 0;
      if (logged++ < 8)
        RGPU_INFO("[formats] a 32-bit float texture (guest format {}) asked for filtering: point-sampled "
                  "(renut_float32_point_filter)", u32(fetch.Format()));
    }
    desc.minFilter = plume::RenderFilter::NEAREST;
    desc.magFilter = plume::RenderFilter::NEAREST;
    desc.mipmapMode = plume::RenderMipmapMode::NEAREST;
    desc.anisotropyEnabled = false;
    desc.maxAnisotropy = 1;
  }
  desc.minLOD = float(fetch.MinMipLevel());
  desc.maxLOD = fetch.MipFilter() == TextureFilter::BaseMap ? float(fetch.MinMipLevel())
                                                            : float(fetch.MaxMipLevel());
  desc.mipLODBias = float(fetch.LodBias()) / 32.0f;
  if (lod_scale.Factor() > 1.0f) {
    desc.minLOD = 0.0f;
    if (desc.minFilter == plume::RenderFilter::LINEAR) {
      desc.maxLOD = std::log2(lod_scale.Factor());
      desc.mipmapMode = plume::RenderMipmapMode::LINEAR;
    } else {
      desc.maxLOD = 0.0f;
    }
  }
  switch (fetch.BorderColor()) {
  case 1:
    desc.borderColor = plume::RenderBorderColor::OPAQUE_WHITE;
    break;
  case 0:
    desc.borderColor = plume::RenderBorderColor::TRANSPARENT_BLACK;
    break;
  default:
    desc.borderColor = plume::RenderBorderColor::OPAQUE_BLACK;
    break;
  }

  uint64_t key = uint64_t(desc.addressU) | uint64_t(desc.addressV) << 4 |
                 uint64_t(desc.addressW) << 8 | uint64_t(desc.magFilter) << 12 |
                 uint64_t(desc.minFilter) << 14 | uint64_t(desc.mipmapMode) << 16 |
                 uint64_t(desc.maxAnisotropy) << 18 | uint64_t(fetch.MinMipLevel()) << 24 |
                 uint64_t(fetch.MaxMipLevel()) << 28 | uint64_t(fetch.MipFilter()) << 32 |
                 uint64_t(uint32_t(fetch.LodBias()) & 0x3FF) << 34 | uint64_t(desc.borderColor) << 44 |
                 uint64_t(lod_scale.code) << 48;
  const uint64_t scaled_ratio = (ScaleRatioKeysOn() && lod_scale.Factor() > 1.0f) ? lod_scale.Ratio() : 0;
  if (scaled_ratio) {
    auto found = g_scaled_samplers.find(ScaledSamplerKey{key, scaled_ratio});
    if (found != g_scaled_samplers.end())
      return found->second;
  } else {
    auto it = g_samplers.find(key);
    if (it != g_samplers.end())
      return it->second;
  }
  auto made_at_another_ratio = [&](uint32_t otherwise) {
    if (scaled_ratio) {
      auto any = g_scaled_any.find(key);
      if (any != g_scaled_any.end())
        return any->second;
    }
    return otherwise;
  };

  auto &s = State();
  uint32_t slot = UINT32_MAX;
  for (uint32_t i = kFirstDynamicSamplerSlot; i + kSamplerVariants <= kSamplerDescriptorCount; i += kSamplerVariants) {
    if (!s.sampler_slot_used[i]) {
      slot = i;
      break;
    }
  }
  if (slot == UINT32_MAX) {
    static bool logged = false;
    if (!logged) {
      RGPU_WARN("Sampler table full; falling back to linear clamp");
      logged = true;
    }
    return made_at_another_ratio(kLinearClampSamplerSlot);
  }
  auto sampler = s.device->createSampler(desc);
  if (!sampler)
    return made_at_another_ratio(kLinearClampSamplerSlot);
  s.sampler_slot_used[slot] = true;
  s.sampler_set->setSampler(slot, sampler.get());
  for (uint32_t v = 1; v < kSamplerVariants; ++v) {
    plume::RenderSamplerDesc d = desc;
    const bool linear = v == 1 || v == 4;
    d.magFilter = d.minFilter = linear ? plume::RenderFilter::LINEAR : plume::RenderFilter::NEAREST;
    if (v >= 3)
      d.mipmapMode = plume::RenderMipmapMode::NEAREST;
    if (!linear) {
      d.anisotropyEnabled = false;
      d.maxAnisotropy = 1;
      if (lod_scale.Factor() > 1.0f)
        d.maxLOD = 0.0f;
    }
    auto variant = s.device->createSampler(d);
    s.sampler_set->setSampler(slot + v, variant ? variant.get() : sampler.get());
    if (variant)
      g_sampler_objects.push_back(std::move(variant));
  }
  g_sampler_objects.push_back(std::move(sampler));
  if (scaled_ratio) {
    g_scaled_samplers.emplace(ScaledSamplerKey{key, scaled_ratio}, slot);
    const bool first_of_key = g_scaled_any.emplace(key, slot).second;
    static uint32_t remade = 0;
    if (!first_of_key && (remade < 4 || (remade & (remade - 1)) == 0))
      RGPU_INFO("[renut] sd_renut_scale_ratio_keys: a resolve destination's sampler made again for code {} at {}/{} "
                "({} so far; the code alone would have reused one made at another ratio)",
                lod_scale.code, uint32_t(scaled_ratio >> 32), uint32_t(scaled_ratio), remade + 1);
    if (!first_of_key)
      ++remade;
  } else {
    g_samplers.emplace(key, slot);
  }
  return slot;
}

}

HostTexture *S4TextureBySlotLocked(uint32_t slot, const char **what) {
  for (auto &[va, t] : g_textures) {
    if (!t)
      continue;
    if (t->slot == slot) {
      *what = "texture";
      return t.get();
    }
    if (t->level0_slot == slot) {
      *what = "texture level 0 view";
      return t.get();
    }
    for (const auto &v : t->swizzle_views)
      if (v.slot == slot) {
        *what = "texture swizzle view";
        return t.get();
      }
    for (const auto &v : t->words_views)
      if (v.slot == slot) {
        *what = "depth words view";
        return t.get();
      }
    if (t->words && t->words->slot == slot) {
      *what = "depth words";
      return t.get();
    }
  }
  return nullptr;
}

HostTexture *S4ResolveTargetByPageLocked(uint32_t base_page) {
  auto it = g_resolve_targets.find(base_page);
  return it != g_resolve_targets.end() ? it->second : nullptr;
}

}
