#include "renut_engine/gpu/ssasr_host50.h"
#include <rex/latched_switch.h>
#include "renut_engine/gpu/render/surfaces.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <numeric>
#include <string>
#include <mutex>
#include <unordered_map>
#include <vector>

#include <rex/cvar.h>

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/ultimate.h"
#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/render/format.h"
#include "renut_engine/gpu/render/graphics_options.h"
#include "renut_engine/gpu/render/textures.h"
#include "renut_engine/gpu/guest/guest_memory.h"
#include "renut_engine/gpu/guest/widescreen.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/perf/frame_stats.h"
#include "renut_engine/gpu/sasrt_gpu_round.h"
#include <rex/filesystem/devices/host_path_file.h>
#include <rex/audio/xma/context.h>
#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>
#endif
#if defined(__SWITCH__)
#include <switch.h>
#include <rex/ui/switch_saltynx.h>
#include <threading_switch.h>
#endif

REXCVAR_DEFINE_BOOL(renut_ui_target_keep, true, "Banjo/Renut",
                    "The UI target (the HUD drawn at the display's resolution) kept across the composite target's new "
                    "images while its size, format and samples match (Gears-NX: one made a frame in its cutscenes). "
                    "false: made again for a new image, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_all_surface_headers, false, "Banjo/Renut",
                    "From rehatched-nx: the header of every bound surface (not only those on the stack, "
                    "blur_renut_stack_surface_headers) is kept as the game bound it, with each draw, clear and resolve, "
                    "and the render thread reads that (a game that re-points a heap header between EDRAM views drew to "
                    "the wrong view). Pair it with banjo_renut_chain_reuse and banjo_deko3d_scanout_handover off. "
                    "false: a heap header is read as it is when the render thread gets to it, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_keep_unused_targets, true, "Banjo/Renut",
                    "tw2de_nx: a render target no surface uses any more is kept for 250 ms for a surface that takes the "
                    "same EDRAM view again, instead of being destroyed and made anew (a game that switches one surface "
                    "between two views every frame: tw2de_nx made 8 images a frame, 4 % of a core in the kernel's "
                    "mapping calls). false: retired at once, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_renut_kept_targets, 24, "Banjo/Renut",
                     "With banjo_renut_keep_unused_targets: how many unused targets are kept at most (the oldest goes)");
REXCVAR_DEFINE_INT32(banjo_renut_game_3d_height, 720, "Banjo/Renut",
                     "The height of the 3D frame the game draws on the Xbox 360 (720: a 720p game; PGR3: 600): "
                     "banjo_renut_render_height_* (and the dynamic resolution's heights) are the 3D frame's heights "
                     "in lines, its targets scaled by height / this. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
static int32_t Game3DHeight() {
  static const int32_t base = std::clamp(int32_t(REXCVAR_GET(banjo_renut_game_3d_height)), 360, 1080);
  return base;
}
static int32_t ScaleHeightForLines(int32_t want) {
  const int32_t base = Game3DHeight();
  const int32_t lines = std::clamp(want, 360, 1080);
  if (base == 720)
    return std::clamp((lines + 4) / 9 * 9, 360, 1080);
  return int32_t((int64_t(lines) * 720 + base / 2) / base);
}
static int32_t LinesForScaleHeight(int32_t h) {
  const int32_t base = Game3DHeight();
  return base == 720 ? h : int32_t((int64_t(h) * base + 360) / 720);
}
REXCVAR_DEFINE_STRING(renut_resolution, "720p", "Nuts&Bolts/Graphics",
                      "Internal render resolution, by its height: 480p, 720p (the game's own), "
                      "1080p, 1440p or 4K (2160 lines). Applies from the next frame.")
    .allowed({"480p", "720p", "1080p", "1440p", "4K"});

REXCVAR_DECLARE(bool, blur_renut_stack_surface_headers);

REXCVAR_DEFINE_BOOL(renut_color_info_epoch, true, "Renut",
                    "A render target bound again with another RB_COLOR_INFO (gamma, colour exponent bias) counts as a "
                    "new surface for the fast draw path's kept answers (Theft4-NX). Exact: only caches are dropped. "
                    "false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_color_info_epoch_bits, true, "Renut",
                    "renut_color_info_epoch: only a change of the format or exponent bias bits of RB_COLOR_INFO (what "
                    "the fast path's kept answers read) raises the surface epoch, not a new EDRAM base alone. false: "
                    "any change, as port 429")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu {
namespace {
uint64_t g_color_info_epoch_bumps = 0;
[[gnu::always_inline]] inline bool ColorInfoEpochChange(u32 was, u32 now) {
  static std::atomic<int8_t> on_latch{0};
  const bool on = ::rex::LatchedFlag(on_latch, [&] { return bool(REXCVAR_GET(renut_color_info_epoch)); });
  static std::atomic<int64_t> bits_latch{std::numeric_limits<int64_t>::min()};
  const u32 bits = u32(::rex::LatchedInt(bits_latch, [&] { return int32_t(REXCVAR_GET(renut_color_info_epoch_bits) ? 0x03FF0000u : 0xFFFFFFFFu); }));
  if (!on || ((was ^ now) & bits) == 0) [[likely]]
    return false;
  const uint64_t n = ++g_color_info_epoch_bumps;
  if ((n & (n - 1)) == 0 || (n & 0xFFFFu) == 0)
    RGPU_INFO("[renut] renut_color_info_epoch: {} surface epoch raises (a target bound again with another format or "
              "exponent bias; each drops the fast path's kept answers)", n);
  return true;
}
}

void ForgetBoundTargetsLocked();
uint64_t g_surface_epoch = 1;
uint64_t g_framebuffer_epoch = 1;

namespace {

RenderScale g_resolution_scale;
bool g_resolution_latched = false;
RenderScale g_prev_resolution_scale;
std::atomic<uint32_t> g_current_set_mb{0};

constexpr uint32_t kMenuFrames = 30;
RenderScale g_ui_scale;
uint32_t g_internal_heights = 720u | 720u << 16;
constexpr int kMaxDynamicSteps = 10;
int32_t g_dynamic_steps[2][kMaxDynamicSteps] = {};
int g_dynamic_count[2] = {0, 0};
std::atomic<int> g_dynamic_step{0};
std::atomic<int> g_dynamic_active{0};
std::atomic<bool> g_dynamic_docked{false};
int32_t g_code_height[2] = {0, 0};
uint64_t g_code_used[2] = {0, 0};
uint64_t g_latches = 0;
struct UiTarget {
  HostSurface *scene = nullptr;
  uint64_t scene_generation = 0;
  std::unique_ptr<HostSurface> surface;
  bool redirect = false;
};
UiTarget g_ui, g_ui_depth;
bool g_composite_seen = false;
uint32_t g_frames_without_composite = kMenuFrames;

struct FramebufferKey {
  const HostSurface *colors[d3d::kMaxRenderTargets] = {};
  uint64_t color_generations[d3d::kMaxRenderTargets] = {};
  const HostSurface *depth = nullptr;
  uint64_t depth_generation = 0;

  bool operator==(const FramebufferKey &o) const {
    for (uint32_t i = 0; i < d3d::kMaxRenderTargets; ++i) {
      if (colors[i] != o.colors[i] || color_generations[i] != o.color_generations[i])
        return false;
    }
    return depth == o.depth && depth_generation == o.depth_generation;
  }
};

struct CachedFramebuffer {
  FramebufferKey key;
  std::unique_ptr<plume::RenderFramebuffer> framebuffer;
};

uint32_t g_msaa_latched = 0;

uint64_t TargetKey(const d3d::SurfaceDesc &desc, bool depth, plume::RenderFormat format,
                   RenderScale scale) {
  const u32 info = desc.SurfaceInfo;
  const uint64_t msaa = ((info >> 16) & 3) == 0 ? 0 : g_msaa_latched >= 4 ? 2 : g_msaa_latched >= 2 ? 1 : 0;
  return uint64_t(u32(desc.ColorInfo) & 0xFFF) | uint64_t(info & 0x3FFF) << 12 |
         uint64_t((info >> 16) & 3) << 26 | uint64_t(depth) << 28 |
         uint64_t(scale.code & 7) << 29 | uint64_t(u32(format) & 0xFFFFFF) << 32 | msaa << 56;
}

std::unordered_map<uint64_t, std::unique_ptr<HostSurface>> g_targets;
std::unordered_map<u32, uint64_t> g_surface_keys;
std::unordered_map<uint64_t, uint32_t> g_target_users;
std::unordered_map<uint64_t, int64_t> g_unused_targets;
std::vector<CachedFramebuffer> g_framebuffers;
struct RecentFramebuffer {
  FramebufferKey key;
  plume::RenderFramebuffer *framebuffer = nullptr;
  uint64_t epoch = 0;
};
RecentFramebuffer g_recent_framebuffers[4];
uint64_t g_next_generation = 1;
std::unordered_map<uint64_t, uint8_t> g_depth_view_formats;
uint32_t g_tiling_width = 0;
uint32_t g_tiling_height = 0;

void ForgetFramebuffers(const HostSurface *surface) {
  for (size_t i = 0; i < g_framebuffers.size();) {
    const FramebufferKey &key = g_framebuffers[i].key;
    bool uses = key.depth == surface;
    for (const HostSurface *color : key.colors)
      uses = uses || color == surface;
    if (uses) {
      Video::RetireLocked(std::move(g_framebuffers[i].framebuffer));
      g_framebuffers[i] = std::move(g_framebuffers.back());
      g_framebuffers.pop_back();
      ++g_framebuffer_epoch;
    } else {
      ++i;
    }
  }
}

struct SurfaceMemo {
  u32 va = 0, size = 0, info = 0, format = 0, color_info = 0;
  uint64_t epoch = 0;
  HostSurface *surface = nullptr;
};
SurfaceMemo g_surface_memo[256];

void FreeDepthViews(std::vector<DepthImage::View> &views) {
  for (DepthImage::View &v : views) {
    if (v.slot != UINT32_MAX && v.slot != kInvalidDescriptor)
      Video::FreeTextureSlotLocked(v.slot);
    Video::RetireLocked(std::move(v.view));
  }
  views.clear();
}

uint64_t g_sasrt_table_epoch = 1;

void RetireTarget(HostSurface &surface) {
  ++g_sasrt_table_epoch;
  for (UiTarget *u : {&g_ui, &g_ui_depth}) {
    if (&surface == u->scene) {
      u->scene = nullptr;
      u->redirect = false;
      if (u->surface && u->surface->texture)
        RetireTarget(*u->surface);
    }
  }
  if (surface.handed)
    DepthHandOverBeforeRetireLocked(&surface);
  if (surface.depth) {
    UiDepthPartialBeforeRetireLocked(&surface);
    CascadeLayersForgetSurfaceLocked(&surface);
  }
  FreeDepthViews(surface.handover_views);
  FreeDepthViews(surface.handover_row_views);
  surface.stencil_used = false;
  ++g_surface_epoch;
  ForgetFramebuffers(&surface);
  if (surface.sample_slot != UINT32_MAX)
    Video::FreeTextureSlotLocked(surface.sample_slot);
  surface.sample_slot = UINT32_MAX;
  Video::RetireLocked(std::move(surface.sample_view));
  if (surface.stencil_slot != UINT32_MAX && surface.stencil_slot != kInvalidDescriptor)
    Video::FreeTextureSlotLocked(surface.stencil_slot);
  surface.stencil_slot = UINT32_MAX;
  Video::RetireLocked(std::move(surface.stencil_view));
  Video::RetireLocked(std::move(surface.texture));
}

plume::RenderSampleCounts SampleCount(u32 info_word) {
  switch ((info_word >> 16) & 3) {
  case 1:
    return plume::RenderSampleCount::COUNT_2;
  case 2:
    return plume::RenderSampleCount::COUNT_4;
  default:
    return plume::RenderSampleCount::COUNT_1;
  }
}

bool BuildTarget(HostSurface &surface, const d3d::SurfaceDesc &desc, uint32_t min_width,
                 uint32_t min_height, RenderScale scale) {
  surface.size_word = desc.Size;
  surface.info_word = desc.SurfaceInfo;
  surface.format_word = desc.Format;
  surface.color_info_word = desc.ColorInfo;
  surface.width = std::max(d3d::SurfaceWidth(surface.size_word), min_width);
  surface.height = std::max(d3d::SurfaceHeight(surface.size_word), min_height);
  surface.scale = scale;
  surface.rr_open = surface.rr_live;
  std::fill(std::begin(surface.profile_labels), std::end(surface.profile_labels), UINT32_MAX);
  const uint32_t host_width = surface.scale.Size(surface.width);
  const uint32_t host_height = surface.scale.Size(surface.height);
  surface.depth = d3d::IsDepthFormat(surface.format_word);
  surface.sasrt_fixed16 = !surface.depth && (((u32(desc.ColorInfo) >> 16) & 0xF) == 4u ||
                                             ((u32(desc.ColorInfo) >> 16) & 0xF) == 5u);
  surface.samples = SampleCount(surface.info_word);
  if (const uint32_t want = banjo::renut_gpu::PortraitMsaaSamples();
      want && uint32_t(surface.samples) > want && surface.width <= 128 && surface.height <= 128) {
    static uint32_t logged = 0;
    if (logged++ < 8)
      RGPU_INFO("Surface {:08X}: {}x{} {} with x{} MSAA made x{} (banjo_renut_portrait_msaa_samples)", surface.guest_va,
                surface.width, surface.height, surface.depth ? "depth" : "colour", u32(surface.samples), want);
    surface.samples = want == 2 ? plume::RenderSampleCount::COUNT_2 : plume::RenderSampleCount::COUNT_1;
  }
  if (const uint32_t want = g_msaa_latched ? g_msaa_latched : banjo::renut_gpu::MsaaLevel();
      uint32_t(surface.samples) > want)
    surface.samples = want == 2 ? plume::RenderSampleCount::COUNT_2 : plume::RenderSampleCount::COUNT_1;
  if (surface.depth) {
    surface.format = DepthTargetFormat(surface.format_word);
    if (banjo::renut_gpu::Depth24On()) {
      const auto it = g_depth_view_formats.find(TargetKey(desc, true, plume::RenderFormat::UNKNOWN, scale));
      if (it != g_depth_view_formats.end() && (it->second & 2))
        surface.format = DepthTargetFormat();
    }
    if (banjo::renut_gpu::DepthFloatNoStencilOn() && surface.format == plume::RenderFormat::D32_FLOAT_S8_UINT &&
        (surface.format_word & 0x3F) == u32(GpuTextureFormat::Fmt24_8_Float)) {
      surface.format = plume::RenderFormat::D32_FLOAT;
      static uint32_t logged = 0;
      if (logged++ < 8)
        RGPU_INFO("[formats] depth target {:08X} {}x{} made D32F without stencil (renut_depth_float_no_stencil)",
                  surface.guest_va, surface.width, surface.height);
    }
    if (surface.format == plume::RenderFormat::D24_UNORM_S8_UINT) {
      static uint32_t logged = 0;
      if (logged++ < 16)
        RGPU_INFO("Depth target {:08X}: {}x{} x{} samples, 24-bit unorm depth with stencil (banjo_deko3d_depth24)",
                  surface.guest_va, surface.width, surface.height, u32(surface.samples));
    }
  } else {
    surface.format = SurfaceColorFormat(desc);
  }
  if (banjo::renut_gpu::DiagFormatsOn()) {
    static std::vector<uint64_t> seen;
    const uint32_t colour_format = (u32(desc.ColorInfo) >> 16) & 0xF;
    const uint64_t key = uint64_t(surface.depth) << 63 | uint64_t(surface.format_word & 0x3F) << 50 |
                         uint64_t(colour_format) << 46 | uint64_t(surface.format) << 32;
    if (seen.size() < 96 && std::find(seen.begin(), seen.end(), key) == seen.end()) {
      seen.push_back(key);
      RGPU_INFO("[formats] {} target {}x{}: guest format {} ({}), EDRAM colour format {}, host format {}",
                surface.depth ? "depth" : "colour", surface.width, surface.height, surface.format_word & 0x3F,
                GpuTextureFormatName(surface.format_word), surface.depth ? -1 : int(colour_format),
                int(surface.format));
    }
  }

  plume::RenderDevice *device = Video::Device();
  const plume::RenderMultisampling multisampling(surface.samples);
  if (surface.depth) {
    surface.texture = device->createTexture(plume::RenderTextureDesc::DepthTarget(
        host_width, host_height, surface.format, multisampling));
  } else {
    surface.texture = device->createTexture(plume::RenderTextureDesc::ColorTarget(
        host_width, host_height, surface.format, multisampling));
  }
  surface.layout = plume::RenderTextureLayout::UNKNOWN;
  surface.generation = g_next_generation++;
  if (!TextureCreated(surface.texture.get())) {
    surface.texture.reset();
    if (!ReportDeviceLost(device)) {
      RGPU_ERROR("Surface {:08X}: {}x{} {} target creation failed", surface.guest_va,
                 host_width, host_height, surface.depth ? "depth" : "color");
    }
    return false;
  }
  surface.texture->setName(surface.depth ? "renut depth surface" : "renut color surface");
  RGPU_DEBUG("Surface {:08X}: {}x{} (x{:.3g} scale) {} format {} x{} samples", surface.guest_va,
             surface.width, surface.height, surface.scale.Factor(), surface.depth ? "depth" : "color",
             u32(surface.format), u32(surface.samples));
  if (IsDeko3D() && !surface.depth && banjo::renut_gpu::Deko3DClearNewOn()) {
    if (plume::RenderCommandList *cmd = Video::CommandListLocked()) {
      HostSurface *self = &surface;
      if (plume::RenderFramebuffer *fb = GetFramebufferLocked(&self, 1, nullptr)) {
        TransitionSurfaceLocked(self, plume::RenderTextureLayout::COLOR_WRITE);
        cmd->setFramebuffer(fb);
        cmd->clearColor(0, plume::RenderColor(0.0f, 0.0f, 0.0f, 0.0f));
        ForgetBoundTargetsLocked();
      }
    }
  }
  return true;
}

#if defined(PLUME_DEKO3D)
RenderScale CodeForHeightLocked(int32_t height) {
  if (height == 720)
    return RenderScale{};
  if (height == 1080)
    return RenderScale{2};
  constexpr uint32_t kCodes[2] = {RenderScale::kHandheldCode, RenderScale::kDockedCode};
  for (int i = 0; i < 2; ++i) {
    if (g_code_height[i] == height) {
      g_code_used[i] = g_latches;
      return RenderScale{kCodes[i]};
    }
  }
  int pick;
  if (g_resolution_scale.code == kCodes[0])
    pick = 1;
  else if (g_resolution_scale.code == kCodes[1])
    pick = 0;
  else
    pick = g_code_used[0] <= g_code_used[1] ? 0 : 1;
  const uint32_t code = kCodes[pick];
  uint32_t retired = 0;
  for (auto &[key, surface] : g_targets) {
    if (surface && surface->texture && surface->scale.code == code) {
      RetireTarget(*surface);
      ++retired;
    }
  }
  const uint32_t g = std::gcd(uint32_t(height), 720u);
  RenderScale::SetRatio(code, uint32_t(height) / g, 720u / g);
  const int32_t old_height = g_code_height[pick];
  g_code_height[pick] = height;
  g_code_used[pick] = g_latches;
  g_internal_heights = pick == 0 ? (g_internal_heights & 0xFFFF0000u) | uint32_t(height)
                                 : (g_internal_heights & 0xFFFFu) | uint32_t(height) << 16;
  ++g_surface_epoch;
  RGPU_INFO("[renut] dynamic resolution: code {} now {} lines ({} targets of its {} lines made again at their next use)",
            code, height, retired, old_height);
  return RenderScale{code};
}
#endif

}

REXCVAR_DEFINE_BOOL(sasrt_memory_emergency, true, "SASRT/Graphics",
                    "When plume could not make a texture or a memory block, the next frame frees what it can at once "
                    "(other scales' targets unused for 4 frames, the governor's critical actions for its next three "
                    "looks, dynamic resolution a step down) instead of waiting for the governor's next look")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
std::atomic<bool> g_dynamic_emergency_step{false};
REXCVAR_DEFINE_INT32(sasrt_spare_stacks_idle_s, 60, "SASRT/Graphics",
                     "The guest thread stacks kept for the next threads (switch_thread_stack_pool) go back to the heap "
                     "once no guest thread has been made for this many seconds; 0 keeps them unless memory is low")
    .range(0, 3600)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(sasrt_retire_idle_targets_frames, 300, "SASRT/Graphics",
                     "Render targets of another scale than the 3D's and the HUD's not used for this many frames (300: "
                     "10 s at 30 fps) are released (made again if that scale comes back); 0 keeps them as before")
    .range(0, 100000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
uint64_t g_sasrt_frames = 1;

REXCVAR_DEFINE_BOOL(sasrt_retire_stale_sets, true, "SASRT/Graphics",
                    "Render targets of a scale that is neither the 3D's, the 3D's previous one, nor the HUD's go after "
                    "sasrt_retire_stale_frames unused (sasrt_retire_idle_targets_frames otherwise): at most two 3D sets")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(sasrt_retire_stale_frames, 8, "SASRT/Graphics",
                     "sasrt_retire_stale_sets: frames unused before a stale set's target goes (more than the frames in "
                     "flight)")
    .range(4, 100000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(sasrt_retire_current_idle_frames, 1800, "SASRT/Graphics",
                     "Render targets of the 3D's or the HUD's own scale unused for this many frames (1800: a minute at "
                     "30 fps) are released too (a menu's or a cutscene's targets during a race; made again at their "
                     "next use); 0 keeps them unless memory is low")
    .range(0, 1000000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_dynamic_keep_sets, true, "Renut",
                    "banjo_renut_dynamic_resolution: keep the render targets of the range's heights (scale codes 2, 4, "
                    "6) while memory is not low, as the 3D's own set is, instead of releasing a set 8 frames after the "
                    "height moves on (each return then made it again on the render thread). false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(sasrt_dynamic_docked_start_top, false, "SASRT/Graphics",
                    "banjo_renut_dynamic_resolution: a game started in docked mode begins at the docked range's top, not "
                    "its 720 end (the climb made a set of targets at each step and left the GPU region's free space in "
                    "pieces); a change of mode still starts at 720")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool DockedStartTop() {
  static const bool on = REXCVAR_GET(sasrt_dynamic_docked_start_top);
  return on;
}

void RetireIdleTargetsLocked(bool emergency = false) {
  static const int32_t set = REXCVAR_GET(sasrt_retire_idle_targets_frames);
  if (set <= 0 || (!emergency && g_sasrt_frames % 10 != 0))
    return;
  const int32_t idle = banjo::renut_gpu::MemoryLow() ? std::min(set, 60) : set;
  static const bool stale_sets = REXCVAR_GET(sasrt_retire_stale_sets);
  static const int32_t stale = REXCVAR_GET(sasrt_retire_stale_frames);
  static const int32_t current_idle = REXCVAR_GET(sasrt_retire_current_idle_frames);
  uint32_t count = 0;
  uint64_t bytes = 0, current_bytes = 0;
  const bool low = banjo::renut_gpu::MemoryLow();
  static const bool keep_drs = REXCVAR_GET(renut_dynamic_keep_sets);
  const bool drs_keep_on = keep_drs && !low && !emergency && g_dynamic_active.load(std::memory_order_relaxed) > 0;
  for (auto &[key, surface] : g_targets) {
    if (!surface || !surface->texture)
      continue;
    const uint64_t target_bytes = uint64_t(surface->scale.Size(surface->width)) * surface->scale.Size(surface->height) *
                                  plume::RenderFormatSize(surface->format) * surface->samples;
    if (surface->scale == g_resolution_scale)
      current_bytes += target_bytes;
    const bool current = surface->scale == g_resolution_scale || surface->scale == g_ui_scale;
    const uint32_t code = surface->scale.code;
    const bool drs_set = drs_keep_on && !current &&
                         (code == 2u || code == RenderScale::kHandheldCode || code == RenderScale::kDockedCode);
    if ((current || drs_set) && !low && current_idle <= 0)
      continue;
    int32_t limit = current ? (low ? std::max(idle, 900) : current_idle) : drs_set ? std::max(idle, current_idle) : idle;
    if (!current && !drs_set && stale_sets && (emergency || low || !(surface->scale == g_prev_resolution_scale)))
      limit = emergency ? 4 : stale;
    if (g_sasrt_frames - surface->sasrt_used_frame < uint64_t(limit))
      continue;
    if (surface.get() == g_ui.scene || surface.get() == g_ui_depth.scene)
      continue;
    bytes += target_bytes;
    RetireTarget(*surface);
    ++count;
  }
  g_current_set_mb.store(uint32_t(current_bytes >> 20), std::memory_order_relaxed);
  static uint32_t logged = 0;
  if (count && logged++ < 64)
    RGPU_INFO("[renut] {} idle render targets released (the 3D at {}x, the HUD at {}x; unused for {} frames, {} for a "
              "stale set{}): {:.1f} MB (sasrt_retire_idle_targets_frames, sasrt_retire_stale_sets)",
              count, g_resolution_scale.Factor(), g_ui_scale.Factor(), idle, emergency ? 4 : stale,
              emergency ? ", an emergency" : "", double(bytes) / 1048576.0);
}

RenderScale ResolutionScale() {
  return g_resolution_scale;
}

REXCVAR_DEFINE_BOOL(asura_renut_scale_without_composite_list, false, "Banjo/Renut",
                    "From asura-nx: with banjo_renut_smaa_after_ps empty, the render height applies to every frame "
                    "(menus included). false: such a game draws at the display scale, as before. Read at start")
    .lifecycle(::rex::cvar::Lifecycle::kInitOnly);

void LatchResolutionScaleLocked() {
  if (LatchGraphicsOptionsLocked()) [[unlikely]] {
    ++g_surface_epoch;
    ++g_texture_epoch;
  }
  banjo::renut_gpu::NoteConsoleMode(ConsoleDocked());
  if (const uint32_t level = banjo::renut_gpu::MsaaLevel(); level != g_msaa_latched) {
    if (g_msaa_latched != 0)
      RGPU_INFO("[renut] MSAA {}x from this frame (msaa_level, per mode with msaa_level_handheld / _docked; the MSAA targets made again)", level);
    g_msaa_latched = level;
    ++g_surface_epoch;
  }
  const std::string resolution = REXCVAR_GET(renut_resolution);
  RenderScale scale{resolution == "480p"    ? 1u
                    : resolution == "1080p" ? 2u
                    : resolution == "1440p" ? 3u
                    : resolution == "4K"    ? 4u
                                            : 0u};
  RenderScale ui = scale;
  if (IsDeko3D()) {
    const bool docked = ConsoleDocked();
    const int32_t display = docked ? banjo::renut_gpu::DisplayHeightDocked() : 720;
    const int32_t render =
        docked ? banjo::renut_gpu::RenderHeightDocked() : banjo::renut_gpu::RenderHeightHandheld();
    RenderScale display_scale, render_scale;
    if (!RenderScale::FromRatio(uint32_t(std::max(display, 1)), 720, display_scale) ||
        (display_scale.code != 0 && display_scale.code != 2)) {
      static bool logged = false;
      if (!logged) {
        logged = true;
        RGPU_WARN("banjo_renut_display_height_docked = {} is not 720 or 1080: 720", display);
      }
      display_scale = {};
    }
    static const struct Heights {
      int32_t handheld, docked;
      bool dynamic[2];
    } heights = [] {
      auto pick = [](int32_t want, const char *name) {
        const int32_t h = ::ScaleHeightForLines(want);
        if (::LinesForScaleHeight(h) != want)
          RGPU_INFO("banjo_renut_render_height_{} = {}: {} ({} from 360 to 1080)", name, want,
                    ::LinesForScaleHeight(h), ::Game3DHeight() == 720 ? "a multiple of 9" : "lines");
        return h;
      };
      int32_t hh = pick(banjo::renut_gpu::RenderHeightHandheld(), "handheld");
      int32_t dh = pick(banjo::renut_gpu::RenderHeightDocked(), "docked");
      bool dynamic[2] = {false, false};
      {
        for (int m = 0; m < 2; ++m) {
          const bool docked_mode = m == 1;
          const bool on_now = DynamicModeOn(docked_mode);
#if !defined(PLUME_DEKO3D)
          if (!on_now)
            continue;
#endif
          const int32_t low = pick(DynamicHeight(docked_mode, false),
                                   docked_mode ? "dynamic docked low" : "dynamic handheld low");
          const int32_t high = pick(DynamicHeight(docked_mode, true),
                                    docked_mode ? "dynamic docked high" : "dynamic handheld high");
#if defined(PLUME_DEKO3D)
          const bool needs_720 = false;
#else
          const bool needs_720 = true;
#endif
          if (low == high) {
            RGPU_INFO("[renut] dynamic resolution, {} mode: no range (low = high = {}): the fixed {} lines",
                      docked_mode ? "docked" : "handheld", ::LinesForScaleHeight(low),
                      ::LinesForScaleHeight(docked_mode ? dh : hh));
            continue;
          }
          if (low >= high || (needs_720 && low != 720 && high != 720)) {
            RGPU_WARN("[renut] dynamic resolution, {} mode: {} to {} lines is not a range with 720 at one end: the "
                      "fixed height", docked_mode ? "docked" : "handheld", low, high);
            continue;
          }
          if (on_now)
            (docked_mode ? dh : hh) = low == 720 ? high : low;
          dynamic[m] = true;
          int n = 0;
          g_dynamic_steps[m][n++] = low;
#if defined(PLUME_DEKO3D)
          const int between = DynamicSteps();
          const int32_t grid = DynamicStepLines(docked_mode);
          for (int i = 1; i <= between && n < kMaxDynamicSteps - 1; ++i) {
            const int32_t h = (low + (high - low) * i / (between + 1) + grid / 2) / grid * grid;
            if (h > g_dynamic_steps[m][n - 1] && h < high)
              g_dynamic_steps[m][n++] = h;
          }
#endif
          g_dynamic_steps[m][n++] = high;
          g_dynamic_count[m] = n;
          std::string list;
          for (int i = 0; i < n; ++i)
            list += fmt::format("{}{}", i ? " " : "", ::LinesForScaleHeight(g_dynamic_steps[m][i]));
          RGPU_INFO("[renut] dynamic resolution, {} mode: 3D at {} lines, by the GPU's time a frame against {} ms "
                    "({} now: banjo_renut_dynamic_resolution_{}){}",
                    docked_mode ? "docked" : "handheld", list, DynamicGpuMs(), on_now ? "on" : "off",
                    docked_mode ? "docked" : "handheld",
                    DynamicTestSeconds() > 0 ? fmt::format("; test: a step every {} s", DynamicTestSeconds())
                                             : std::string());
        }
      }
#if defined(PLUME_DEKO3D)
      auto set = [](uint32_t code, int32_t h) {
        const uint32_t g = std::gcd(uint32_t(h), 720u);
        RenderScale::SetRatio(code, uint32_t(h) / g, 720u / g);
      };
      set(RenderScale::kHandheldCode, hh);
      set(RenderScale::kDockedCode, dh);
      g_code_height[0] = hh;
      g_code_height[1] = dh;
#endif
      g_internal_heights = uint32_t(hh) | uint32_t(dh) << 16;
      RGPU_INFO("Internal heights: handheld {}x{}, docked {}x{}{}", RenderScale{RenderScale::kHandheldCode}.Size(1280),
                hh, RenderScale{RenderScale::kDockedCode}.Size(1280), dh,
                ::Game3DHeight() == 720
                    ? std::string()
                    : fmt::format(" (the game's {}-line 3D frame at {} lines handheld, {} docked)", ::Game3DHeight(),
                                  RenderScale{RenderScale::kHandheldCode}.Size(uint32_t(::Game3DHeight())),
                                  RenderScale{RenderScale::kDockedCode}.Size(uint32_t(::Game3DHeight()))));
      return Heights{hh, dh, {dynamic[0], dynamic[1]}};
    }();
    const int mode = docked ? 1 : 0;
#if defined(PLUME_DEKO3D)
    const bool mode_on = heights.dynamic[mode] && DynamicModeOn(docked);
#else
    const bool mode_on = heights.dynamic[mode];
#endif
    const int count = mode_on ? g_dynamic_count[mode] : 0;
    static bool dynamic_started = false;
    static bool was_on[2] = {false, false}, seen[2] = {false, false};
    const bool mode_changed = g_dynamic_docked.exchange(docked) != docked;
    const bool switched_on = mode_on && !was_on[mode];
    if (heights.dynamic[mode] && seen[mode] && mode_on != was_on[mode])
      RGPU_INFO("[renut] dynamic resolution, {} mode: {}", docked ? "docked" : "handheld",
                mode_on ? "on" : "off: the fixed resolution");
    seen[mode] = true;
    was_on[mode] = mode_on;
    g_dynamic_active.store(count, std::memory_order_relaxed);
    if ((mode_changed || !dynamic_started || switched_on) && count) {
      const bool first_start = !dynamic_started;
      dynamic_started = true;
      int start = 0;
      for (int i = 0; i < count; ++i)
        if (g_dynamic_steps[mode][i] <= 720)
          start = i;
      if (first_start && docked && DockedStartTop())
        start = count - 1;
      g_dynamic_step = start;
    }
    ++g_latches;
#if defined(PLUME_DEKO3D)
    const int32_t configured = docked ? ::ScaleHeightForLines(banjo::renut_gpu::RenderHeightDocked())
                                      : ::ScaleHeightForLines(banjo::renut_gpu::RenderHeightHandheld());
#else
    const int32_t configured = docked ? heights.docked : heights.handheld;
#endif
    const int32_t chosen = count ? g_dynamic_steps[mode][std::clamp(g_dynamic_step.load(), 0, count - 1)] : configured;
#if defined(PLUME_DEKO3D)
    render_scale = CodeForHeightLocked(chosen);
#else
    render_scale = chosen == 720    ? RenderScale{}
                   : chosen == 1080 ? RenderScale{2}
                                    : RenderScale{docked ? RenderScale::kDockedCode : RenderScale::kHandheldCode};
#endif
    (void)render;
    g_frames_without_composite = g_composite_seen ? 0 : std::min(g_frames_without_composite + 1, kMenuFrames);
    g_composite_seen = false;
    ui = display_scale;
    static const bool without_list = REXCVAR_GET(asura_renut_scale_without_composite_list) &&
                                     banjo::renut_gpu::SmaaAfterPsList().empty();
    scale = (without_list || g_frames_without_composite < kMenuFrames) ? render_scale : display_scale;
#if defined(PLUME_DEKO3D)
    static int32_t last_display = 0;
    if (last_display != display) {
      last_display = display;
      plume::Deko3DSetSwapChainSize(display == 1080 ? 1920u : 1280u, display == 1080 ? 1080u : 720u);
      RGPU_INFO("[renut] {} mode: the swapchain at {}", docked ? "docked" : "handheld",
                display == 1080 ? "1920x1080" : "1280x720");
    }
#endif
  }
  for (UiTarget *u : {&g_ui, &g_ui_depth}) {
    if (u->redirect) {
      u->redirect = false;
      ++g_surface_epoch;
    }
  }
  if (ui != g_ui_scale) {
    g_ui_scale = ui;
    ++g_surface_epoch;
    RGPU_INFO("HUD resolution {}x{} ({:.3g}x)", ui.Size(GuestScreenWidth()), ui.Size(720), ui.Factor());
  }
  if (!g_resolution_latched || scale != g_resolution_scale) {
    RGPU_INFO("Render resolution {}x{} ({:.3g}x){}", scale.Size(GuestScreenWidth()), scale.Size(720), scale.Factor(),
              ::Game3DHeight() == 720 ? std::string()
                                      : fmt::format("; the game's {}-line 3D frame at {} lines", ::Game3DHeight(),
                                                    scale.Size(uint32_t(::Game3DHeight()))));
    if (g_resolution_latched)
      g_prev_resolution_scale = g_resolution_scale;
    g_resolution_scale = scale;
    ++g_surface_epoch;
    g_resolution_latched = true;
  }
  ++g_sasrt_frames;
#if defined(PLUME_DEKO3D)
  static const bool emergencies = REXCVAR_GET(sasrt_memory_emergency);
  const bool emergency = plume::Deko3DTakeMemoryEmergency() && emergencies;
  if (emergency) {
    banjo::renut_gpu::g_memory_emergency_looks.store(3, std::memory_order_relaxed);
    g_dynamic_emergency_step.store(true, std::memory_order_relaxed);
    RetireIdleTargetsLocked(true);
    static uint32_t emergency_logged = 0;
    if (emergency_logged++ < 32)
      RGPU_INFO("[renut] memory emergency (a texture or a memory block could not be made): sets of other scales unused "
                "for 4 frames released, dynamic resolution a step down, the governor's critical actions now "
                "(sasrt_memory_emergency)");
  }
  if (emergency || g_sasrt_frames % 10 == 1) {
    plume::Deko3DGpuRegionInfo region{};
    plume::Deko3DGpuRegionFigures(region);
    const uint64_t heap = plume::Deko3DHeapRoomBytes();
    uint64_t room = heap + (region.on ? uint64_t(region.freeBytes) : 0);
    {
      plume::Deko3DTargetCacheInfo cache;
      plume::Deko3DTargetCacheFigures(cache);
      room += cache.bytes;
    }
    if ((heap >> 20) < 48)
      room = std::min(room, heap);
    const uint32_t mb = uint32_t(std::min<uint64_t>(room >> 20, 0xFFFFFFF0ull));
    const bool cpu_watch = banjo::renut_gpu::CpuGovernorOn();
    const uint64_t cpu_room = heap + (region.on ? uint64_t(region.freeBottom) : 0);
    const uint32_t cpu_mb = cpu_watch ? uint32_t(std::min<uint64_t>(cpu_room >> 20, 0xFFFFFFF0ull)) : UINT32_MAX;
    const bool was_low = banjo::renut_gpu::MemoryLow(), was_critical = banjo::renut_gpu::MemoryCritical();
    banjo::renut_gpu::g_heap_free_mb.store(mb, std::memory_order_relaxed);
    banjo::renut_gpu::g_cpu_free_mb.store(cpu_mb, std::memory_order_relaxed);
    const bool low = banjo::renut_gpu::MemoryLow(), critical = banjo::renut_gpu::MemoryCritical();
    if (!emergency && banjo::renut_gpu::g_memory_emergency_looks.load(std::memory_order_relaxed))
      banjo::renut_gpu::g_memory_emergency_looks.fetch_sub(1, std::memory_order_relaxed);
    const uint64_t give_back_under =
        std::max<uint64_t>(192, cpu_watch ? uint64_t(banjo::renut_gpu::CpuLowMarkMb()) : 0);
    if ((heap >> 20) < give_back_under) {
      const uint64_t given = plume::Deko3DRegionGiveBack();
      static uint32_t given_logged = 0;
      if (given && given_logged++ < 32)
        RGPU_INFO("[renut] heap {} MB free: {} MB of the GPU region's free bottom given back to it "
                  "(sasrt_memory_governor)", heap >> 20, given >> 20);
    }
    if (low) {
      const uint64_t dropped = rex::filesystem::TrimRangeCache(0);
      static uint32_t dropped_logged = 0;
      if (dropped && dropped_logged++ < 32)
        RGPU_INFO("[renut] {} MB free: the I/O range cache's {} MB dropped (sasrt_memory_governor)", mb,
                  dropped >> 20);
      const uint64_t freed = plume::Deko3DReleaseEmptyImageChunks();
      static uint32_t freed_logged = 0;
      if (freed && freed_logged++ < 32)
        RGPU_INFO("[renut] {} MB free: {} MB of empty image chunks given back (sasrt_memory_governor)", mb,
                  freed >> 20);
#if defined(__SWITCH__)
      const size_t stacks = RexSwitchReleaseSpareStacks();
      static uint32_t stacks_logged = 0;
      if (stacks && stacks_logged++ < 32)
        RGPU_INFO("[renut] {} MB free: {} MB of kept thread stacks given back to the heap (sasrt_memory_governor)", mb,
                  stacks >> 20);
#endif
    }
    if (banjo::renut_gpu::XmaCacheGovernorOn()) {
      static uint32_t xma_percent = 100;
      const bool plenty = mb >= 2 * banjo::renut_gpu::MemoryLowMarkMb() &&
                          (!cpu_watch || cpu_mb >= 2 * banjo::renut_gpu::CpuLowMarkMb());
      const uint32_t want = critical ? 25u : low ? std::min(xma_percent, 50u) : plenty ? 100u : xma_percent;
      if (want != xma_percent) {
        const uint64_t freed = rex::audio::LimitXmaFrameCache(want);
        static uint32_t xma_logged = 0;
        if (xma_logged++ < 32)
          RGPU_INFO("[renut] {} MB free, the CPU side {} MB: the XMA frame cache held at {} % of "
                    "banjo_xma_frame_cache_mb ({} MB given back; sasrt_memory_governor)",
                    mb, cpu_room >> 20, want, freed >> 20);
        xma_percent = want;
      }
    }
#if defined(__SWITCH__)
    {
      static const int32_t idle_s = REXCVAR_GET(sasrt_spare_stacks_idle_s);
      static uint64_t last_taken = UINT64_MAX;
      static std::chrono::steady_clock::time_point since = std::chrono::steady_clock::now();
      const uint64_t taken = RexSwitchStacksTaken();
      const auto now = std::chrono::steady_clock::now();
      if (taken != last_taken) {
        last_taken = taken;
        since = now;
      } else if (idle_s > 0 && now - since >= std::chrono::seconds(idle_s)) {
        since = now;
        const size_t given = RexSwitchReleaseSpareStacks();
        static uint32_t idle_logged = 0;
        if (given && idle_logged++ < 16)
          RGPU_INFO("[renut] no guest thread made for {} s: {} MB of kept thread stacks given back to the heap "
                    "(sasrt_spare_stacks_idle_s)", idle_s, given >> 20);
      }
    }
#endif
    static uint32_t logged = 0;
    if ((low != was_low || critical != was_critical) && logged++ < 64)
      RGPU_INFO("[renut] {} MB free (heap and GPU region), the CPU side {} MB (heap {} MB, the region's free bottom {} "
                "MB): {} (sasrt_memory_governor)", mb, cpu_room >> 20, heap >> 20,
                region.on ? uint64_t(region.freeBottom) >> 20 : 0,
                critical ? "critical: dynamic resolution steps down, the stream cache at 48 MB"
                : low    ? "low: no dynamic resolution step up, the stream cache at 96 MB, idle targets after 60 frames"
                         : "enough again");
  }
#endif
  RetireIdleTargetsLocked();
}

REXCVAR_DEFINE_BOOL(sasrt_dynamic_cpu_aware, true, "Nuts&Bolts/Graphics",
                    "banjo_renut_dynamic_resolution's budget (banjo_renut_dynamic_gpu_ms) raised to the CPU side's time a "
                    "frame when that is longer (the render thread's busy time or the game thread's, the larger: moving "
                    "averages): a frame the CPU holds is not made faster by fewer pixels, so the height steps down only "
                    "when the GPU's time is above both, and up while the next step is predicted under 85 % of the larger "
                    "(from sasrt-nx). Off: the budget alone, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_DOUBLE(sasrt_dynamic_up_room_ms, 1.0, "Nuts&Bolts/Graphics",
                      "banjo_renut_dynamic_resolution: step up when the next height's predicted GPU time a frame has "
                      "been this many ms under the budget for banjo_renut_dynamic_up_s (0: under 85 % of the budget; "
                      "from sasrt-nx)");

REXCVAR_DEFINE_BOOL(sasrt_dynamic_up_one_step, true, "Nuts&Bolts/Graphics",
                    "banjo_renut_dynamic_resolution: a step up goes one step (when the next has the room), not to the "
                    "highest step with room: fewer changes of a settable code's height (each makes its targets again; "
                    "from sasrt-nx)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(renut_dynamic_game_frames_only, true, "Renut",
                    "banjo_renut_dynamic_resolution averages only the GPU frames that carry a new game frame (a "
                    "D3DDevice_Swap since the last): while the game stalls, the renderer's repeated presents (~1 ms of "
                    "GPU each) took the average down and the height to the range's top, where the GPU then cost 41-43 ms "
                    "a frame for seconds after the stall (Theft4-NX's console). false: every GPU frame, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(renut_dynamic_cpu_side, -1, "Renut",
                     "banjo_renut_dynamic_resolution's CPU side: -1 sasrt_dynamic_cpu_aware's (the larger of the render "
                     "thread's busy time and the game thread's frame less its fence waits), 0 none (the GPU budget "
                     "alone), 1 the render thread's busy time only (a game whose own thread waits on its workers)")
    .range(-1, 1);
REXCVAR_DEFINE_BOOL(sasrt_dynamic_up_memory, true, "SASRT/Graphics",
                    "banjo_renut_dynamic_resolution: a step up only when the heap and the GPU region have its set of "
                    "targets free above sasrt_memory_low_mb (the 3D's set now times the pixel ratio)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_DOUBLE(banjo_renut_dynamic_down_s, 5.0, "Nuts&Bolts/Graphics",
                      "banjo_renut_dynamic_resolution: seconds since the last change before a frame time over the "
                      "budget takes the height down (0.5 to 60)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_dynamic_down_to_room, false, "Nuts&Bolts/Graphics",
                    "banjo_renut_dynamic_resolution: a step down goes to the highest height predicted under the step-up "
                    "limit (the budget less sasrt_dynamic_up_room_ms), not under the budget itself: one step down "
                    "instead of two, and no step straight back up")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_DOUBLE(banjo_renut_dynamic_average_weight, 0.06, "Nuts&Bolts/Graphics",
                      "banjo_renut_dynamic_resolution: the weight of each frame's GPU time in the moving average the "
                      "height is chosen by (0.01 to 0.5; 0.06 follows a change of scene in about half a second at 30 "
                      "fps, 0.15 in about a fifth)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_dynamic_restart, true, "Renut",
                    "banjo_renut_dynamic_resolution: the moving average and the hold start again when dynamic "
                    "resolution comes back on and at a change of mode. false: they carry on from before, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

void NoteGpuFrameForDynamicResolution(double gpu_ms) {
  const int mode = g_dynamic_docked ? 1 : 0;
  const int count = g_dynamic_active.load(std::memory_order_relaxed);
  static const bool restart = REXCVAR_GET(renut_dynamic_restart);
  static bool was_active = false;
  if (count < 2) {
    was_active = false;
    return;
  }
  if (!std::isfinite(gpu_ms) || gpu_ms <= 0.0)
    return;
  static const bool game_frames_only = REXCVAR_GET(renut_dynamic_game_frames_only);
  if (game_frames_only) {
    static uint64_t last_game_frames = 0;
    const uint64_t game_frames = frame_stats::GameFrames();
    if (game_frames != 0 && game_frames == last_game_frames)
      return;
    last_game_frames = game_frames;
  }
  const double up_seconds = DynamicUpSeconds();
  static double average = 0.0;
  static std::chrono::steady_clock::time_point last_change = std::chrono::steady_clock::now();
  static std::chrono::steady_clock::time_point fits_since = last_change;
  static int last_mode = mode;
  static const double weight = std::clamp(double(REXCVAR_GET(banjo_renut_dynamic_average_weight)), 0.01, 0.5);
  const auto now = std::chrono::steady_clock::now();
  const bool reset = restart && (!was_active || mode != last_mode);
  was_active = true;
  if (mode != last_mode || reset) {
    last_mode = mode;
    fits_since = now;
    if (reset)
      last_change = now;
  }
  average = average > 0.0 && !reset ? average * (1.0 - weight) + gpu_ms * weight : gpu_ms;
  const double since = std::chrono::duration<double>(now - last_change).count();
  const int step = std::clamp(g_dynamic_step.load(), 0, count - 1);
  const int32_t *heights = g_dynamic_steps[mode];
  const double current = double(heights[step]);
  double budget = DynamicGpuMs();
  static const bool cpu_aware = REXCVAR_GET(sasrt_dynamic_cpu_aware);
  const int32_t cpu_mode = REXCVAR_GET(renut_dynamic_cpu_side);
  if (cpu_mode == 1 || (cpu_mode < 0 && cpu_aware)) {
    static double cpu_average = 0.0;
    if (reset)
      cpu_average = 0.0;
    const frame_stats::Snapshot fs = frame_stats::Get();
    const double render_side = fs.render_thread_known ? fs.render_thread_ms : 0.0;
    const double cpu_side = cpu_mode == 1 ? render_side : std::max(render_side, fs.cpu_ms);
    if (cpu_side > 0.0)
      cpu_average = cpu_average > 0.0 ? cpu_average * 0.94 + cpu_side * 0.06 : cpu_side;
    budget = std::max(budget, cpu_average);
  }
  static const double up_room = REXCVAR_GET(sasrt_dynamic_up_room_ms);
  const double up_limit = up_room > 0.0 ? budget - up_room : budget * 0.85;
  const auto predicted = [&](int s) {
    const double r = double(heights[s]) / current;
    return average * r * r;
  };
  int next = step;
  static const double down_s = std::clamp(double(REXCVAR_GET(banjo_renut_dynamic_down_s)), 0.5, 60.0);
  const int32_t test = DynamicTestSeconds();
  if (test > 0) {
    static int direction = -1;
    if (since >= double(test)) {
      if (step + direction < 0 || step + direction >= count)
        direction = -direction;
      next = step + direction;
    }
  } else if (step > 0 && banjo::renut_gpu::MemoryCritical() &&
             (since >= 2.0 || g_dynamic_emergency_step.exchange(false, std::memory_order_relaxed))) {
    next = step - 1;
  } else if (step > 0 && since >= down_s && average > budget) {
    static const bool down_to_room = REXCVAR_GET(banjo_renut_dynamic_down_to_room);
    const double down_limit = down_to_room && up_limit > 0.0 ? up_limit : budget;
    next = 0;
    for (int s = step - 1; s >= 0; --s) {
      if (predicted(s) <= down_limit) {
        next = s;
        break;
      }
    }
  } else if (step + 1 < count) {
    static const bool up_memory = REXCVAR_GET(sasrt_dynamic_up_memory);
    bool memory_ok = true;
    if (up_memory) {
      const uint32_t free_mb = banjo::renut_gpu::g_heap_free_mb.load(std::memory_order_relaxed);
      const double r = double(heights[step + 1]) / current;
      const double need_mb = double(g_current_set_mb.load(std::memory_order_relaxed)) * r * r;
      memory_ok = free_mb == UINT32_MAX || double(free_mb) >= double(banjo::renut_gpu::MemoryLowMarkMb()) + need_mb;
      static uint32_t held_logged = 0;
      if (!memory_ok && predicted(step + 1) <= up_limit && held_logged++ < 16)
        RGPU_INFO("[renut] dynamic resolution: {} lines held back: {} MB free, the next set ~{:.0f} MB and the low mark "
                  "{} MB (sasrt_dynamic_up_memory)", heights[step + 1], free_mb, need_mb,
                  banjo::renut_gpu::MemoryLowMarkMb());
    }
    if (predicted(step + 1) > up_limit || banjo::renut_gpu::MemoryLow() || !memory_ok)
      fits_since = now;
    if (since >= up_seconds && std::chrono::duration<double>(now - fits_since).count() >= up_seconds) {
      next = step + 1;
      static const bool one_step = REXCVAR_GET(sasrt_dynamic_up_one_step);
      while (!one_step && next + 1 < count && predicted(next + 1) <= up_limit)
        ++next;
    }
  }
  if (next == step)
    return;
  const double was = average;
  average = predicted(next);
  g_dynamic_step = next;
  last_change = now;
  fits_since = now;
  RGPU_INFO("[renut] dynamic resolution: 3D at {} lines (the GPU's time a frame {:.1f} ms on average at {}; "
            "banjo_renut_dynamic_gpu_ms {}, the budget {:.1f} ms with the CPU side's time: sasrt_dynamic_cpu_aware)",
            heights[next], was, heights[step], DynamicGpuMs(), budget);
}

void SetTilingExtentLocked(uint32_t width, uint32_t height) {
  if (g_tiling_width != width || g_tiling_height != height)
    ++g_surface_epoch;
  g_tiling_width = width;
  g_tiling_height = height;
}

void DropTarget(uint64_t key) {
  if (auto it = g_targets.find(key); it != g_targets.end()) {
    RetireTarget(*it->second);
    g_targets.erase(it);
  }
}

constexpr int64_t kUnusedTargetMs = 250;
int64_t TargetNowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
void SweepUnusedTargets() {
  if (g_unused_targets.empty())
    return;
  const int64_t now = TargetNowMs();
  for (auto it = g_unused_targets.begin(); it != g_unused_targets.end();) {
    if (now - it->second > kUnusedTargetMs) {
      DropTarget(it->first);
      it = g_unused_targets.erase(it);
    } else {
      ++it;
    }
  }
  const size_t kept_max = size_t(std::max(1, int(REXCVAR_GET(banjo_renut_kept_targets))));
  while (g_unused_targets.size() > kept_max) {
    auto oldest = std::min_element(g_unused_targets.begin(), g_unused_targets.end(),
                                   [](const auto &a, const auto &b) { return a.second < b.second; });
    DropTarget(oldest->first);
    g_unused_targets.erase(oldest);
  }
}

void UseTarget(uint64_t key) {
  if (++g_target_users[key] == 1 && !g_unused_targets.empty())
    g_unused_targets.erase(key);
}

void UnuseTarget(uint64_t key) {
  auto users = g_target_users.find(key);
  if (users == g_target_users.end() || --users->second)
    return;
  g_target_users.erase(users);
  ++g_surface_epoch;
  ++g_sasrt_table_epoch;
  static const bool keep = REXCVAR_GET(banjo_renut_keep_unused_targets);
  if (keep && g_targets.count(key)) {
    g_unused_targets[key] = TargetNowMs();
    SweepUnusedTargets();
    return;
  }
  DropTarget(key);
}

void SweepUnusedTargetsLocked() { SweepUnusedTargets(); }

HostSurface *FindHostSurfaceLocked(u32 surface_va) {
  auto key = g_surface_keys.find(surface_va);
  if (key == g_surface_keys.end())
    return nullptr;
  auto it = g_targets.find(key->second);
  if (it != g_targets.end() && it->second)
    it->second->sasrt_used_frame = g_sasrt_frames;
  return it != g_targets.end() ? it->second.get() : nullptr;
}

void ColorAliasesLocked(const HostSurface *surface, std::vector<HostSurface *> &out) {
  out.clear();
  if (!surface || surface->depth)
    return;
  const bool memo = sasrt::gpu_round::On(sasrt::gpu_round::kRt2ColorAliasMemo);
  if (memo && surface->sasrt_alias_epoch == g_sasrt_table_epoch) {
    out = surface->sasrt_aliases;
    sasrt::gpu_round::Count(sasrt::gpu_round::kRt2ColorAliasMemo);
    return;
  }
  struct Keep {
    const HostSurface *surface;
    std::vector<HostSurface *> &out;
    bool on;
    ~Keep() {
      if (on) {
        surface->sasrt_aliases = out;
        surface->sasrt_alias_epoch = g_sasrt_table_epoch;
        sasrt::gpu_round::Count(sasrt::gpu_round::kRt2ColorAliasMemo, 1, 1);
      }
    }
  } keep{surface, out, memo};
  constexpr uint64_t kViewMask = 0xFFFFFFFFull;
  uint64_t own = 0;
  bool found = false;
  for (const auto &[key, target] : g_targets) {
    if (target.get() == surface) {
      own = key;
      found = true;
      break;
    }
  }
  if (!found)
    return;
  for (const auto &[key, target] : g_targets) {
    if (target && target.get() != surface && target->texture && !target->depth &&
        (key & kViewMask) == (own & kViewMask))
      out.push_back(target.get());
  }
}

void DepthColorAliasesLocked(const HostSurface *depth, std::vector<HostSurface *> &out) {
  out.clear();
  if (!depth || !depth->depth)
    return;
  uint64_t own = 0;
  bool found = false;
  for (const auto &[key, target] : g_targets) {
    if (target.get() == depth) {
      own = key;
      found = true;
      break;
    }
  }
  if (!found)
    return;
  constexpr uint64_t kBaseAndPitch = 0x3FFFFFFull;
  for (const auto &[key, target] : g_targets) {
    HostSurface *c = target.get();
    if (!c || c->depth || !c->texture || (key & kBaseAndPitch) != (own & kBaseAndPitch) ||
        ((key >> 26) & 3) != ((own >> 26) & 3) || c->samples != depth->samples ||
        c->scale != depth->scale)
      continue;
    const u32 cf = (u32(c->color_info_word) >> 16) & 0xF;
    if (cf == 0 || cf == 1 || cf == 2 || cf == 3 || cf == 10 || cf == 12)
      out.push_back(c);
  }
}

struct EdramSpan {
  u32 base = 0, columns = 0, rows = 0, samples_x = 1, samples_y = 1, tile_samples_x = 80;
  u32 count() const { return columns * rows; }
};
EdramSpan EdramSpanOf(const HostSurface *s) {
  EdramSpan e;
  const u32 info = s->info_word, msaa = (info >> 16) & 3;
  e.samples_x = msaa >= 2 ? 2 : 1;
  e.samples_y = msaa >= 1 ? 2 : 1;
  const u32 format = (u32(s->color_info_word) >> 16) & 0xF;
  e.tile_samples_x = (format == 5 || format == 7 || format == 15) ? 40 : 80;
  e.base = u32(s->color_info_word) & 0xFFF;
  e.columns = ((info & 0x3FFF) * e.samples_x + e.tile_samples_x - 1) / e.tile_samples_x;
  e.rows = (s->height * e.samples_y + 15) / 16;
  return e;
}
bool EdramSpansIntersect(const EdramSpan &a, const EdramSpan &b) {
  return a.count() && b.count() && (((b.base - a.base) & 2047u) < a.count() || ((a.base - b.base) & 2047u) < b.count());
}

void ColorEdramWipedLocked(const HostSurface *surface, const plume::RenderRect &rect, std::vector<HostSurface *> &out) {
  out.clear();
  if (!surface || surface->depth)
    return;
  uint64_t own = 0;
  bool found = false;
  for (const auto &[key, target] : g_targets) {
    if (target.get() == surface) {
      own = key;
      found = true;
      break;
    }
  }
  if (!found)
    return;
  if (banjo::renut_gpu::WipeOverwrittenOn()) {
    const EdramSpan c = EdramSpanOf(surface);
    if (!c.columns)
      return;
    const u32 left = u32(std::max(rect.left, 0)) * c.samples_x, right = u32(std::max(rect.right, 0)) * c.samples_x;
    const u32 top = u32(std::max(rect.top, 0)) * c.samples_y, bottom = u32(std::max(rect.bottom, 0)) * c.samples_y;
    const u32 c0 = (left + c.tile_samples_x - 1) / c.tile_samples_x, c1 = std::min(right / c.tile_samples_x, c.columns);
    const u32 r0 = (top + 15) / 16, r1 = std::min(bottom / 16, c.rows);
    if (c1 <= c0 || r1 <= r0)
      return;
    const auto filled = [&](u32 tile) {
      const u32 offset = (tile - c.base) & 2047u;
      const u32 row = offset / c.columns, column = offset % c.columns;
      return row >= r0 && row < r1 && column >= c0 && column < c1;
    };
    constexpr uint64_t kOwnViewMask = 0xFFFFFFFFull;
    for (const auto &[key, target] : g_targets) {
      if (!target || target.get() == surface || !target->texture || target->depth ||
          (key & kOwnViewMask) == (own & kOwnViewMask))
        continue;
      const EdramSpan t = EdramSpanOf(target.get());
      if (!t.count() || !EdramSpansIntersect(c, t))
        continue;
      bool all = true;
      for (u32 i = 0; i < t.count() && all; ++i)
        all = filled((t.base + i) & 2047u);
      if (all)
        out.push_back(target.get());
    }
    return;
  }
  const auto tile_columns = [](int32_t width, uint64_t key) {
    return uint32_t(width) * (((key >> 26) & 3) >= 2 ? 2u : 1u) / 80u;
  };
  const auto tile_rows = [](int32_t height, uint64_t key) {
    return uint32_t(height) * (((key >> 26) & 3) >= 1 ? 2u : 1u) / 16u;
  };
  const uint32_t cleared = tile_columns(rect.right - rect.left, own) * tile_rows(rect.bottom - rect.top, own);
  constexpr uint64_t kViewMask = 0xFFFFFFFFull;
  for (const auto &[key, target] : g_targets) {
    if (!target || target.get() == surface || !target->texture || target->depth || (key & 0xFFF) != (own & 0xFFF) ||
        (key & kViewMask) == (own & kViewMask))
      continue;
    const uint32_t columns = (uint32_t(target->width) * (((key >> 26) & 3) >= 2 ? 2u : 1u) + 79u) / 80u;
    const uint32_t rows = (uint32_t(target->height) * (((key >> 26) & 3) >= 1 ? 2u : 1u) + 15u) / 16u;
    if (columns * rows <= cleared)
      out.push_back(target.get());
  }
}

HostSurface *GetHostSurfaceSlow(u32 surface_va, const d3d::SurfaceDesc *desc);

std::mutex g_stack_headers_mutex;
std::unordered_map<u32, d3d::SurfaceDesc> g_stack_headers;
inline bool StackVa(u32 va) { return va >= 0x70000000u && va < 0x80000000u; }

RENUT_SWITCH_HOT(AllSurfaceHeadersOn, ::banjo::renut_gpu::kDsAllSurfaceHeaders)
bool AllSurfaceHeadersOn_slow_() {
  static const bool on = REXCVAR_GET(banjo_renut_all_surface_headers);
  return ::banjo::renut_gpu::DrawSwitchFill(::banjo::renut_gpu::kDsAllSurfaceHeaders, on);
}
inline bool CapturedHeaderVa(u32 va) { return AllSurfaceHeadersOn() || StackVa(va); }

bool OverlapWrittenSinceLocked(const HostSurface *surface, uint64_t seq) {
  if (!surface || surface->depth)
    return false;
  bool found = false;
  for (const auto &[key, target] : g_targets) {
    (void)key;
    if (target.get() == surface) {
      found = true;
      break;
    }
  }
  if (!found)
    return false;
  const EdramSpan mine = EdramSpanOf(surface);
  for (const auto &[key, target] : g_targets) {
    (void)key;
    if (target && target.get() != surface && target->texture && !target->depth && target->write_seq > seq &&
        EdramSpansIntersect(mine, EdramSpanOf(target.get())))
      return true;
  }
  return false;
}

bool EdramInheritSpanLocked(const HostSurface *surface, u32 &bits, u32 &rows) {
  if (!surface || surface->depth)
    return false;
  const EdramSpan e = EdramSpanOf(surface);
  if (!e.count() || e.count() > 2048 || e.columns > 0xFFF)
    return false;
  bits = (e.base & 0xFFFu) | (e.columns << 12) | ((e.samples_x == 2 ? 1u : 0u) << 24) |
         ((e.samples_y == 2 ? 1u : 0u) << 25) | ((e.tile_samples_x == 40 ? 1u : 0u) << 26);
  rows = e.rows;
  return true;
}

void EdramInheritSourcesLocked(const HostSurface *target, std::vector<HostSurface *> &out, u32 &skipped) {
  out.clear();
  skipped = 0;
  if (!target || target->depth || !target->texture)
    return;
  const EdramSpan mine = EdramSpanOf(target);
  if (!mine.count() || mine.count() > 2048)
    return;
  const u32 format = (u32(target->color_info_word) >> 16) & 0xF;
  for (const auto &[key, other] : g_targets) {
    (void)key;
    if (!other || other.get() == target || !other->texture || other->depth || other->write_seq <= target->write_seq)
      continue;
    const EdramSpan theirs = EdramSpanOf(other.get());
    if (!EdramSpansIntersect(mine, theirs))
      continue;
    if (theirs.count() > 2048) {
      ++skipped;
      continue;
    }
    if (((u32(other->color_info_word) >> 16) & 0xF) != format || theirs.tile_samples_x != mine.tile_samples_x ||
        other->scale.code != 0 || target->scale.code != 0) {
      ++skipped;
      continue;
    }
    out.push_back(other.get());
  }
  std::sort(out.begin(), out.end(), [](const HostSurface *a, const HostSurface *b) { return a->write_seq > b->write_seq; });
  static std::vector<uint8_t> covered;
  covered.assign(mine.count(), 0);
  size_t kept = 0;
  for (HostSurface *source : out) {
    const EdramSpan theirs = EdramSpanOf(source);
    bool adds = false;
    for (u32 j = 0; j < mine.count(); ++j) {
      if (covered[j] || ((((mine.base + j) & 2047u) - theirs.base) & 2047u) >= theirs.count())
        continue;
      covered[j] = 1;
      adds = true;
    }
    if (adds)
      out[kept++] = source;
  }
  out.resize(kept);
  std::reverse(out.begin(), out.end());
}

HostSurface *SampleGridAliasLocked(const HostSurface *s) {
  if (!s || s->depth)
    return nullptr;
  u32 across = 0;
  const plume::RenderSampleCounts guest = SampleCount(s->info_word);
  if (guest == plume::RenderSampleCount::COUNT_4)
    across = 2;
  else if (guest == plume::RenderSampleCount::COUNT_2)
    across = 1;
  else
    return nullptr;
  const u32 pitch = u32(s->info_word) & 0x3FFF;
  if (!pitch || pitch * across > 0x3FFF)
    return nullptr;
  const uint64_t key = uint64_t(u32(s->color_info_word) & 0xFFF) | uint64_t(pitch * across) << 12 |
                       uint64_t(s->scale.code & 7) << 29 | uint64_t(u32(s->format)) << 32;
  const auto it = g_targets.find(key);
  if (it == g_targets.end() || !it->second || !it->second->texture ||
      it->second->samples != plume::RenderSampleCount::COUNT_1)
    return nullptr;
  return it->second.get();
}

const StackHeaderSet *g_replay_stack_headers = nullptr;

int g_stack_header_mode = 0;
[[gnu::noinline, gnu::cold]] int LatchStackHeaderMode() {
  const bool on = REXCVAR_GET(blur_renut_stack_surface_headers);
  g_stack_header_mode = !on ? 1 : AllSurfaceHeadersOn() ? 3 : 2;
  return g_stack_header_mode;
}

int StackHeaderModeNow() { return g_stack_header_mode ? g_stack_header_mode : LatchStackHeaderMode(); }

void CaptureStackHeaders(const u8 *device, StackHeaderSet &out) {
  out.count = 0;
  if (::ssasr::host50::On(17) && device) {
    const int mode = g_stack_header_mode ? g_stack_header_mode : LatchStackHeaderMode();
    if (mode == 1 || banjo::renut_gpu::g_ab_off_plain == 215)
      return;
    if (mode == 2) {
      u32 w[5];
      std::memcpy(w, device + d3d::kDeviceOffsetRenderTargets, 16);
      std::memcpy(w + 4, device + d3d::kDeviceOffsetDepthStencil, 4);
      bool any = false;
      for (const u32 v : w)
        any |= StackVa(__builtin_bswap32(v));
      if (::ssasr::host50::CensusOn()) [[unlikely]] {
        ::ssasr::host50::Add(::ssasr::host50::kStackChecks);
        if (any)
          ::ssasr::host50::Add(::ssasr::host50::kStackSurfaces);
      }
      if (!any)
        return;
    }
  }
  if (!device || !banjo::renut_gpu::StackSurfaceHeadersOn())
    return;
  const auto be = [device](u32 off) {
    return u32(device[off]) << 24 | u32(device[off + 1]) << 16 | u32(device[off + 2]) << 8 | u32(device[off + 3]);
  };
  const u32 vas[5] = {be(d3d::kDeviceOffsetRenderTargets), be(d3d::kDeviceOffsetRenderTargets + 4),
                      be(d3d::kDeviceOffsetRenderTargets + 8), be(d3d::kDeviceOffsetRenderTargets + 12),
                      be(d3d::kDeviceOffsetDepthStencil)};
  for (const u32 va : vas) {
    if (!va || !CapturedHeaderVa(va) || out.count >= 5)
      continue;
    if (AllSurfaceHeadersOn()) {
      std::lock_guard lock(g_stack_headers_mutex);
      if (const auto it = g_stack_headers.find(va); it != g_stack_headers.end()) {
        out.va[out.count] = va;
        out.desc[out.count] = it->second;
        ++out.count;
        continue;
      }
    }
    if (const auto *desc = GuestPtr<const d3d::SurfaceDesc>(va + sizeof(d3d::Resource))) {
      out.va[out.count] = va;
      out.desc[out.count] = *desc;
      ++out.count;
    }
  }
}

bool CapturedSurfaceDescLocked(u32 surface_va, d3d::SurfaceDesc &out) {
  if (!CapturedHeaderVa(surface_va) || !banjo::renut_gpu::StackSurfaceHeadersOn())
    return false;
  if (const StackHeaderSet *set = g_replay_stack_headers) {
    for (u32 i = 0; i < set->count; ++i) {
      if (set->va[i] == surface_va) {
        out = set->desc[i];
        return true;
      }
    }
  }
  if (StackVa(surface_va)) {
    std::lock_guard lock(g_stack_headers_mutex);
    if (const auto it = g_stack_headers.find(surface_va); it != g_stack_headers.end()) {
      out = it->second;
      return true;
    }
  }
  return false;
}

void NoteSurfaceHeader(u32 surface_va) {
  if (!CapturedHeaderVa(surface_va) || !banjo::renut_gpu::StackSurfaceHeadersOn())
    return;
  const auto *desc = GuestPtr<const d3d::SurfaceDesc>(surface_va + sizeof(d3d::Resource));
  if (!desc)
    return;
  std::lock_guard lock(g_stack_headers_mutex);
  g_stack_headers[surface_va] = *desc;
}

HostSurface *GetHostSurfaceLocked(u32 surface_va) {
  if (!surface_va)
    return nullptr;
  if (!g_resolution_latched)
    LatchResolutionScaleLocked();
  const auto *desc = GuestPtr<const d3d::SurfaceDesc>(surface_va + sizeof(d3d::Resource));
  if (!desc)
    return nullptr;
  d3d::SurfaceDesc stack_copy;
  if (CapturedHeaderVa(surface_va) && banjo::renut_gpu::StackSurfaceHeadersOn()) {
    bool found = false;
    if (const StackHeaderSet *set = g_replay_stack_headers) {
      for (u32 i = 0; i < set->count; ++i) {
        if (set->va[i] == surface_va) {
          stack_copy = set->desc[i];
          desc = &stack_copy;
          found = true;
          break;
        }
      }
    }
    if (!found && StackVa(surface_va)) {
      std::lock_guard lock(g_stack_headers_mutex);
      if (const auto it = g_stack_headers.find(surface_va); it != g_stack_headers.end()) {
        stack_copy = it->second;
        desc = &stack_copy;
        static uint64_t fallbacks = 0;
        if (const uint64_t n = ++fallbacks; n <= 4 || (n & (n - 1)) == 0)
          RGPU_WARN("[renut] stack surface {:08X} read with its last bound header: the operation captured none ({} so "
                    "far; blur_renut_stack_surface_headers)", surface_va, n);
      }
    }
  }

  const bool memo = banjo::renut_gpu::CpuMemosOn();
  const u32 memo_hash = surface_va * 0x9E3779B1u;
  SurfaceMemo &m = g_surface_memo[sasrt::gpu_round::On(sasrt::gpu_round::kRt3SurfaceMemo256) ? memo_hash >> 24
                                                                                               : memo_hash >> 26];
  if (memo && m.epoch == g_surface_epoch && m.va == surface_va && m.size == desc->Size &&
      m.info == desc->SurfaceInfo && m.format == desc->Format && m.color_info == desc->ColorInfo) {
    m.surface->size_word = desc->Size;
    m.surface->info_word = desc->SurfaceInfo;
    m.surface->format_word = desc->Format;
    if (ColorInfoEpochChange(m.surface->color_info_word, desc->ColorInfo)) [[unlikely]]
      ++g_surface_epoch;
    m.surface->color_info_word = desc->ColorInfo;
    m.surface->sasrt_used_frame = g_sasrt_frames;
    if (g_ui.redirect && m.surface == g_ui.scene)
      return g_ui.surface.get();
    if (g_ui_depth.redirect && m.surface == g_ui_depth.scene)
      return g_ui_depth.surface.get();
    return m.surface;
  }
  HostSurface *result = GetHostSurfaceSlow(surface_va, desc);
  if (result)
    result->sasrt_used_frame = g_sasrt_frames;
  if (memo && result) {
    m.va = surface_va;
    m.size = desc->Size;
    m.info = desc->SurfaceInfo;
    m.format = desc->Format;
    m.color_info = desc->ColorInfo;
    m.epoch = g_surface_epoch;
    m.surface = result;
  }
  if (g_ui.redirect && result && result == g_ui.scene)
    return g_ui.surface.get();
  if (g_ui_depth.redirect && result && result == g_ui_depth.scene)
    return g_ui_depth.surface.get();
  return result;
}

RenderScale UiScale() { return g_ui_scale; }

bool UiRedirectedLocked() { return g_ui.redirect; }

void NoteCompositeLocked() { g_composite_seen = true; }

void RedirectToUiSurfaceLocked() {
  if (g_ui.scene && g_ui.surface && g_ui.surface->texture && !g_ui.redirect) {
    g_ui.redirect = true;
    ++g_surface_epoch;
  }
}

void RedirectDepthToUiLocked() {
  if (g_ui_depth.scene && g_ui_depth.surface && g_ui_depth.surface->texture && !g_ui_depth.redirect) {
    g_ui_depth.redirect = true;
    ++g_surface_epoch;
  }
}

uint32_t InternalHeightsWord() { return g_internal_heights; }

#if !defined(SSASR_NO_AB) && defined(__SWITCH__)
REXCVAR_DEFINE_INT32(ssasr_diag_mode_flip_s, 0, "SSASR/Diagnostics",
                     "Test builds: N seconds after start the console's mode is taken as the other one (a dock or an "
                     "undock mid-session), 0 off")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
#endif

bool ConsoleDocked() {
#if defined(__SWITCH__)
  const bool docked = rex::ui::switch_saltynx::BaseMode(appletGetOperationMode() == AppletOperationMode_Console);
#if !defined(SSASR_NO_AB)
  static const int32_t flip_s = REXCVAR_GET(ssasr_diag_mode_flip_s);
  if (flip_s > 0) [[unlikely]] {
    static const auto t0 = std::chrono::steady_clock::now();
    if (std::chrono::steady_clock::now() - t0 >= std::chrono::seconds(flip_s))
      return !docked;
  }
#endif
  return docked;
#else
  return false;
#endif
}

namespace {

bool UiTargetKeepOn() {
  static const bool on = REXCVAR_GET(renut_ui_target_keep);
  return on;
}
HostSurface *MakeUiTarget(UiTarget &u, HostSurface *scene) {
  if (!scene || !scene->texture)
    return nullptr;
  HostSurface *ui = u.surface.get();
  if (ui && ui->texture && (UiTargetKeepOn() || (u.scene == scene && u.scene_generation == scene->generation)) &&
      ui->scale == g_ui_scale && ui->width == scene->width && ui->height == scene->height &&
      ui->format == scene->format && ui->samples == scene->samples) {
    u.scene = scene;
    u.scene_generation = scene->generation;
    ui->size_word = scene->size_word;
    ui->info_word = scene->info_word;
    ui->format_word = scene->format_word;
    return ui;
  }
  if (!ui) {
    u.surface = std::make_unique<HostSurface>();
    ui = u.surface.get();
  } else if (ui->texture) {
    RetireTarget(*ui);
  }
  ui->guest_va = scene->guest_va;
  ui->size_word = scene->size_word;
  ui->info_word = scene->info_word;
  ui->format_word = scene->format_word;
  ui->width = scene->width;
  ui->height = scene->height;
  ui->scale = g_ui_scale;
  ui->depth = scene->depth;
  ui->format = scene->format;
  ui->samples = scene->samples;
  ui->writes = 0;
  ui->rr_open = ui->rr_live;
  std::fill(std::begin(ui->profile_labels), std::end(ui->profile_labels), UINT32_MAX);
  const uint32_t host_width = ui->scale.Size(ui->width), host_height = ui->scale.Size(ui->height);
  plume::RenderDevice *device = Video::Device();
  const plume::RenderMultisampling multisampling(ui->samples);
  ui->texture = device->createTexture(
      ui->depth ? plume::RenderTextureDesc::DepthTarget(host_width, host_height, ui->format, multisampling)
                : plume::RenderTextureDesc::ColorTarget(host_width, host_height, ui->format, multisampling));
  ui->layout = plume::RenderTextureLayout::UNKNOWN;
  ui->generation = g_next_generation++;
  ++g_surface_epoch;
  if (!TextureCreated(ui->texture.get())) {
    ui->texture.reset();
    u.scene = nullptr;
    if (!ReportDeviceLost(device))
      RGPU_ERROR("UI {} target for {:08X}: {}x{} creation failed", ui->depth ? "depth" : "colour", scene->guest_va,
                 host_width, host_height);
    return nullptr;
  }
  ui->texture->setName(ui->depth ? "renut UI depth surface" : "renut UI surface");
  u.scene = scene;
  u.scene_generation = scene->generation;
  RGPU_INFO("UI {} target for {:08X}: {}x{} (the 3D image {}x{})", ui->depth ? "depth" : "colour", scene->guest_va,
            host_width, host_height, scene->scale.Size(scene->width), scene->scale.Size(scene->height));
  return ui;
}

}

HostSurface *UiSurfaceLocked(HostSurface *scene) {
  return scene && !scene->depth ? MakeUiTarget(g_ui, scene) : nullptr;
}

HostSurface *UiDepthSurfaceLocked(HostSurface *scene_depth) {
  return scene_depth && scene_depth->depth ? MakeUiTarget(g_ui_depth, scene_depth) : nullptr;
}

HostSurface *GetHostSurfaceSlow(u32 surface_va, const d3d::SurfaceDesc *desc) {
  if (banjo::renut_gpu::SurfaceSizeGuardOn() &&
      (d3d::SurfaceWidth(desc->Size) > 8192 || d3d::SurfaceHeight(desc->Size) > 8192)) {
    static uint32_t logged = 0;
    if (logged++ < 8)
      RGPU_WARN("[renut] surface {:08X}: its header reads {}x{}: no target made (blur_renut_surface_size_guard)",
                surface_va, d3d::SurfaceWidth(desc->Size), d3d::SurfaceHeight(desc->Size));
    return nullptr;
  }
  const bool depth = d3d::IsDepthFormat(desc->Format);
  plume::RenderFormat format = depth ? DepthTargetFormat(desc->Format) : SurfaceColorFormat(*desc);
  const RenderScale scale = SurfaceRenderScale(*desc, g_resolution_scale);
  if (depth && banjo::renut_gpu::Depth24On()) {
    uint8_t &seen = g_depth_view_formats[TargetKey(*desc, true, plume::RenderFormat::UNKNOWN, scale)];
    const uint8_t bit = (desc->Format & 0x3F) == 23 && !FloatDepthAsUnormOn() ? 2 : 1;
    if ((seen | bit) == 3 && seen != 3) {
      static uint32_t logged = 0;
      if (logged++ < 8)
        RGPU_WARN("Depth view of surface {:08X} bound as both D24S8 and D24FS8: 32-bit float from now on "
                  "(banjo_deko3d_depth24)", surface_va);
    }
    seen |= bit;
    if (seen & 2)
      format = DepthTargetFormat();
  }
  const uint64_t key = TargetKey(*desc, depth, format, scale);
  auto [bound, first_use] = g_surface_keys.try_emplace(surface_va, key);
  if (first_use) {
    UseTarget(key);
    ++g_surface_epoch;
  } else if (bound->second != key) {
    ++g_surface_epoch;
    UnuseTarget(bound->second);
    bound->second = key;
    UseTarget(key);
  }

  auto &slot = g_targets[key];
  uint32_t min_width = std::max(g_tiling_width, d3d::SurfaceWidth(desc->Size));
  uint32_t min_height = std::max(g_tiling_height, d3d::SurfaceHeight(desc->Size));
  if (slot && slot->texture) {
    slot->size_word = desc->Size;
    slot->info_word = desc->SurfaceInfo;
    slot->format_word = desc->Format;
    if (ColorInfoEpochChange(slot->color_info_word, desc->ColorInfo)) [[unlikely]]
      ++g_surface_epoch;
    slot->color_info_word = desc->ColorInfo;
    if (slot->width >= min_width && slot->height >= min_height && slot->scale == scale)
      return slot.get();
    min_width = std::max(min_width, slot->width);
    min_height = std::max(min_height, slot->height);
    RetireTarget(*slot);
  } else if (!slot) {
    slot = std::make_unique<HostSurface>();
    slot->guest_va = surface_va;
  }
  ++g_surface_epoch;
  ++g_sasrt_table_epoch;
  if (!BuildTarget(*slot, *desc, min_width, min_height, scale))
    return nullptr;
  if (plume::RenderCommandList *cmd = Video::CommandListLocked()) {
    TransitionSurfaceLocked(slot.get(), slot->depth ? plume::RenderTextureLayout::DEPTH_WRITE
                                                    : plume::RenderTextureLayout::COLOR_WRITE);
    cmd->discardTexture(slot->texture.get());
  }
  return slot.get();
}

HostSurface *GrowDepthToColourLocked(u32 surface_va, HostSurface *depth, uint32_t width, uint32_t height) {
  const auto *desc = GuestPtr<const d3d::SurfaceDesc>(surface_va + sizeof(d3d::Resource));
  if (!desc || FindHostSurfaceLocked(surface_va) != depth)
    return depth;
  const uint32_t min_width = std::max(width, depth->width), min_height = std::max(height, depth->height);
  RGPU_INFO("Depth target {:08X}: {}x{} grown to {}x{}, the colour target over it (rr6_depth_covers_colour)", surface_va,
            depth->width, depth->height, min_width, min_height);
  RetireTarget(*depth);
  ++g_surface_epoch;
  ++g_sasrt_table_epoch;
  if (!BuildTarget(*depth, *desc, min_width, min_height, depth->scale))
    return nullptr;
  if (plume::RenderCommandList *cmd = Video::CommandListLocked()) {
    TransitionSurfaceLocked(depth, plume::RenderTextureLayout::DEPTH_WRITE);
    cmd->discardTexture(depth->texture.get());
  }
  return depth;
}

uint64_t g_surface_write_seq = 0;
uint64_t g_blur_color_write_last = 0;

HostSurface *DepthRestoreSourceLocked(const HostSurface *depth) {
  if (!depth || !depth->depth || depth->samples != plume::RenderSampleCount::COUNT_1)
    return nullptr;
  if (sasrt::gpu_round::On(sasrt::gpu_round::kRtRestoreCandidates)) {
    HostSurface *d = const_cast<HostSurface *>(depth);
    if (d->sasrt_candidates_epoch != g_sasrt_table_epoch) [[unlikely]] {
      d->sasrt_restore_candidates.clear();
      d->sasrt_candidates_epoch = g_sasrt_table_epoch;
      uint64_t own_key = 0;
      bool own_found = false;
      for (const auto &[key, target] : g_targets)
        if (target.get() == depth) {
          own_key = key;
          own_found = true;
          break;
        }
      constexpr uint64_t kBaseAndPitchMask = 0x3FFFFFFull;
      if (own_found)
        for (const auto &[key, target] : g_targets) {
          HostSurface *c = target.get();
          if (c && !c->depth && (key & kBaseAndPitchMask) == (own_key & kBaseAndPitchMask) &&
              ((key >> 26) & 3) == ((own_key >> 26) & 3) &&
              c->samples == plume::RenderSampleCount::COUNT_1 && c->scale == depth->scale &&
              (c->format == plume::RenderFormat::R8G8B8A8_UNORM || c->format == plume::RenderFormat::B8G8R8A8_UNORM))
            d->sasrt_restore_candidates.push_back(c);
        }
      static uint32_t diag_logged = 0;
      if (own_found && diag_logged < 12) {
        ++diag_logged;
        std::string others;
        for (const auto &[key, target] : g_targets) {
          const HostSurface *c = target.get();
          if (c && !c->depth && (key & 0xFFF) == (own_key & 0xFFF))
            others += fmt::format(" [{:08X} {}x{} pitch {} msaa {} format {} samples {} scale {}{}]", c->guest_va,
                                  c->width, c->height, (key >> 12) & 0x3FFF, (key >> 26) & 3, u32(c->format),
                                  u32(c->samples), c->scale.code,
                                  std::find(d->sasrt_restore_candidates.begin(), d->sasrt_restore_candidates.end(),
                                            c) != d->sasrt_restore_candidates.end() ? " CANDIDATE" : "");
        }
        RGPU_INFO("[renut] depth restore candidates of depth target {:08X} {}x{} (EDRAM base {}, pitch {}, msaa {}): {} "
                  "taken; colour targets at the same base:{}", depth->guest_va, depth->width, depth->height,
                  own_key & 0xFFF, (own_key >> 12) & 0x3FFF, (own_key >> 26) & 3, d->sasrt_restore_candidates.size(),
                  others.empty() ? " none" : others);
      }
      sasrt::gpu_round::Count(sasrt::gpu_round::kRtRestoreCandidates, 1, 1);
    }
    HostSurface *best = nullptr;
    for (HostSurface *c : d->sasrt_restore_candidates) {
      if (!c->texture || c->write_seq <= depth->write_seq || c->write_seq <= depth->restored_from_seq)
        continue;
      if (!best || c->write_seq > best->write_seq)
        best = c;
    }
    sasrt::gpu_round::Count(sasrt::gpu_round::kRtRestoreCandidates);
    return best;
  }
  uint64_t own = 0;
  bool found = false;
  for (const auto &[key, target] : g_targets) {
    if (target.get() == depth) {
      own = key;
      found = true;
      break;
    }
  }
  if (!found)
    return nullptr;
  constexpr uint64_t kBaseAndPitch = 0x3FFFFFFull;
  HostSurface *best = nullptr;
  for (const auto &[key, target] : g_targets) {
    HostSurface *c = target.get();
    if (!c || c->depth || !c->texture || (key & kBaseAndPitch) != (own & kBaseAndPitch) ||
        ((key >> 26) & 3) != ((own >> 26) & 3) ||
        c->samples != plume::RenderSampleCount::COUNT_1 || c->scale != depth->scale ||
        (c->format != plume::RenderFormat::R8G8B8A8_UNORM && c->format != plume::RenderFormat::B8G8R8A8_UNORM))
      continue;
    if (c->write_seq <= depth->write_seq || c->write_seq <= depth->restored_from_seq)
      continue;
    if (!best || c->write_seq > best->write_seq)
      best = c;
  }
  return best;
}

HostSurface *SurfaceByGenerationLocked(uint64_t generation) {
  for (const auto &[key, surface] : g_targets)
    if (surface && surface->texture && surface->generation == generation)
      return surface.get();
  for (const UiTarget *u : {&g_ui, &g_ui_depth})
    if (u->surface && u->surface->texture && u->surface->generation == generation)
      return u->surface.get();
  return nullptr;
}

void SurfaceMemoryLocked(size_t &targets, uint64_t &bytes) {
  targets = 0;
  bytes = 0;
  for (const auto &[key, surface] : g_targets) {
    if (!surface || !surface->texture)
      continue;
    ++targets;
    const uint64_t texel = plume::RenderFormatSize(surface->format);
    bytes += uint64_t(surface->scale.Size(surface->width)) * surface->scale.Size(surface->height) *
             texel * surface->samples;
  }
  for (const UiTarget *u : {&g_ui, &g_ui_depth}) {
    if (const HostSurface *ui = u->surface.get(); ui && ui->texture) {
      ++targets;
      bytes += uint64_t(ui->scale.Size(ui->width)) * ui->scale.Size(ui->height) *
               plume::RenderFormatSize(ui->format) * ui->samples;
    }
  }
}

void ReleaseHostSurfaceLocked(u32 surface_va) {
  auto it = g_surface_keys.find(surface_va);
  if (it == g_surface_keys.end())
    return;
  const uint64_t key = it->second;
  g_surface_keys.erase(it);
  ++g_surface_epoch;
  UnuseTarget(key);
}

HostSurface *g_pgr3_pending_surface = nullptr;
uint32_t SurfaceSampleSlotLocked(HostSurface *surface) {
  if (!surface || !surface->texture)
    return kInvalidDescriptor;
  if (surface == g_pgr3_pending_surface) [[unlikely]]
    Pgr3PendingBeforeReadLocked();
  if (surface->sample_slot != UINT32_MAX)
    return surface->sample_slot;
  surface->sample_view = surface->texture->createTextureView(
      plume::RenderTextureViewDesc::Texture2D(surface->format));
  if (!surface->sample_view)
    return kInvalidDescriptor;
  const uint32_t slot = Video::AllocateTextureSlotLocked();
  if (slot == kInvalidDescriptor)
    return kInvalidDescriptor;
  Video::SetTextureSlotLocked(slot, surface->texture.get(), surface->sample_view.get());
  surface->sample_slot = slot;
  return slot;
}

uint32_t SurfaceStencilSlotLocked(HostSurface *surface) {
  if (!surface || !surface->texture || !UsesVulkanBindings() || !plume::RenderFormatIsStencil(surface->format))
    return kInvalidDescriptor;
  if (surface->stencil_slot != UINT32_MAX)
    return surface->stencil_slot;
  surface->stencil_slot = kInvalidDescriptor;
  surface->stencil_view = surface->texture->createTextureView(
      plume::RenderTextureViewDesc::Texture2D(plume::RenderFormat::S8_UINT));
  if (!surface->stencil_view)
    return kInvalidDescriptor;
  const uint32_t slot = Video::AllocateTextureSlotLocked();
  if (slot == kInvalidDescriptor)
    return kInvalidDescriptor;
  Video::SetTextureSlotLocked(slot, surface->texture.get(), surface->stencil_view.get());
  surface->stencil_slot = slot;
  return slot;
}

void TransitionSurfaceSlowLocked(HostSurface *surface, plume::RenderTextureLayout layout) {
  if (surface->depth) [[unlikely]]
    UiDepthPartialBeforeTransitionLocked(surface, layout);
  ++g_layout_epoch;
  NoteGpuWriteLayoutLocked(layout);
  if (IsDeko3D() && banjo::renut_gpu::Deko3DBarrierLeanOn() && ReadOnlyLayout(surface->layout) &&
      ReadOnlyLayout(layout)) {
    surface->layout = layout;
    return;
  }
  plume::RenderCommandList *cmd = Video::CommandListLocked();
  if (!cmd)
    return;
  const auto copy_layout = [](plume::RenderTextureLayout l) {
    return l == plume::RenderTextureLayout::COPY_SOURCE || l == plume::RenderTextureLayout::COPY_DEST ||
           l == plume::RenderTextureLayout::RESOLVE_SOURCE || l == plume::RenderTextureLayout::RESOLVE_DEST;
  };
  const bool from_copy = IsDeko3D() && banjo::renut_gpu::Deko3DCopyWaitOn() && copy_layout(surface->layout);
  const bool depth_write_after_read = IsDeko3D() && layout == plume::RenderTextureLayout::DEPTH_WRITE &&
                                      ReadOnlyLayout(surface->layout) &&
                                      banjo::renut_gpu::DepthWriteAfterReadIdleOn();
  cmd->barriers(copy_layout(layout) || from_copy ? plume::RenderBarrierStage::COPY
                                                 : plume::RenderBarrierStage::GRAPHICS,
                plume::RenderTextureBarrier(surface->texture.get(), layout));
  if (depth_write_after_read)
    cmd->barriers(plume::RenderBarrierStage::COMPUTE, static_cast<const plume::RenderBufferBarrier *>(nullptr), 0u);
  surface->layout = layout;
}

void SwapDepthImageLocked(HostSurface &surface, DepthImage &image) {
  ++g_surface_epoch;
  std::swap(surface.texture, image.texture);
  std::swap(surface.layout, image.layout);
  std::swap(surface.generation, image.generation);
  std::swap(surface.sample_view, image.sample_view);
  std::swap(surface.sample_slot, image.sample_slot);
  std::swap(surface.stencil_view, image.stencil_view);
  std::swap(surface.stencil_slot, image.stencil_slot);
  std::swap(surface.handover_views, image.views);
  static const bool dirty_rect = REXCVAR_QUERY(bool, asura_shadow_dirty_rect);
  if (dirty_rect)
    surface.depth_dirty_tracked = false;
  std::swap(surface.handover_row_views, image.row_views);
  image.host_width = surface.scale.Size(surface.width);
  image.host_height = surface.scale.Size(surface.height);
  image.format = surface.format;
  image.samples = surface.samples;
  image.format_word = surface.format_word;
}

uint64_t NewImageGenerationLocked() { return g_next_generation++; }

bool MakeDepthImageLocked(const HostSurface &surface, DepthImage &image) {
  plume::RenderDevice *device = Video::Device();
  const uint32_t w = surface.scale.Size(surface.width), h = surface.scale.Size(surface.height);
  image.texture = device->createTexture(
      surface.depth
          ? plume::RenderTextureDesc::DepthTarget(w, h, surface.format, plume::RenderMultisampling(surface.samples))
          : plume::RenderTextureDesc::ColorTarget(w, h, surface.format, plume::RenderMultisampling(surface.samples)));
  if (!TextureCreated(image.texture.get())) {
    image.texture.reset();
    ReportDeviceLost(device);
    return false;
  }
  image.texture->setName("renut depth surface (hand-over)");
  image.layout = plume::RenderTextureLayout::UNKNOWN;
  image.generation = g_next_generation++;
  image.host_width = w;
  image.host_height = h;
  image.format = surface.format;
  image.samples = surface.samples;
  image.format_word = surface.format_word;
  return true;
}

void RetireDepthImageLocked(DepthImage &image) {
  for (size_t i = 0; i < g_framebuffers.size();) {
    bool over_image = g_framebuffers[i].key.depth && g_framebuffers[i].key.depth_generation == image.generation;
    for (uint32_t c = 0; c < d3d::kMaxRenderTargets; ++c)
      over_image = over_image || (g_framebuffers[i].key.colors[c] && g_framebuffers[i].key.color_generations[c] == image.generation);
    if (over_image) {
      Video::RetireLocked(std::move(g_framebuffers[i].framebuffer));
      g_framebuffers[i] = std::move(g_framebuffers.back());
      g_framebuffers.pop_back();
      ++g_framebuffer_epoch;
    } else {
      ++i;
    }
  }
  FreeDepthViews(image.views);
  FreeDepthViews(image.row_views);
  if (image.sample_slot != UINT32_MAX && image.sample_slot != kInvalidDescriptor)
    Video::FreeTextureSlotLocked(image.sample_slot);
  image.sample_slot = UINT32_MAX;
  Video::RetireLocked(std::move(image.sample_view));
  if (image.stencil_slot != UINT32_MAX && image.stencil_slot != kInvalidDescriptor)
    Video::FreeTextureSlotLocked(image.stencil_slot);
  image.stencil_slot = UINT32_MAX;
  Video::RetireLocked(std::move(image.stencil_view));
  Video::RetireLocked(std::move(image.texture));
}

void TransitionDepthImageLocked(DepthImage &image, plume::RenderTextureLayout layout) {
  if (!image.texture || image.layout == layout)
    return;
  ++g_layout_epoch;
  NoteGpuWriteLayoutLocked(layout);
  if (IsDeko3D() && banjo::renut_gpu::Deko3DBarrierLeanOn() && ReadOnlyLayout(image.layout) && ReadOnlyLayout(layout)) {
    image.layout = layout;
    return;
  }
  plume::RenderCommandList *cmd = Video::CommandListLocked();
  if (!cmd)
    return;
  cmd->barriers(plume::RenderBarrierStage::GRAPHICS, plume::RenderTextureBarrier(image.texture.get(), layout));
  image.layout = layout;
}

uint32_t DepthImageViewSlotLocked(plume::RenderTexture *texture, plume::RenderFormat format,
                                  std::vector<DepthImage::View> &views, const plume::RenderComponentMapping &mapping) {
  if (!texture)
    return kInvalidDescriptor;
  for (const DepthImage::View &v : views) {
    if (v.mapping.r == mapping.r && v.mapping.g == mapping.g && v.mapping.b == mapping.b && v.mapping.a == mapping.a)
      return v.slot;
  }
  plume::RenderTextureViewDesc desc = plume::RenderTextureViewDesc::Texture2D(format);
  desc.componentMapping = mapping;
  DepthImage::View v;
  v.mapping = mapping;
  v.view = texture->createTextureView(desc);
  if (!v.view)
    return kInvalidDescriptor;
  v.slot = Video::AllocateTextureSlotLocked();
  if (v.slot == kInvalidDescriptor) {
    Video::RetireLocked(std::move(v.view));
    return kInvalidDescriptor;
  }
  Video::SetTextureSlotLocked(v.slot, texture, v.view.get());
  views.push_back(std::move(v));
  return views.back().slot;
}

plume::RenderFramebuffer *GetFramebufferLocked(HostSurface *const *colors, uint32_t color_count,
                                               HostSurface *depth) {
  FramebufferKey key;
  for (uint32_t i = 0; i < color_count && i < d3d::kMaxRenderTargets; ++i) {
    key.colors[i] = colors[i];
    key.color_generations[i] = colors[i] ? colors[i]->generation : 0;
  }
  key.depth = depth;
  key.depth_generation = depth ? depth->generation : 0;
  for (uint32_t i = 0; i < 4; ++i) {
    RecentFramebuffer &r = g_recent_framebuffers[i];
    if (r.epoch == g_framebuffer_epoch && r.framebuffer && r.key == key) {
      plume::RenderFramebuffer *found = r.framebuffer;
      if (i) {
        const RecentFramebuffer hit = r;
        for (uint32_t j = i; j > 0; --j)
          g_recent_framebuffers[j] = g_recent_framebuffers[j - 1];
        g_recent_framebuffers[0] = hit;
      }
      return found;
    }
  }
  auto remember = [&key](plume::RenderFramebuffer *framebuffer) {
    for (uint32_t j = 3; j > 0; --j)
      g_recent_framebuffers[j] = g_recent_framebuffers[j - 1];
    g_recent_framebuffers[0] = {key, framebuffer, g_framebuffer_epoch};
    return framebuffer;
  };
  for (auto &cached : g_framebuffers) {
    if (cached.key == key)
      return remember(cached.framebuffer.get());
  }

  const plume::RenderTexture *attachments[d3d::kMaxRenderTargets] = {};
  uint32_t count = 0;
  for (uint32_t i = 0; i < color_count && i < d3d::kMaxRenderTargets; ++i) {
    if (!colors[i] || !colors[i]->texture)
      break;
    attachments[count++] = colors[i]->texture.get();
  }
  plume::RenderFramebufferDesc desc(attachments, count,
                                    depth && depth->texture ? depth->texture.get() : nullptr);
  auto framebuffer = Video::Device()->createFramebuffer(desc);
  if (!framebuffer) {
    RGPU_ERROR("Framebuffer creation failed ({} color targets, depth {})", count, depth != nullptr);
    return nullptr;
  }
  g_framebuffers.push_back({key, std::move(framebuffer)});
  return remember(g_framebuffers.back().framebuffer.get());
}

HostSurface *S4SurfaceBySlotLocked(uint32_t slot, const char **what) {
  for (auto &[key, t] : g_targets) {
    if (!t)
      continue;
    if (t->sample_slot == slot) {
      *what = "target sample view";
      return t.get();
    }
    if (t->stencil_slot == slot) {
      *what = "target stencil view";
      return t.get();
    }
  }
  return nullptr;
}

void S4ForEachSurfaceLocked(void (*fn)(HostSurface *, void *), void *ctx) {
  for (auto &[key, t] : g_targets)
    if (t)
      fn(t.get(), ctx);
}

}
