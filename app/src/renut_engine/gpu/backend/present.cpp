#include "renut_engine/gpu/diag_live.h"
#include "renut_engine/gpu/ssasr_host50.h"
#include <cstring>
#include <cmath>
#include <algorithm>
#include <array>
#include <bit>
#include <atomic>
#include <chrono>
#include "renut_engine/gpu/sasrt_gpu_round.h"
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include <plume_render_interface.h>

#include <rex/cvar.h>

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/gpu_profile.h"
#include "renut_engine/gpu/backend/native_window.h"
#include "renut_engine/gpu/render/draw.h"
#include "renut_engine/gpu/render/textures.h"
#include "renut_engine/gpu/log.h"
#if defined(PLUME_DEKO3D)
#include "renut_engine/gpu/banjo_renut_deko3d.h"
#endif
#include "renut_engine/gpu/overlay/overlay_ui.h"
#include "renut_engine/gpu/overlay/overlay_drawer.h"
#include "renut_engine/gpu/banjo_renut_record.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/backend/video_internal.h"
#include "renut_engine/gpu/banjo_renut_capture.h"
#if defined(RENUT_LSFG)
#include "renut_engine/gpu/backend/lsfg_present.h"
#endif
#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>
#endif

REXCVAR_DEFINE_BOOL(banjo_renut_capture_raw, false, "Banjo/Renut",
                    "Test: frame captures copy the game's frame texture itself instead of the scanned-out picture "
                    "(deko3d builds, 4-byte formats)");

REXCVAR_DEFINE_STRING(banjo_renut_diag_show_texture, "", "Banjo/Renut",
                      "Diagnostic: show the host texture of this guest texture header (hex address, as the [trace] "
                      "resolve lines name them) instead of the frame, on screen and in captures");
REXCVAR_DEFINE_DOUBLE(banjo_renut_diag_show_gamma, 1.0, "Banjo/Renut",
                      "Diagnostic: banjo_renut_diag_show_texture's exponent (depth near 1 shows with 64 or so)");
REXCVAR_DEFINE_INT32(banjo_renut_diag_show_cycle_s, 20, "Banjo/Renut",
                     "Diagnostic: with a list in banjo_renut_diag_show_texture (\"HEADER@GAMMA,HEADER@GAMMA,...\"), "
                     "the seconds each entry, and the frame itself first, stays on screen: 1 to 3600")
    .range(1, 3600)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(banjo_renut_game_gamma, false, "Banjo/Renut",
                    "Apply the gamma ramp the game loads to the output, as the Xbox 360's display and banjo-nx's own "
                    "renderer do (N&B's darkens the midtones, about x^1.17). Off: Renut's output as before");
REXCVAR_DEFINE_INT32(ssasr_brightness, 0, "SSASR",
                     "Display: the picture's midtones at scan-out, -5 (darker) to +3 (brighter); 0 is the game's own "
                     "look. An exponent of 1 - 0.1 x this on the game's gamma ramp (banjo_renut_game_gamma), so black "
                     "and white stay and it costs nothing a pixel. Applied at once (the game menu's Brightness row)")
    .range(-5, 3);

REXCVAR_DEFINE_BOOL(renut_vsync, true, "Nuts&Bolts/Graphics",
                    "Show each frame at the display's refresh: no tearing, and the game runs at "
                    "the refresh rate (frame_cap then only limits below it). Off shows frames at "
                    "once, with tearing.");

REXCVAR_DEFINE_BOOL(vivapinata_present_lut, true, "Banjo/Enhancements",
                    "vivapinata-nx (2026-11-12, the GPU round; A/B 89): the scan-out with the game's gamma ramp "
                    "(banjo_renut_game_gamma), when it loads the frame's texels at one to one with no pow and the frame is "
                    "8-bit, reads the ramp from a 256 x 256 table of its own entries (two fetches a pixel) instead of the "
                    "ramp texture (three): each channel's entry depends on its 8-bit value alone. The same values: same "
                    "pixels. Off: the three fetches")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(vivapinata_present_lut_check, false, "Banjo/Diagnostics",
                    "vivapinata-nx (2026-11-12): a capture (banjo_renut_capture) that went through the gamma table "
                    "(vivapinata_present_lut) is drawn again through the plain scan-out and the two compared byte for "
                    "byte; the log says how many pixels differ")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_present_cpu_acquire, true, "Renut",
                    "Renut's renderer (deko3d, the command stage's submit on): the present takes the swap chain's image "
                    "on the CPU and the stage's submit puts the queue's wait for it before the frame's lists, instead of "
                    "the render thread waiting for the stage to submit the frame's kick lists before a queue acquire. "
                    "The same queue order. false: the queue acquire after the wait")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(renut_keyboard_pause_present, true, "Renut",
                    "Switch, deko3d: no present while the system keyboard applet is shown (the guest's GPU work is "
                    "still submitted); the last staged present is finished and the buffer dequeued ahead returned "
                    "first. false: presents go on while the keyboard is up, as before (FNV-NX: a hard freeze)");
#if defined(__SWITCH__) && defined(PLUME_DEKO3D)
extern "C" void RexSwitchPerfPresentQuiesce(NWindow *nw);
#endif

#if defined(PLUME_DEKO3D)
bool SsasrPresentComputeOn();
bool SsasrPresentComputeCheckOn();
#endif

namespace renut::gpu {

void S4QueueFile(std::filesystem::path path, std::vector<uint8_t> bytes);

namespace {

void ApplyVsync(VideoState &s) {
  static bool applied = true;
  const bool vsync = REXCVAR_GET(renut_vsync);
  if (vsync == applied)
    return;
  s.swap_chain->setVsyncEnabled(vsync);
  applied = vsync;
  RGPU_INFO("Vsync {}", vsync ? "on" : "off");
}

void RebuildSwapChain(VideoState &s) {
#if defined(RENUT_LSFG)
  lsfg_present::Drain();
#endif
  if (s.list_open)
    detail::SubmitAndAdvance(s, nullptr, nullptr);
  detail::WaitAllSubmitted(s);
  banjo::renut_gpu::record::Drain();
  s.swap_framebuffers.clear();
  if (!s.swap_chain->resize() || !detail::BuildSwapChainTargets(s)) {
    if (s.swap_chain->getWidth() && s.swap_chain->getHeight())
      RGPU_ERROR("Swapchain resize failed");
  }
}

constexpr float kMaxTrim = 0.15f;

struct FrameFit {
  plume::RenderViewport viewport;
  float visible[2] = {1.0f, 1.0f};
};

FrameFit FitFrame(uint32_t out_w, uint32_t out_h, uint32_t src_w, uint32_t src_h) {
  FrameFit fit;
  fit.viewport = plume::RenderViewport(0.0f, 0.0f, float(out_w), float(out_h));
  if (src_w == 0 || src_h == 0 || out_w == 0 || out_h == 0)
    return fit;
  const float out_aspect = float(out_w) / float(out_h);
  float src_aspect = float(src_w) / float(src_h);
  if (src_aspect > out_aspect) {
    fit.visible[0] = std::max(out_aspect / src_aspect, 1.0f - kMaxTrim);
    src_aspect *= fit.visible[0];
  } else {
    fit.visible[1] = std::max(src_aspect / out_aspect, 1.0f - kMaxTrim);
    src_aspect /= fit.visible[1];
  }
  float w = float(out_w), h = float(out_h);
  if (src_aspect > out_aspect)
    h = w / src_aspect;
  else
    w = h * src_aspect;
  fit.viewport = plume::RenderViewport((float(out_w) - w) * 0.5f, (float(out_h) - h) * 0.5f, w, h);
  return fit;
}

struct GameGamma {
  std::mutex mutex;
  std::array<uint16_t, 3 * 1024> ramp{};
  uint32_t version = 0;
  uint32_t uploaded = 0;
  uint32_t uploads = 0;
  std::unique_ptr<plume::RenderTexture> texture;
  std::unique_ptr<plume::RenderTextureView> view;
  uint32_t slot = kInvalidDescriptor;
  float param = 0.0f;
  bool identity = false;
  uint32_t identity_version = 0;
  std::unique_ptr<plume::RenderTexture> lut_texture;
  std::unique_ptr<plume::RenderTextureView> lut_view;
  uint32_t lut_slot = kInvalidDescriptor;
  uint32_t lut_version = 0;
  uint32_t lut_words[256] = {};
};
GameGamma g_gamma;
bool g_scanout_force_plain = false;
bool g_scanout_used_lut = false;

bool PresentLutOn() {
  static const bool on = REXCVAR_GET(vivapinata_present_lut);
  return on && banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) != 89;
}

void UploadGammaLutLocked(VideoState &s, const std::array<uint16_t, 3 * 1024> &ramp, uint32_t version) {
  constexpr plume::RenderFormat kFormat = plume::RenderFormat::R8G8B8A8_UNORM;
  if (!g_gamma.lut_texture) {
    g_gamma.lut_texture = s.device->createTexture(plume::RenderTextureDesc::Texture2D(256, 256, 1, kFormat));
    if (!g_gamma.lut_texture)
      return;
    g_gamma.lut_texture->setName("vivapinata game gamma table");
    g_gamma.lut_view = g_gamma.lut_texture->createTextureView(plume::RenderTextureViewDesc::Texture2D(kFormat));
    g_gamma.lut_slot = g_gamma.lut_view ? Video::AllocateTextureSlotLocked() : kInvalidDescriptor;
    if (g_gamma.lut_slot == kInvalidDescriptor) {
      g_gamma.lut_view.reset();
      g_gamma.lut_texture.reset();
      return;
    }
    Video::SetTextureSlotLocked(g_gamma.lut_slot, g_gamma.lut_texture.get(), g_gamma.lut_view.get());
    g_gamma.lut_version = 0;
  }
  UploadAllocation staging = s.uploads[s.frame].Allocate(256 * 256 * 4, 512);
  if (!staging)
    return;
  const auto level = [](uint16_t entry) {
    return uint8_t((std::min<uint32_t>(entry, 1023u) * 510u + 1023u) / 2046u);
  };
  uint8_t r[256], g[256], b[256];
  for (uint32_t n = 0; n < 256; ++n) {
    const uint32_t v = (n * 2046u + 255u) / 510u;
    r[n] = level(ramp[v]);
    g[n] = level(ramp[1024 + v]);
    b[n] = level(ramp[2048 + v]);
  }
  auto *texels = static_cast<uint8_t *>(staging.cpu);
  for (uint32_t j = 0; j < 256; ++j) {
    for (uint32_t i = 0; i < 256; ++i) {
      uint8_t *p = texels + (j * 256 + i) * 4;
      p[0] = r[i];
      p[1] = g[j];
      p[2] = b[i];
      p[3] = 255;
    }
  }
  for (uint32_t n = 0; n < 256; ++n)
    g_gamma.lut_words[n] = uint32_t(r[n]) | uint32_t(g[n]) << 8 | uint32_t(b[n]) << 16;
  plume::RenderCommandList *cmd = s.command_list;
  cmd->barriers(plume::RenderBarrierStage::COPY,
                plume::RenderTextureBarrier(g_gamma.lut_texture.get(), plume::RenderTextureLayout::COPY_DEST));
  cmd->copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(g_gamma.lut_texture.get(), 0, 0),
                         plume::RenderTextureCopyLocation::PlacedFootprint(staging.ref.ref, kFormat, 256, 256, 1, 256,
                                                                           staging.ref.offset),
                         0, 0, 0, nullptr);
  cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                plume::RenderTextureBarrier(g_gamma.lut_texture.get(), plume::RenderTextureLayout::SHADER_READ));
  g_gamma.lut_version = version;
}

void PrepareGameGammaLocked(VideoState &s) {
  g_gamma.param = 0.0f;
  if (!REXCVAR_GET(banjo_renut_game_gamma))
    return;
  std::array<uint16_t, 3 * 1024> ramp;
  uint32_t version;
  {
    std::lock_guard lock(g_gamma.mutex);
    ramp = g_gamma.ramp;
    version = g_gamma.version;
  }
  if (!version || !Video::EnsureCommandListLocked())
    return;
  {
    static std::array<uint16_t, 3 * 1024> adjusted;
    static uint32_t adjusted_version = 0;
    static int adjusted_step = 0;
    const int step = std::clamp(int(REXCVAR_GET(ssasr_brightness)), -5, 3);
    if (step != 0) {
      if (adjusted_version != version || adjusted_step != step) {
        const double exponent = 1.0 - 0.1 * step;
        for (size_t i = 0; i < ramp.size(); ++i)
          adjusted[i] = uint16_t(std::lround(1023.0 * std::pow(std::min(double(ramp[i]), 1023.0) / 1023.0, exponent)));
        adjusted_version = version;
        adjusted_step = step;
      }
      ramp = adjusted;
    }
    version += uint32_t(step + 5) << 24;
  }
  constexpr plume::RenderFormat kFormat = plume::RenderFormat::R8G8B8A8_UNORM;
  if (!g_gamma.texture) {
    g_gamma.texture = s.device->createTexture(plume::RenderTextureDesc::Texture2D(1024, 1, 1, kFormat));
    if (!g_gamma.texture)
      return;
    g_gamma.texture->setName("banjo game gamma ramp");
    g_gamma.view = g_gamma.texture->createTextureView(plume::RenderTextureViewDesc::Texture2D(kFormat));
    g_gamma.slot = g_gamma.view ? Video::AllocateTextureSlotLocked() : kInvalidDescriptor;
    if (g_gamma.slot == kInvalidDescriptor) {
      g_gamma.view.reset();
      g_gamma.texture.reset();
      return;
    }
    Video::SetTextureSlotLocked(g_gamma.slot, g_gamma.texture.get(), g_gamma.view.get());
    g_gamma.uploaded = 0;
    g_gamma.uploads = 0;
  }
  const bool upload = !banjo::renut_gpu::GammaUploadOnceOn() || g_gamma.uploaded != version || g_gamma.uploads < 300;
  if (upload) {
    ++g_gamma.uploads;
    UploadAllocation staging = s.uploads[s.frame].Allocate(1024 * 4, 512);
    if (!staging)
      return;
    auto *texels = static_cast<uint8_t *>(staging.cpu);
    const auto level = [](uint16_t entry) {
      return uint8_t((std::min<uint32_t>(entry, 1023u) * 510u + 1023u) / 2046u);
    };
    for (uint32_t i = 0; i < 1024; ++i) {
      texels[i * 4 + 0] = level(ramp[i]);
      texels[i * 4 + 1] = level(ramp[1024 + i]);
      texels[i * 4 + 2] = level(ramp[2048 + i]);
      texels[i * 4 + 3] = 255;
    }
    plume::RenderCommandList *cmd = s.command_list;
    cmd->barriers(plume::RenderBarrierStage::COPY,
                  plume::RenderTextureBarrier(g_gamma.texture.get(), plume::RenderTextureLayout::COPY_DEST));
    cmd->copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(g_gamma.texture.get(), 0, 0),
                           plume::RenderTextureCopyLocation::PlacedFootprint(staging.ref.ref, kFormat, 1024, 1, 1, 1024,
                                                                             staging.ref.offset),
                           0, 0, 0, nullptr);
    cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                  plume::RenderTextureBarrier(g_gamma.texture.get(), plume::RenderTextureLayout::SHADER_READ));
    if (REXCVAR_GET(vivapinata_present_lut))
      UploadGammaLutLocked(s, ramp, version);
    if (g_gamma.uploaded != version) {
      REXLOG_INFO("[renut] game gamma ramp applied (banjo_renut_game_gamma): [0]={}/{}/{} [64]={}/{}/{} [128]={}/{}/{} "
                  "[255]={}/{}/{} (of 1024)", ramp[0], ramp[1024], ramp[2048], ramp[256], ramp[1280], ramp[2304], ramp[512],
                  ramp[1536], ramp[2560], ramp[1023], ramp[2047], ramp[3071]);
    }
    g_gamma.uploaded = version;
  }
  g_gamma.param = std::bit_cast<float>(g_gamma.slot);
  if (g_gamma.identity_version != version) {
    g_gamma.identity_version = version;
    const auto level = [](uint32_t entry) { return (std::min<uint32_t>(entry, 1023u) * 510u + 1023u) / 2046u; };
    bool identity = true;
    for (uint32_t i = 0; i < 3 * 1024 && identity; ++i)
      identity = level(ramp[i]) == level(i % 1024);
    g_gamma.identity = identity;
  }
}

struct ScanOutPlan {
  FrameFit fit;
  UtilityPush push{};
  plume::RenderPipeline *pipeline = nullptr;
  bool lut = false;
};

ScanOutPlan PlanScanOut(VideoState &s, const PresentImage &image, uint32_t out_w, uint32_t out_h) {
  ScanOutPlan plan;
  const uint32_t src_w = image.source_width ? image.source_width : image.width;
  const uint32_t src_h = image.source_height ? image.source_height : image.height;
  plan.fit = FitFrame(out_w, out_h, src_w, src_h);
  const FrameFit &fit = plan.fit;
  const plume::RenderViewport &vp = fit.viewport;
  UtilityPush &push = plan.push;
  const float frame_u = image.width ? float(src_w) / float(image.width) : 1.0f;
  const float frame_v = image.height ? float(src_h) / float(image.height) : 1.0f;
  push.scale[0] = frame_u * fit.visible[0];
  push.scale[1] = frame_v * fit.visible[1];
  push.translate[0] = frame_u * (1.0f - fit.visible[0]) * 0.5f;
  push.translate[1] = frame_v * (1.0f - fit.visible[1]) * 0.5f;
  push.texture_index = image.descriptor;
  push.sampler_index = kLinearClampSamplerSlot;
  if (banjo::renut_gpu::PresentTexelLoadOn() && image.width == src_w && image.height == src_h && vp.x == 0.0f &&
      vp.y == 0.0f && vp.width == float(src_w) && vp.height == float(src_h) && fit.visible[0] == 1.0f &&
      fit.visible[1] == 1.0f)
    push.sampler_index = UINT32_MAX;
  push.param0 = image.gamma > 0.0f ? image.gamma : s.output_gamma;
  if (push.param0 == 1.0f && !banjo::renut_gpu::PresentNoPowOn())
    push.param0 = -1.0f;
  push.param1 = image.gamma > 0.0f ? 0.0f : g_gamma.param;
  if (push.param1 != 0.0f && g_gamma.identity && sasrt::gpu_round::On(sasrt::gpu_round::kIdentityRamp)) {
    push.param1 = std::bit_cast<float>(1u);
    sasrt::gpu_round::Count(sasrt::gpu_round::kIdentityRamp);
  }
  plan.pipeline = s.present_pipeline.get();
  const uint32_t ramp_bits = std::bit_cast<uint32_t>(push.param1);
  if (s.present_lut_pipeline && PresentLutOn() && !g_scanout_force_plain && image.unorm8 && push.sampler_index == UINT32_MAX &&
      push.param0 == 1.0f && ramp_bits > 1u && ramp_bits == g_gamma.slot && g_gamma.lut_version != 0 &&
      g_gamma.lut_version == g_gamma.uploaded && g_gamma.lut_slot != kInvalidDescriptor) {
    plan.pipeline = s.present_lut_pipeline.get();
    push.param1 = std::bit_cast<float>(g_gamma.lut_slot);
    plan.lut = true;
  }
  return plan;
}

void PrepareScanOutSource(VideoState &s, const PresentImage &image, bool compute) {
  plume::RenderCommandList *cmd = s.command_list;
#if defined(PLUME_DEKO3D)
  if (IsDeko3D())
    banjo::renut_gpu::deko3d::TraceFrameBoundary();
#endif
  if (compute || (image.layout && *image.layout != plume::RenderTextureLayout::SHADER_READ)) {
    cmd->barriers(compute ? plume::RenderBarrierStage::COMPUTE : plume::RenderBarrierStage::GRAPHICS,
                  plume::RenderTextureBarrier(image.texture, plume::RenderTextureLayout::SHADER_READ));
    if (image.layout)
      *image.layout = plume::RenderTextureLayout::SHADER_READ;
  }
}

void NoteLutScanOut() {
  static uint64_t lut_scans = 0, logged = 0;
  if (++lut_scans >= logged * 2 + 1) {
    logged = lut_scans;
    RGPU_INFO("[renut] scan-out through the gamma table (vivapinata_present_lut): {} frames", lut_scans);
  }
}

void RecordPlannedScanOut(VideoState &s, const PresentImage &image, const ScanOutPlan &plan) {
  plume::RenderCommandList *cmd = s.command_list;
  PrepareScanOutSource(s, image, false);
  const plume::RenderViewport &vp = plan.fit.viewport;
  cmd->setViewports(vp);
  cmd->setScissors(plume::RenderRect(int32_t(vp.x), int32_t(vp.y), int32_t(vp.x + vp.width),
                                     int32_t(vp.y + vp.height)));
  cmd->setGraphicsPipelineLayout(s.utility_layout.get());
  g_scanout_used_lut = plan.lut;
  if (plan.lut)
    NoteLutScanOut();
  cmd->setPipeline(plan.pipeline);
  cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
  cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);
  cmd->setGraphicsPushConstants(0, &plan.push, 0, sizeof(plan.push));
  cmd->drawInstanced(3, 1, 0, 0);
}

void RecordScanOut(VideoState &s, const PresentImage &image, uint32_t out_w, uint32_t out_h) {
  RecordPlannedScanOut(s, image, PlanScanOut(s, image, out_w, out_h));
}

#if defined(PLUME_DEKO3D)
std::chrono::steady_clock::time_point g_present_check_next{};

bool ComputeScanOutLocked(VideoState &s, const PresentImage &image, const ScanOutPlan &plan, uint32_t image_index,
                          plume::RenderTexture *back, uint32_t out_w, uint32_t out_h) {
  if (!s.present_cs_pipeline || !plan.lut || !SsasrPresentComputeOn() ||
      banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) == 337)
    return false;
  const uint32_t src_w = image.source_width ? image.source_width : image.width;
  const uint32_t src_h = image.source_height ? image.source_height : image.height;
  const plume::RenderViewport &vp = plan.fit.viewport;
  if (src_w != out_w || src_h != out_h || vp.x != 0.0f || vp.y != 0.0f || vp.width != float(out_w) ||
      vp.height != float(out_h) || plan.push.sampler_index != UINT32_MAX)
    return false;
  if (s.present_cs_image_slots.size() <= image_index) {
    s.present_cs_image_slots.resize(image_index + 1, kInvalidDescriptor);
    s.present_cs_image_written.resize(image_index + 1, false);
  }
  uint32_t &slot = s.present_cs_image_slots[image_index];
  if (slot == kInvalidDescriptor) {
    slot = Video::AllocateTextureSlotLocked();
    if (slot == kInvalidDescriptor)
      return false;
  }
  if (!s.present_cs_image_written[image_index]) {
    plume::Deko3DSetStorageImage(s.texture_set.get(), slot, back);
    s.present_cs_image_written[image_index] = true;
  }
  const uint32_t f = s.frame;
  if (s.present_cs_table_version[f] != g_gamma.lut_version) {
    void *words = s.present_cs_table[f]->map();
    if (!words)
      return false;
    std::memcpy(words, g_gamma.lut_words, sizeof(g_gamma.lut_words));
    s.present_cs_table[f]->unmap();
    s.present_cs_table_version[f] = g_gamma.lut_version;
  }
  plume::RenderCommandList *cmd = s.command_list;
  PrepareScanOutSource(s, image, true);
  cmd->barriers(plume::RenderBarrierStage::COMPUTE,
                plume::RenderTextureBarrier(back, plume::RenderTextureLayout::GENERAL));
  cmd->setComputePipelineLayout(s.present_cs_layout.get());
  cmd->setPipeline(s.present_cs_pipeline.get());
  cmd->setComputeDescriptorSet(s.texture_set.get(), 0);
  cmd->setComputeDescriptorSet(s.present_cs_table_set[f].get(), 1);
  banjo::renut_gpu::record::BindComputeImage(cmd, 0, s.texture_set.get(), slot);
  uint32_t push[8] = {image.descriptor, out_w, out_h, 0, 0, 0, 0, 0};
  cmd->setComputePushConstants(0, push, 0, sizeof(push));
  cmd->dispatch((out_w + 63) / 64, (out_h + 63) / 64, 1);
  g_scanout_used_lut = true;
  NoteLutScanOut();
  static uint64_t computed = 0, logged = 0;
  if (++computed >= logged * 2 + 1) {
    logged = computed;
    RGPU_INFO("[ssasr] scan-out by the compute engine (ssasr_present_compute): {} frames", computed);
  }

  static const bool check = SsasrPresentComputeCheckOn();
  if (check && s.present_check_slot < 0) {
    const auto now = std::chrono::steady_clock::now();
    if (now >= g_present_check_next) {
      g_present_check_next = now + std::chrono::seconds(10);
      if (!s.present_check_target || s.present_check_width != out_w || s.present_check_height != out_h) {
        s.present_check_framebuffer.reset();
        s.present_check_target.reset();
        s.present_check_readback[0].reset();
        s.present_check_readback[1].reset();
        plume::RenderTextureDesc desc =
            plume::RenderTextureDesc::Texture2D(out_w, out_h, 1, plume::RenderFormat::R8G8B8A8_UNORM);
        desc.flags |= plume::RenderTextureFlag::RENDER_TARGET;
        s.present_check_target = s.device->createTexture(desc);
        const plume::RenderTexture *attachment = s.present_check_target.get();
        if (attachment)
          s.present_check_framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(&attachment, 1));
        s.present_check_row = (out_w + 63) & ~63u;
        for (auto &r : s.present_check_readback)
          r = s.device->createBuffer(plume::RenderBufferDesc::ReadbackBuffer(uint64_t(s.present_check_row) * out_h * 4));
        s.present_check_width = out_w;
        s.present_check_height = out_h;
      }
      if (s.present_check_framebuffer && s.present_check_readback[0] && s.present_check_readback[1]) {
        constexpr plume::RenderFormat kFormat = plume::RenderFormat::R8G8B8A8_UNORM;
        cmd->barriers(plume::RenderBarrierStage::COPY | plume::RenderBarrierStage::COMPUTE,
                      plume::RenderTextureBarrier(back, plume::RenderTextureLayout::COPY_SOURCE));
        cmd->copyTextureRegion(plume::RenderTextureCopyLocation::PlacedFootprint(s.present_check_readback[0].get(), kFormat,
                                                                                 out_w, out_h, 1, s.present_check_row),
                               plume::RenderTextureCopyLocation::Subresource(back));
        cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                      plume::RenderTextureBarrier(s.present_check_target.get(), plume::RenderTextureLayout::COLOR_WRITE));
        cmd->setFramebuffer(s.present_check_framebuffer.get());
        RecordPlannedScanOut(s, image, plan);
        cmd->setFramebuffer(nullptr);
        cmd->barriers(plume::RenderBarrierStage::COPY,
                      plume::RenderTextureBarrier(s.present_check_target.get(), plume::RenderTextureLayout::COPY_SOURCE));
        cmd->copyTextureRegion(plume::RenderTextureCopyLocation::PlacedFootprint(s.present_check_readback[1].get(), kFormat,
                                                                                 out_w, out_h, 1, s.present_check_row),
                               plume::RenderTextureCopyLocation::Subresource(s.present_check_target.get()));
        cmd->barriers(plume::RenderBarrierStage::COPY | plume::RenderBarrierStage::GRAPHICS,
                      plume::RenderTextureBarrier(back, plume::RenderTextureLayout::COLOR_WRITE));
        s.present_check_slot = int(s.frame);
      }
    }
  }
  return true;
}
#endif

struct FrameCapture {
  std::mutex mutex;
  std::condition_variable cv;
  std::atomic<uint64_t> requested{0};
  uint64_t served = 0;
  bool ok = false;
  rex::ui::RawImage image;
  std::unique_ptr<plume::RenderTexture> target;
  std::unique_ptr<plume::RenderFramebuffer> framebuffer;
  std::unique_ptr<plume::RenderBuffer> readback;
  uint32_t width = 0, height = 0, row_texels = 0;
  uint64_t served_render = 0;
};
FrameCapture g_capture;

constexpr plume::RenderFormat kCaptureFormat = plume::RenderFormat::B8G8R8A8_UNORM;

bool CaptureFrameLocked(VideoState &s, const PresentImage &image, rex::ui::RawImage &out) {
  const uint32_t w = image.source_width ? image.source_width : image.width;
  const uint32_t h = image.source_height ? image.source_height : image.height;
  if (!w || !h || !Video::EnsureCommandListLocked())
    return false;
  FrameCapture &c = g_capture;
  if (!c.target || c.width != w || c.height != h) {
    c.framebuffer.reset();
    c.target.reset();
    c.readback.reset();
    plume::RenderTextureDesc desc = plume::RenderTextureDesc::Texture2D(w, h, 1, kCaptureFormat);
    desc.flags |= plume::RenderTextureFlag::RENDER_TARGET;
    c.target = s.device->createTexture(desc);
    if (!c.target)
      return false;
    const plume::RenderTexture *attachment = c.target.get();
    c.framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(&attachment, 1));
    c.row_texels = (w + 63) & ~63u;
    c.readback = s.device->createBuffer(plume::RenderBufferDesc::ReadbackBuffer(uint64_t(c.row_texels) * h * 4));
    if (!c.framebuffer || !c.readback) {
      c.framebuffer.reset();
      c.target.reset();
      c.readback.reset();
      return false;
    }
    c.width = w;
    c.height = h;
  }
  plume::RenderCommandList *cmd = s.command_list;
  bool raw = false;
  bool raw_rgba = false;
#if defined(PLUME_DEKO3D)
  if (REXCVAR_GET(banjo_renut_capture_raw) && IsDeko3D()) {
    const auto *t = static_cast<const plume::Deko3DTexture *>(image.texture);
    if (t && t->valid) {
      switch (t->desc.format) {
      case plume::RenderFormat::R8G8B8A8_TYPELESS:
      case plume::RenderFormat::R8G8B8A8_UNORM:
        raw = raw_rgba = true;
        break;
      case plume::RenderFormat::B8G8R8A8_UNORM:
        raw = true;
        break;
      default:
        break;
      }
    }
    static int logged = 0;
    if (t && logged++ < 4)
      RGPU_INFO("banjo_renut_capture_raw: frame texture {}x{} format {}{}", t->desc.width, t->desc.height,
                int(t->desc.format), raw ? "" : ": not 8-bit RGBA or BGRA, the scan-out is captured");
  }
#endif
  if (raw) {
    cmd->barriers(plume::RenderBarrierStage::COPY,
                  plume::RenderTextureBarrier(image.texture, plume::RenderTextureLayout::COPY_SOURCE));
    if (image.layout)
      *image.layout = plume::RenderTextureLayout::COPY_SOURCE;
    const plume::RenderBox box(0, 0, int32_t(w), int32_t(h));
    cmd->copyTextureRegion(
        plume::RenderTextureCopyLocation::PlacedFootprint(c.readback.get(), kCaptureFormat, w, h, 1, c.row_texels),
        plume::RenderTextureCopyLocation::Subresource(image.texture), 0, 0, 0, &box);
  } else {
  cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                plume::RenderTextureBarrier(c.target.get(), plume::RenderTextureLayout::COLOR_WRITE));
  cmd->setFramebuffer(c.framebuffer.get());
  RecordScanOut(s, image, w, h);
  cmd->setFramebuffer(nullptr);
  cmd->barriers(plume::RenderBarrierStage::COPY,
                plume::RenderTextureBarrier(c.target.get(), plume::RenderTextureLayout::COPY_SOURCE));
  cmd->copyTextureRegion(
      plume::RenderTextureCopyLocation::PlacedFootprint(c.readback.get(), kCaptureFormat, w, h, 1, c.row_texels),
      plume::RenderTextureCopyLocation::Subresource(c.target.get()));
  }
  detail::SubmitAndWaitLocked(s);
  const auto *data = static_cast<const uint8_t *>(c.readback->map());
  if (!data)
    return false;
  out.width = w;
  out.height = h;
  out.stride = size_t(w) * 4;
  out.data.resize(size_t(w) * h * 4);
  for (uint32_t y = 0; y < h; ++y) {
    const uint8_t *row = data + size_t(y) * c.row_texels * 4;
    uint8_t *dest = out.data.data() + size_t(y) * w * 4;
    const uint32_t r = raw_rgba ? 0 : 2, b = raw_rgba ? 2 : 0;
    for (uint32_t x = 0; x < w; ++x) {
      dest[x * 4 + 0] = row[x * 4 + r];
      dest[x * 4 + 1] = row[x * 4 + 1];
      dest[x * 4 + 2] = row[x * 4 + b];
      dest[x * 4 + 3] = 0xFF;
    }
  }
  c.readback->unmap();
  if (!raw && g_scanout_used_lut && REXCVAR_GET(vivapinata_present_lut_check) && Video::EnsureCommandListLocked()) {
    plume::RenderCommandList *check = s.command_list;
    check->barriers(plume::RenderBarrierStage::GRAPHICS,
                    plume::RenderTextureBarrier(c.target.get(), plume::RenderTextureLayout::COLOR_WRITE));
    check->setFramebuffer(c.framebuffer.get());
    g_scanout_force_plain = true;
    RecordScanOut(s, image, w, h);
    g_scanout_force_plain = false;
    check->setFramebuffer(nullptr);
    check->barriers(plume::RenderBarrierStage::COPY,
                    plume::RenderTextureBarrier(c.target.get(), plume::RenderTextureLayout::COPY_SOURCE));
    check->copyTextureRegion(
        plume::RenderTextureCopyLocation::PlacedFootprint(c.readback.get(), kCaptureFormat, w, h, 1, c.row_texels),
        plume::RenderTextureCopyLocation::Subresource(c.target.get()));
    detail::SubmitAndWaitLocked(s);
    if (const auto *plain = static_cast<const uint8_t *>(c.readback->map())) {
      uint64_t differ = 0;
      int largest = 0;
      for (uint32_t y = 0; y < h; ++y) {
        const uint8_t *row = plain + size_t(y) * c.row_texels * 4;
        const uint8_t *lut = out.data.data() + size_t(y) * w * 4;
        for (uint32_t x = 0; x < w; ++x) {
          const int d[3] = {row[x * 4 + 2] - lut[x * 4 + 0], row[x * 4 + 1] - lut[x * 4 + 1], row[x * 4 + 0] - lut[x * 4 + 2]};
          if (d[0] || d[1] || d[2]) {
            ++differ;
            for (int k : d)
              largest = std::max(largest, std::abs(k));
          }
        }
      }
      c.readback->unmap();
      RGPU_INFO("[renut] gamma table check (vivapinata_present_lut_check): {} of {} pixels differ from the plain "
                "scan-out (largest {} levels)", differ, uint64_t(w) * h, largest);
    }
  }
  return true;
}

std::filesystem::path g_s4_scanout_file;

void ServeCaptureLocked(VideoState &s, const PresentImage *image) {
  FrameCapture &c = g_capture;
  if (!g_s4_scanout_file.empty() && image && image->texture && image->descriptor != kInvalidDescriptor) [[unlikely]] {
    rex::ui::RawImage out;
    const bool ok = CaptureFrameLocked(s, *image, out);
    if (ok) {
      const std::string head = fmt::format("S4SCAN1 width {} height {} stride {} format RGBX8 (scanned out, gamma ramp {})\n",
                                           out.width, out.height, out.stride, g_gamma.param != 0.0f ? "applied" : "not applied");
      std::vector<uint8_t> bytes(head.begin(), head.end());
      bytes.insert(bytes.end(), out.data.begin(), out.data.end());
      S4QueueFile(g_s4_scanout_file, std::move(bytes));
    }
    REXLOG_INFO("[capture] scanned-out picture {}: {}", ok ? "read" : "NOT read", g_s4_scanout_file.string());
    g_s4_scanout_file.clear();
  }
  const uint64_t requested = c.requested.load(std::memory_order_acquire);
  if (requested == c.served_render || !image || !image->texture || image->descriptor == kInvalidDescriptor)
    return;
  rex::ui::RawImage out;
  const bool ok = CaptureFrameLocked(s, *image, out);
  c.served_render = requested;
  {
    std::lock_guard lock(c.mutex);
    c.image = std::move(out);
    c.ok = ok;
    c.served = requested;
  }
  c.cv.notify_all();
}

bool DiagTextureImageLocked(PresentImage &out) {
  struct Item {
    u32 va;
    float gamma;
  };
  static const std::vector<Item> items = [] {
    std::vector<Item> list;
    const std::string v = REXCVAR_GET(banjo_renut_diag_show_texture);
    const float default_gamma = float(REXCVAR_GET(banjo_renut_diag_show_gamma));
    size_t at = 0;
    while (at < v.size() && list.size() < 64) {
      size_t end = v.find(',', at);
      if (end == std::string::npos)
        end = v.size();
      const std::string item = v.substr(at, end - at);
      at = end + 1;
      const size_t g = item.find('@');
      const u32 va = u32(std::strtoul(item.substr(0, g).c_str(), nullptr, 16));
      float gamma = g == std::string::npos ? default_gamma : float(std::atof(item.substr(g + 1).c_str()));
      if (!(gamma > 0.0f) || gamma > 1000.0f)
        gamma = default_gamma;
      if (va)
        list.push_back({va, gamma});
    }
    return list;
  }();
#if !defined(__SWITCH__)
  const u32 live_va = ::banjo::renut_gpu::g_diag_live.show_va;
#else
  constexpr u32 live_va = 0;
#endif
  if (items.empty() && !live_va)
    return false;
  u32 va = live_va ? live_va : items[0].va;
#if !defined(__SWITCH__)
  float gamma = live_va ? ::banjo::renut_gpu::g_diag_live.show_gamma : items[0].gamma;
#else
  float gamma = items[0].gamma;
#endif
  if (items.size() > 1 && !live_va) {
    static const auto start = std::chrono::steady_clock::now();
    static const int64_t period = std::clamp<int64_t>(REXCVAR_GET(banjo_renut_diag_show_cycle_s), 1, 3600);
    const int64_t turn =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - start).count() / period;
    const int64_t index = turn % int64_t(items.size() + 1) - 1;
    static int64_t logged = -2;
    if (index != logged) {
      logged = index;
      if (index < 0)
        RGPU_INFO("[showtex] turn {}: the frame", turn);
      else
        RGPU_INFO("[showtex] turn {}: texture {:08X} at gamma {}", turn, items[size_t(index)].va,
                  items[size_t(index)].gamma);
    }
    if (index < 0)
      return false;
    va = items[size_t(index)].va;
    gamma = items[size_t(index)].gamma;
  }
  HostTexture *t = FindHostTextureLocked(va);
  if (!t || !t->texture || t->slot == UINT32_MAX || t->slot == kInvalidDescriptor ||
      t->dimension != TextureDimension::Tex2D || t->stacked)
    return false;
  out.texture = t->texture.get();
  out.layout = &t->layout;
  out.descriptor = t->slot;
  out.width = t->alloc_width;
  out.height = t->alloc_height;
  out.gamma = gamma;
  return true;
}

struct StagePresentArgs {
  plume::RenderSwapChain *swap_chain;
  uint32_t image_index, pad;
  plume::RenderCommandSemaphore *wait;
  std::atomic<bool> *resize_requested;
  plume::RenderCommandFence *fence;
};
void StagePresentCall(const void *a);
uint64_t g_last_present_call = 0;
bool g_present_staged = false;
bool g_keyboard_presentation_paused = false;

bool PresentCpuAcquireOn() {
#if defined(PLUME_DEKO3D)
  static const bool on = REXCVAR_GET(renut_present_cpu_acquire);
  return on && IsDeko3D() && banjo::renut_gpu::g_ab_off_plain != 488;
#else
  return false;
#endif
}
std::atomic<uint64_t> g_present_waits_presents{0}, g_present_waits_cpu{0}, g_present_wait_last_us{0},
    g_present_wait_kicks_us{0}, g_present_wait_acquire_us{0};
uint64_t MicrosBetween(std::chrono::steady_clock::time_point a, std::chrono::steady_clock::time_point b) {
  return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(b - a).count());
}

#if defined(RENUT_LSFG)
struct LsfgTarget {
  std::unique_ptr<plume::RenderTexture> texture;
  std::unique_ptr<plume::RenderFramebuffer> framebuffer;
  uint32_t width = 0, height = 0;
  plume::RenderFormat format = plume::RenderFormat::UNKNOWN;
};
LsfgTarget g_lsfg_target;
struct StageLsfgArgs {
  plume::Deko3DSwapChain *swap_chain;
  const DkImage *image;
  plume::RenderCommandFence *fence;
};
void StageLsfgCall(const void *a);

void PresentGeneratedLocked(VideoState &s, const PresentImage &image) {
  banjo::renut_gpu::record::WaitStageCall(g_last_present_call);
  g_last_present_call = 0;
  const uint32_t out_w = s.swap_chain->getWidth(), out_h = s.swap_chain->getHeight();
  const plume::RenderFormat format = static_cast<const plume::Deko3DTexture *>(s.swap_chain->getTexture(0))->desc.format;
  LsfgTarget &t = g_lsfg_target;
  if (!t.texture || t.width != out_w || t.height != out_h || t.format != format) {
    t.framebuffer.reset();
    t.texture.reset();
    plume::RenderTextureDesc desc = plume::RenderTextureDesc::Texture2D(out_w, out_h, 1, format);
    desc.flags |= plume::RenderTextureFlag::RENDER_TARGET | plume::RenderTextureFlag::NO_COMPRESSION;
    t.texture = s.device->createTexture(desc);
    const plume::RenderTexture *attachment = t.texture.get();
    t.framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(&attachment, 1));
    t.width = out_w;
    t.height = out_h;
    t.format = format;
  }
  if (!Video::EnsureCommandListLocked())
    return;
  static const uint32_t kProfileLabel = gpu_profile::Label("present and overlays");
  gpu_profile::Mark(s, kProfileLabel);
  plume::RenderCommandList *cmd = s.command_list;
  cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                plume::RenderTextureBarrier(t.texture.get(), plume::RenderTextureLayout::COLOR_WRITE));
  cmd->setFramebuffer(t.framebuffer.get());
  const ScanOutPlan plan = PlanScanOut(s, image, out_w, out_h);
  const FrameFit &fit = plan.fit;
  const bool covers = fit.viewport.x <= 0.0f && fit.viewport.y <= 0.0f &&
                      fit.viewport.x + fit.viewport.width >= float(out_w) &&
                      fit.viewport.y + fit.viewport.height >= float(out_h);
  if (!covers)
    cmd->clearColor(0, plume::RenderColor(0.0f, 0.0f, 0.0f, 1.0f));
  RecordPlannedScanOut(s, image, plan);
  cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(out_w), float(out_h)));
  cmd->setScissors(plume::RenderRect(0, 0, int32_t(out_w), int32_t(out_h)));
  if (s.overlay_hook)
    s.overlay_hook(cmd, t.framebuffer.get(), out_w, out_h);
  overlay::DrawLocked(cmd, out_w, out_h);
  cmd->setFramebuffer(nullptr);
  cmd->barriers(plume::RenderBarrierStage::COPY,
                plume::RenderTextureBarrier(t.texture.get(), plume::RenderTextureLayout::COPY_SOURCE));
  detail::SubmitAndAdvance(s, nullptr, nullptr);
  const uint32_t submitted = (s.frame + kFramesInFlight - 1) % kFramesInFlight;
  auto *swap = static_cast<plume::Deko3DSwapChain *>(s.swap_chain.get());
  const DkImage *dk_image = &static_cast<plume::Deko3DTexture *>(t.texture.get())->image;
  if (detail::SubmitWasStaged(submitted)) {
    StageLsfgArgs args{swap, dk_image, s.fences[submitted].get()};
    g_last_present_call = banjo::renut_gpu::record::StageCall(&StageLsfgCall, &args, sizeof(args));
    banjo::renut_gpu::record::Hand();
    g_present_staged = true;
    return;
  }
  lsfg_present::SubmitFrame(swap, *dk_image);
}
#endif

void PresentLocked(VideoState &s, const PresentImage *image) {
  g_present_staged = false;
  ReportDeviceLost(s.device.get());
  if (g_keyboard_presentation_paused) {
    if (s.list_open)
      detail::SubmitAndAdvance(s, nullptr, nullptr);
    return;
  }
  PresentImage diag_image;
  if (image && DiagTextureImageLocked(diag_image))
    image = &diag_image;
  ApplyVsync(s);
  if (s.swap_chain->needsResize() || s.resize_requested.exchange(false, std::memory_order_acq_rel))
    RebuildSwapChain(s);
  PrepareGameGammaLocked(s);
  ServeCaptureLocked(s, image);
  if (s.swap_framebuffers.empty()) {
    if (s.list_open)
      detail::SubmitAndAdvance(s, nullptr, nullptr);
    return;
  }

#if defined(RENUT_LSFG)
  {
    const bool has_image = image && image->texture && image->descriptor != kInvalidDescriptor;
    if (has_image && IsDeko3D() && lsfg_present::Planned(false, s.swap_chain->getTextureCount())) {
      PresentGeneratedLocked(s, *image);
      return;
    }
    if (lsfg_present::Active()) {
      banjo::renut_gpu::record::WaitStageCall(g_last_present_call);
      g_last_present_call = 0;
      lsfg_present::Drain();
    }
  }
#endif
  plume::RenderCommandSemaphore *acquire = s.acquire_semaphores[s.frame].get();
  uint32_t image_index = 0;
  const bool cpu_acquire = PresentCpuAcquireOn();
  const auto t0 = std::chrono::steady_clock::now();
  banjo::renut_gpu::record::WaitStageCall(g_last_present_call);
  g_last_present_call = 0;
  const auto t1 = std::chrono::steady_clock::now();
  if (!cpu_acquire)
    detail::WaitStagedKicksLocked();
  const auto t2 = std::chrono::steady_clock::now();
  auto acquire_image = [&] {
    render_thread::WaitScope wait;
#if defined(PLUME_DEKO3D)
    if (cpu_acquire)
      return plume::Deko3DAcquireImageOnCpu(s.swap_chain.get(), acquire, &image_index);
#endif
    return s.swap_chain->acquireTexture(acquire, &image_index);
  };
  const bool acquired = acquire_image();
  g_present_waits_presents.fetch_add(1, std::memory_order_relaxed);
  if (cpu_acquire)
    g_present_waits_cpu.fetch_add(1, std::memory_order_relaxed);
  g_present_wait_last_us.fetch_add(MicrosBetween(t0, t1), std::memory_order_relaxed);
  g_present_wait_kicks_us.fetch_add(MicrosBetween(t1, t2), std::memory_order_relaxed);
  g_present_wait_acquire_us.fetch_add(MicrosBetween(t2, std::chrono::steady_clock::now()), std::memory_order_relaxed);
  if (!acquired) {
    RebuildSwapChain(s);
    acquire = s.acquire_semaphores[s.frame].get();
    if (s.swap_framebuffers.empty() || !acquire_image()) {
      if (s.list_open)
        detail::SubmitAndAdvance(s, nullptr, nullptr);
      return;
    }
  }

  if (!Video::EnsureCommandListLocked())
    return;
  static const uint32_t kProfileLabel = gpu_profile::Label("present and overlays");
  gpu_profile::Mark(s, kProfileLabel);
  plume::RenderCommandList *cmd = s.command_list;
  plume::RenderTexture *back = s.swap_chain->getTexture(image_index);
  plume::RenderFramebuffer *back_fb = s.swap_framebuffers[image_index].get();
  const uint32_t out_w = s.swap_chain->getWidth();
  const uint32_t out_h = s.swap_chain->getHeight();

  const bool scan_out = image && image->texture && image->descriptor != kInvalidDescriptor;
  bool covers = false;
  ScanOutPlan plan;
  bool computed = false;
  if (scan_out) {
    plan = PlanScanOut(s, *image, out_w, out_h);
    const FrameFit &fit = plan.fit;
    covers = fit.viewport.x <= 0.0f && fit.viewport.y <= 0.0f && fit.viewport.x + fit.viewport.width >= float(out_w) &&
             fit.viewport.y + fit.viewport.height >= float(out_h);
#if defined(PLUME_DEKO3D)
    if (covers && plan.lut && IsDeko3D())
      computed = ComputeScanOutLocked(s, *image, plan, image_index, back, out_w, out_h);
#endif
  }
  cmd->barriers(computed ? plume::RenderBarrierStage::GRAPHICS | plume::RenderBarrierStage::COMPUTE
                         : plume::RenderBarrierStages(plume::RenderBarrierStage::GRAPHICS),
                plume::RenderTextureBarrier(back, plume::RenderTextureLayout::COLOR_WRITE));
  cmd->setFramebuffer(back_fb);
  if (!covers)
    cmd->clearColor(0, plume::RenderColor(0.0f, 0.0f, 0.0f, 1.0f));

  if (scan_out && !computed)
    RecordPlannedScanOut(s, *image, plan);
  static const uint32_t kProfileOverlayLabel = gpu_profile::Label("present: overlays and after");
  gpu_profile::Mark(s, kProfileOverlayLabel);

  cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(out_w), float(out_h)));
  cmd->setScissors(plume::RenderRect(0, 0, int32_t(out_w), int32_t(out_h)));
  if (s.overlay_hook)
    s.overlay_hook(cmd, back_fb, out_w, out_h);
  overlay::DrawLocked(cmd, out_w, out_h);

  cmd->setFramebuffer(nullptr);
  cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                plume::RenderTextureBarrier(back, plume::RenderTextureLayout::PRESENT));

  plume::RenderCommandSemaphore *present_semaphore = s.present_semaphores[image_index].get();
  detail::SubmitAndAdvance(s, acquire, present_semaphore);
  const uint32_t submitted = (s.frame + kFramesInFlight - 1) % kFramesInFlight;
  if (detail::SubmitWasStaged(submitted)) {
    StagePresentArgs args{s.swap_chain.get(), image_index, 0, present_semaphore, &s.resize_requested,
                          s.fences[submitted].get()};
    g_last_present_call = banjo::renut_gpu::record::StageCall(&StagePresentCall, &args, sizeof(args));
    banjo::renut_gpu::record::Hand();
    g_present_staged = true;
    return;
  }
  plume::RenderCommandSemaphore *waits[] = {present_semaphore};
  bool presented;
  {
    render_thread::WaitScope wait;
    presented = s.swap_chain->present(image_index, waits, 1);
  }
  if (!presented)
    s.resize_requested.store(true, std::memory_order_release);
}

}

#if defined(__SWITCH__) && defined(PLUME_DEKO3D)
extern "C" void RexSwitchKeyboardPausePresentation(bool paused) {
  static const bool on = REXCVAR_GET(renut_keyboard_pause_present);
  if (!on)
    return;
  auto &s = State();
  std::lock_guard lock(s.mutex);
  if (!s.host_ready || !IsDeko3D() || !s.swap_chain || g_keyboard_presentation_paused == paused)
    return;
  g_keyboard_presentation_paused = paused;
  if (paused) {
    banjo::renut_gpu::record::WaitStageCall(g_last_present_call);
    g_last_present_call = 0;
    plume::RenderWindow window = s.swap_chain->getWindow();
    if (window || GetNativeRenderWindow(window))
      RexSwitchPerfPresentQuiesce(window);
  }
  RGPU_INFO("[renut] Switch keyboard: presentation {} (port 717)", paused ? "paused" : "resumed");
}
#endif

void S4RequestScanOutLocked(const std::filesystem::path &file) {
  g_s4_scanout_file = file;
}

std::string S4GammaRampText() {
  std::array<uint16_t, 3 * 1024> ramp;
  uint32_t version;
  {
    std::lock_guard lock(g_gamma.mutex);
    ramp = g_gamma.ramp;
    version = g_gamma.version;
  }
  std::string out = fmt::format("version {} (0: the game loaded none), applied {} (banjo_renut_game_gamma {}), identity {}\n"
                                "entry red green blue (of 1024, by 10-bit value)\n",
                                version, g_gamma.param != 0.0f, REXCVAR_GET(banjo_renut_game_gamma), g_gamma.identity);
  for (uint32_t i = 0; i < 1024; ++i)
    out += fmt::format("{} {} {} {}\n", i, ramp[i], ramp[1024 + i], ramp[2048 + i]);
  return out;
}

void detail::CompletePresentCheckLocked(VideoState &s, uint32_t slot) {
#if defined(PLUME_DEKO3D)
  if (s.present_check_slot != int(slot))
    return;
  s.present_check_slot = -1;
  const uint32_t w = s.present_check_width, h = s.present_check_height, row = s.present_check_row;
  const auto *a = static_cast<const uint8_t *>(s.present_check_readback[0]->map());
  const auto *b = a ? static_cast<const uint8_t *>(s.present_check_readback[1]->map()) : nullptr;
  if (!a || !b) {
    if (a)
      s.present_check_readback[0]->unmap();
    RGPU_WARN("[ssasr] compute scan-out check: a readback did not map");
    return;
  }
  uint64_t differ = 0;
  int largest = 0;
  uint32_t first_x = 0, first_y = 0;
  for (uint32_t y = 0; y < h; ++y) {
    const uint8_t *ra = a + size_t(y) * row * 4, *rb = b + size_t(y) * row * 4;
    if (std::memcmp(ra, rb, size_t(w) * 4) == 0)
      continue;
    for (uint32_t x = 0; x < w * 4; ++x) {
      if (ra[x] != rb[x]) {
        if (!differ++) {
          first_x = x / 4;
          first_y = y;
        }
        largest = std::max(largest, std::abs(int(ra[x]) - int(rb[x])));
      }
    }
  }
  s.present_check_readback[1]->unmap();
  s.present_check_readback[0]->unmap();
  static uint64_t checks = 0, bad = 0;
  ++checks;
  bad += differ != 0;
  if (differ)
    RGPU_WARN("[ssasr] compute scan-out check (ssasr_present_compute_check): {} bytes of {} differ from the pixel shader's "
              "(largest {} levels, first at {},{}); {} of {} checks differed",
              differ, uint64_t(w) * h * 4, largest, first_x, first_y, bad, checks);
  else
    RGPU_INFO("[ssasr] compute scan-out check (ssasr_present_compute_check): {}x{} the same, byte for byte ({} of {} checks "
              "differed)", w, h, bad, checks);
#else
  (void)s;
  (void)slot;
#endif
}

namespace {

constexpr int64_t kGuestStallMs = 100;

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

}

namespace {
constexpr uint32_t kPresentFences = 8;
struct PresentFence {
  uint64_t index = 0;
#if defined(PLUME_DEKO3D)
  plume::Deko3DFenceCopy fence;
#endif
};
std::mutex g_present_fence_mutex;
PresentFence g_present_fences[kPresentFences];
std::atomic<uint64_t> g_present_count{0};

void NotePresentFence(plume::RenderCommandFence *fence) {
  std::lock_guard fence_lock(g_present_fence_mutex);
  const uint64_t index = g_present_count.load(std::memory_order_relaxed) + 1;
  PresentFence &p = g_present_fences[index % kPresentFences];
  p.index = index;
#if defined(PLUME_DEKO3D)
  p.fence = plume::Deko3DCopyFence(fence);
#else
  (void)fence;
#endif
  g_present_count.store(index, std::memory_order_release);
}

#if defined(RENUT_LSFG)
void StageLsfgCall(const void *a) {
  StageLsfgArgs args;
  std::memcpy(&args, a, sizeof(args));
  lsfg_present::SubmitFrame(args.swap_chain, *args.image);
  NotePresentFence(args.fence);
}
#endif

void StagePresentCall(const void *a) {
  StagePresentArgs args;
  std::memcpy(&args, a, sizeof(args));
  plume::RenderCommandSemaphore *waits[] = {args.wait};
  if (!args.swap_chain->present(args.image_index, waits, 1))
    args.resize_requested->store(true, std::memory_order_release);
  NotePresentFence(args.fence);
}
}

std::string Video::PresentWaitReport() {
  const uint64_t presents = g_present_waits_presents.exchange(0, std::memory_order_relaxed);
  const uint64_t cpu = g_present_waits_cpu.exchange(0, std::memory_order_relaxed);
  const uint64_t last_us = g_present_wait_last_us.exchange(0, std::memory_order_relaxed);
  const uint64_t kicks_us = g_present_wait_kicks_us.exchange(0, std::memory_order_relaxed);
  const uint64_t acquire_us = g_present_wait_acquire_us.exchange(0, std::memory_order_relaxed);
  if (!presents)
    return {};
  return fmt::format("present waits (renut_present_cpu_acquire, A/B 488): {} presents ({} took the image on the CPU); "
                     "the render thread waited {:.1f} ms for the stage's last present, {:.1f} ms for the frame's kick "
                     "submits, {:.1f} ms in the acquire",
                     presents, cpu, double(last_us) / 1000.0, double(kicks_us) / 1000.0, double(acquire_us) / 1000.0);
}

uint64_t Video::PresentCount() {
  return g_present_count.load(std::memory_order_acquire);
}

int Video::PresentDone(uint64_t index) {
#if defined(PLUME_DEKO3D)
  if (!index || index > g_present_count.load(std::memory_order_acquire))
    return -1;
  plume::Deko3DFenceCopy fence;
  {
    std::lock_guard lock(g_present_fence_mutex);
    const PresentFence &p = g_present_fences[index % kPresentFences];
    if (p.index != index)
      return 1;
    fence = p.fence;
  }
  return plume::Deko3DFenceCopyDone(fence) ? 1 : 0;
#else
  (void)index;
  return -1;
#endif
}

void Video::NoteGameGamma(const uint8_t *ramp, bool piecewise) {
  if (!ramp || !REXCVAR_GET(banjo_renut_game_gamma))
    return;
  static uint8_t last_raw[3 * 256 * 2];
  static bool last_piecewise = false, last_valid = false;
  if (::ssasr::host50::On(23)) {
    if (last_valid && last_piecewise == piecewise && std::memcmp(last_raw, ramp, sizeof(last_raw)) == 0)
      return;
    std::memcpy(last_raw, ramp, sizeof(last_raw));
    last_piecewise = piecewise;
    last_valid = true;
  }
  const auto word = [ramp](uint32_t i) { return (uint32_t(ramp[i * 2]) << 8 | ramp[i * 2 + 1]) >> 6 & 0x3FF; };
  std::array<uint16_t, 3 * 1024> r;
  for (uint32_t c = 0; c < 3; ++c) {
    for (uint32_t i = 0; i < 1024; ++i) {
      r[c * 1024 + i] = piecewise ? uint16_t(std::min(word(c * 256 + (i >> 3) * 2) + word(c * 256 + (i >> 3) * 2 + 1) * (i & 7) / 8, 1023u))
                                  : uint16_t(word(c * 256 + (i * 255 + 511) / 1023));
    }
  }
  std::lock_guard lock(g_gamma.mutex);
  if (r != g_gamma.ramp || !g_gamma.version) {
    g_gamma.ramp = r;
    ++g_gamma.version;
  }
}

void Video::Present(const PresentImage *image) {
  auto &s = State();
  if (s.shutting_down.load(std::memory_order_acquire))
    return;
  std::lock_guard lock(s.mutex);
  if (!s.host_ready || s.shutting_down.load(std::memory_order_acquire))
    return;
  PresentLocked(s, image);
  s.last_guest_present_ms.store(NowMs(), std::memory_order_release);
  detail::LatencyTrimLocked(s);
  if (!g_present_staged && !g_keyboard_presentation_paused)
    NotePresentFence(s.fences[(s.frame + kFramesInFlight - 1) % kFramesInFlight].get());
}

void Video::PresentOverlayOnly() {
  auto &s = State();
  if (s.shutting_down.load(std::memory_order_acquire))
    return;
  const int64_t now = NowMs();
  if (s.guest_ready &&
      now - s.last_guest_present_ms.load(std::memory_order_acquire) < kGuestStallMs)
    return;
  std::unique_lock lock(s.mutex, std::try_to_lock);
  if (!lock.owns_lock() || !s.host_ready || s.shutting_down.load(std::memory_order_acquire) ||
      g_keyboard_presentation_paused)
    return;
  if (s.guest_ready && !banjo::renut_gpu::StallPresentOn() && !OverlayDrawer::HasLatest())
    return;
  PresentImage image =
      s.guest_ready && s.last_front_buffer ? FrontBufferImageLocked(s.last_front_buffer) : PresentImage{};
  if (image.texture && !banjo::renut_gpu::StallPresentOn() && !FrontBufferWrittenLocked(s.last_front_buffer))
    image = PresentImage{};
  PresentLocked(s, image.texture ? &image : nullptr);
}

bool CaptureFrame(rex::ui::RawImage &out, int timeout_ms) {
  FrameCapture &c = g_capture;
  std::unique_lock lock(c.mutex);
  const uint64_t ticket = c.requested.fetch_add(1, std::memory_order_acq_rel) + 1;
  if (!c.cv.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&] { return c.served >= ticket; }) || !c.ok)
    return false;
  out = c.image;
  return true;
}

}
