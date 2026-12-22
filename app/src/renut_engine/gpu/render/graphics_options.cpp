#include "renut_engine/gpu/render/graphics_options.h"

#include <cstdlib>
#include <string>

#include <rex/cvar.h>
#include <rex/types.h>

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/guest/widescreen.h"
#include "renut_engine/gpu/render/format.h"

REXCVAR_DEFINE_STRING(renut_shadow_resolution, "Resolution", "Nuts&Bolts/Graphics",
                      "Shadow map resolution, as a multiple of the console's: Resolution follows "
                      "renut_resolution; 1x is the console's; 2x, 3x and 4x are sharper.")
    .allowed({"Resolution", "1x", "2x", "3x", "4x"});

REXCVAR_DEFINE_STRING(renut_ambient_occlusion, "Half", "Nuts&Bolts/Graphics",
                      "Ambient occlusion (SSAO) resolution: Half the screen's, as on the console, "
                      "or Full.")
    .allowed({"Half", "Full"});

REXCVAR_DEFINE_BOOL(banjo_renut_dynamic_resolution, false, "Nuts&Bolts/Graphics",
                    "Dynamic resolution for both modes (2026-10-28, the user's request), the switch before "
                    "banjo_renut_dynamic_resolution_handheld / _docked (2026-11-22): set in a toml, it sets both of "
                    "them, unless the toml sets them too. Not set: they decide")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_dynamic_resolution_handheld, false, "Nuts&Bolts/Graphics",
                    "Dynamic resolution in handheld mode (not pixel-identical while it acts; off by default, the "
                    "user's choice of 2026-11-22): the 3D image between banjo_renut_dynamic_handheld_low and _high (in "
                    "place of banjo_renut_render_height_handheld, the fixed handheld resolution): lower while the "
                    "GPU's time a frame is above banjo_renut_dynamic_gpu_ms, higher again when the next height would "
                    "fit. On deko3d from the next frame (the game menu's row); on the PC's back ends read at start, and "
                    "one end of the range must be 720 lines there");
REXCVAR_DEFINE_BOOL(banjo_renut_dynamic_resolution_docked, true, "Nuts&Bolts/Graphics",
                    "Dynamic resolution in docked mode (not pixel-identical while it acts; on by default, 972 to 1080 "
                    "lines, the user's choice of 2026-11-22): the 3D image between banjo_renut_dynamic_docked_low and "
                    "_high (in place of banjo_renut_render_height_docked, the fixed docked resolution), as "
                    "banjo_renut_dynamic_resolution_handheld does in handheld mode");
REXCVAR_DEFINE_INT32(banjo_renut_dynamic_handheld_low, 540, "Nuts&Bolts/Graphics",
                     "banjo_renut_dynamic_resolution_handheld: the handheld range's low height (a multiple of 9)")
    .range(360, 1080)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_renut_dynamic_handheld_high, 720, "Nuts&Bolts/Graphics",
                     "banjo_renut_dynamic_resolution_handheld: the handheld range's high height")
    .range(360, 1080)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_renut_dynamic_docked_low, 972, "Nuts&Bolts/Graphics",
                     "banjo_renut_dynamic_resolution_docked: the docked range's low height (972 = 1728x972 by default, "
                     "the user's choice of 2026-11-22; 720 before)")
    .range(360, 1080)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_renut_dynamic_docked_high, 1080, "Nuts&Bolts/Graphics",
                     "banjo_renut_dynamic_resolution_docked: the docked range's high height (a multiple of 9; 1080 is the "
                     "docked display's own size, 900 before night_gpu5)")
    .range(360, 1080)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_renut_dynamic_steps, 4, "Nuts&Bolts/Graphics",
                     "banjo_renut_dynamic_resolution (night_gpu5, the user's request): heights between each range's low "
                     "and high, evenly spaced (multiples of 36: 576 612 648 684 handheld 540-720; 1008 1044 docked "
                     "972-1080); the "
                     "GPU's time picks the highest that fits. 0: only the two ends")
    .range(0, 8)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(sasrt_dynamic_lines_handheld, 36, "Nuts&Bolts/Graphics",
                     "banjo_renut_dynamic_resolution: the handheld steps are multiples of this many lines (9 to 72, a "
                     "multiple of 9; 36 banjo's; from sasrt-nx)")
    .range(9, 72)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(sasrt_dynamic_lines_docked, 36, "Nuts&Bolts/Graphics",
                     "banjo_renut_dynamic_resolution: the docked steps are multiples of this many lines (9 to 72, a "
                     "multiple of 9; 36 banjo's; from sasrt-nx)")
    .range(9, 72)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_DOUBLE(banjo_renut_dynamic_up_s, 1.0, "Nuts&Bolts/Graphics",
                      "banjo_renut_dynamic_resolution: seconds in a row the high height must be predicted to fit (and "
                      "since the last change) before it is taken again (0.1 to 600; 1 = quick, the user's choice)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_DOUBLE(banjo_renut_dynamic_gpu_ms, 34.5, "Nuts&Bolts/Graphics",
                      "banjo_renut_dynamic_resolution: the GPU's time a frame (ms, a moving average) above which the low "
                      "height is taken (10 to 200)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_renut_dynamic_test_s, 0, "Nuts&Bolts/Graphics",
                     "banjo_renut_dynamic_resolution test: alternate the two heights every N seconds whatever the load "
                     "(0: by the GPU's time)")
    .range(0, 600)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_renut_anisotropy_cap, 0, "Nuts&Bolts/Graphics",
                     "NOT pixel-identical (2026-10-28, GPU block, the user's call): the most anisotropic filtering any "
                     "texture gets: 0 the game's own (as on the Xbox 360), 1 none, 2/4/8 at most that ratio. The "
                     "heaviest shaders read 14-21 textures a pixel; a high ratio multiplies each read. Compare runs "
                     "with and without it (the renderer's GPU ms)")
    .range(0, 16)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(renut_anisotropic_filtering, "Game", "Nuts&Bolts/Graphics",
                      "Anisotropic texture filtering: the game's own, or at least 2x, 4x, 8x or "
                      "16x.")
    .allowed({"Game", "2x", "4x", "8x", "16x"});

REXCVAR_DEFINE_STRING(renut_post_process_precision, "High", "Nuts&Bolts/Graphics",
                      "Precision of the bloom, depth of field and SSAO buffers: Game keeps the "
                      "console's 8 bits (faint glow shows as blobs sliding over dark areas), High "
                      "uses 16 bits.")
    .allowed({"Game", "High"});

REXCVAR_DEFINE_BOOL(renut_msaa_view_grid_scale, true, "Renut",
                    "A 4x (2x) colour surface whose sample grid (2x2 / 1x2 pixels a pixel: port 76's sample-grid alias) "
                    "is a post-processing buffer takes that buffer's scale (1x) instead of the scene's, so the alias is "
                    "found at any render scale: below 720 lines (dynamic resolution) or at a docked internal height GTA "
                    "IV's luminance views were resolved from images nothing draws, its measured luminance read 0 and the "
                    "picture washed out white. false: the scene's scale, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu {

namespace {

constexpr u32 kFormatD24S8 = 22;
constexpr u32 kAmbientOcclusionEdramBase = 1864;
constexpr u32 kGuestScreenHeight = 720;

bool IsShadowMap(const d3d::SurfaceDesc &desc, u32 width, u32 height) {
  if (width != height)
    return false;
  if ((u32(desc.Format) & 0x3F) == kFormatD24S8)
    return width == 512 || width == 768 || width == 1024;
  return !d3d::IsDepthFormat(desc.Format) && width == 512 &&
         GpuColorFormat((u32(desc.ColorInfo) >> 16) & 0xF) == GpuColorFormat::Fmt16_16_Float;
}

bool IsAmbientOcclusion(const d3d::SurfaceDesc &desc, u32 width, u32 height) {
  return !d3d::IsDepthFormat(desc.Format) && width == 640 && height == 360 &&
         (u32(desc.ColorInfo) & 0xFFF) == kAmbientOcclusionEdramBase;
}

bool IsPostProcessBuffer(const d3d::SurfaceDesc &desc, u32 width, u32 height) {
  return !d3d::IsDepthFormat(desc.Format) && width * 4 <= GuestScreenWidth() &&
         height * 4 <= kGuestScreenHeight;
}

bool IsLowPrecisionPostTarget(const d3d::SurfaceDesc &desc) {
  const u32 width = d3d::SurfaceWidth(desc.Size);
  const u32 height = d3d::SurfaceHeight(desc.Size);
  return !d3d::IsDepthFormat(desc.Format) && ((u32(desc.SurfaceInfo) >> 16) & 3) == 0 &&
         width * 2 <= GuestScreenWidth() && height * 2 <= kGuestScreenHeight &&
         GpuColorFormat((u32(desc.ColorInfo) >> 16) & 0xF) == GpuColorFormat::Fmt8_8_8_8;
}

struct Latched {
  bool shadow_follows_resolution = true;
  RenderScale shadow_scale;
  bool full_ambient_occlusion = false;
  uint32_t min_anisotropy = 1;
  bool high_precision_post = true;
};
Latched g_latched;

}

bool LatchGraphicsOptionsLocked() {
  static bool latched_once = false;
  const Latched before = g_latched;
  const std::string &shadows = REXCVAR_GET(renut_shadow_resolution);
  g_latched.shadow_follows_resolution = shadows == "Resolution" || shadows.empty();
  g_latched.shadow_scale = {};
  if (!g_latched.shadow_follows_resolution)
    RenderScale::FromRatio(uint32_t(std::atoi(shadows.c_str())), 1, g_latched.shadow_scale);
  g_latched.full_ambient_occlusion = REXCVAR_GET(renut_ambient_occlusion) == "Full";
  if (IsDeko3D()) {
    g_latched.shadow_follows_resolution = false;
    g_latched.shadow_scale = {};
    g_latched.full_ambient_occlusion = false;
  }
  const int anisotropy = std::atoi(REXCVAR_GET(renut_anisotropic_filtering).c_str());
  g_latched.min_anisotropy = anisotropy >= 2 ? uint32_t(anisotropy) : 1;
  g_latched.high_precision_post = REXCVAR_GET(renut_post_process_precision) != "Game";
  const bool changed = latched_once &&
                       (before.shadow_follows_resolution != g_latched.shadow_follows_resolution ||
                        !(before.shadow_scale == g_latched.shadow_scale) ||
                        before.full_ambient_occlusion != g_latched.full_ambient_occlusion ||
                        before.min_anisotropy != g_latched.min_anisotropy ||
                        before.high_precision_post != g_latched.high_precision_post);
  latched_once = true;
  return changed;
}

RenderScale SurfaceRenderScale(const d3d::SurfaceDesc &desc, RenderScale resolution) {
  const u32 width = d3d::SurfaceWidth(desc.Size);
  const u32 height = d3d::SurfaceHeight(desc.Size);
  if (const u32 msaa = (u32(desc.SurfaceInfo) >> 16) & 3) {
    static const bool grid_scale = REXCVAR_GET(renut_msaa_view_grid_scale);
    if (grid_scale && msaa <= 2 && IsPostProcessBuffer(desc, msaa == 2 ? width * 2 : width, height * 2))
      return {};
    return resolution;
  }
  if (IsShadowMap(desc, width, height))
    return g_latched.shadow_follows_resolution ? resolution : g_latched.shadow_scale;
  if (g_latched.full_ambient_occlusion && IsAmbientOcclusion(desc, width, height))
    return resolution.Times(2);
  if (IsPostProcessBuffer(desc, width, height))
    return {};
  static const bool lut_targets_1x = REXCVAR_QUERY(bool, asura_renut_stacked_resolve_alias);
  if (lut_targets_1x && !d3d::IsDepthFormat(desc.Format) && width <= 32 && height >= 256)
    return {};
  if (IsDeko3D() && d3d::IsDepthFormat(desc.Format) && width * 4 <= GuestScreenWidth() &&
      height * 4 <= kGuestScreenHeight)
    return {};
  return resolution;
}

plume::RenderFormat SurfaceColorFormat(const d3d::SurfaceDesc &desc) {
  if (g_latched.high_precision_post && IsLowPrecisionPostTarget(desc))
    return plume::RenderFormat::R16G16B16A16_UNORM;
  return ColorTargetFormat(GpuColorFormat((u32(desc.ColorInfo) >> 16) & 0xF));
}

static void DynamicLegacyOnce() {
  static bool done = false;
  if (done)
    return;
  done = true;
  if (rex::cvar::GetFlagSource("banjo_renut_dynamic_resolution") == rex::cvar::Source::kDefault)
    return;
  const char *on = REXCVAR_GET(banjo_renut_dynamic_resolution) ? "true" : "false";
  for (const char *key : {"banjo_renut_dynamic_resolution_handheld", "banjo_renut_dynamic_resolution_docked"}) {
    if (rex::cvar::GetFlagSource(key) == rex::cvar::Source::kDefault)
      rex::cvar::SetFlagByName(key, on);
  }
}
bool DynamicModeOn(bool docked) {
  DynamicLegacyOnce();
  return docked ? REXCVAR_GET(banjo_renut_dynamic_resolution_docked)
                : REXCVAR_GET(banjo_renut_dynamic_resolution_handheld);
}
bool DynamicResolutionOn() { return DynamicModeOn(false) || DynamicModeOn(true); }
int32_t DynamicHeight(bool docked, bool high) {
  static const int32_t v[4] = {int32_t(REXCVAR_GET(banjo_renut_dynamic_handheld_low)),
                               int32_t(REXCVAR_GET(banjo_renut_dynamic_handheld_high)),
                               int32_t(REXCVAR_GET(banjo_renut_dynamic_docked_low)),
                               int32_t(REXCVAR_GET(banjo_renut_dynamic_docked_high))};
  return v[(docked ? 2 : 0) + (high ? 1 : 0)];
}
double DynamicUpSeconds() {
  static const double set = double(REXCVAR_GET(banjo_renut_dynamic_up_s));
  static const double v = set < 0.1 ? 0.1 : set > 600.0 ? 600.0 : set;
  return v;
}
double DynamicGpuMs() {
  static const double set = double(REXCVAR_GET(banjo_renut_dynamic_gpu_ms));
  static const double v = set < 10.0 ? 10.0 : set > 200.0 ? 200.0 : set;
  return v;
}
int32_t DynamicTestSeconds() {
  static const int32_t v = int32_t(REXCVAR_GET(banjo_renut_dynamic_test_s));
  return v;
}
int32_t DynamicSteps() {
  static const int32_t v = int32_t(REXCVAR_GET(banjo_renut_dynamic_steps));
  return v < 0 ? 0 : v > 8 ? 8 : v;
}
int32_t DynamicStepLines(bool docked) {
  static const int32_t h = int32_t(REXCVAR_GET(sasrt_dynamic_lines_handheld));
  static const int32_t d = int32_t(REXCVAR_GET(sasrt_dynamic_lines_docked));
  const int32_t v = (docked ? d : h) / 9 * 9;
  return v < 9 ? 9 : v > 72 ? 72 : v;
}

uint32_t AnisotropyCap() {
  static const int value = int(REXCVAR_GET(banjo_renut_anisotropy_cap));
  return value > 0 ? uint32_t(value) : 0u;
}

uint32_t MinAnisotropy() {
  return g_latched.min_anisotropy;
}

}
