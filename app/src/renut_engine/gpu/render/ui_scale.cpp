#include "renut_engine/gpu/render/ui_scale.h"

#include <memory>
#include <unordered_map>

#include <plume_render_interface.h>
#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>

#include "renut_engine/gpu/banjo_renut_record.h"
#endif

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/gpu_profile.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/render/bound_textures.h"
#include "renut_engine/gpu/render/fxaa.h"
#include "renut_engine/gpu/render/surfaces.h"

#include "host_shaders/fsr_easu_ps.spirv.h"
#include "host_shaders/fsr_flat_ps.spirv.h"
#include "host_shaders/fsr_rcas_ps.spirv.h"
#include "host_shaders/smaa_vs.spirv.h"
#include "host_shaders/ui_depth_upscale_ps.spirv.h"
#include "host_shaders/fxaa_upscale_ps.spirv.h"
#include "host_shaders/smaa_upscale_ps.spirv.h"
#include "host_shaders/ui_upscale_bicubic_ps.spirv.h"
#include "host_shaders/ui_upscale_ps.spirv.h"
#if defined(PLUME_DEKO3D)
#include "host_shaders/fsr_easu_ps.deko3d.h"
#include "host_shaders/fsr_flat_ps.deko3d.h"
#include "host_shaders/fsr_rcas_ps.deko3d.h"
#include "host_shaders/smaa_vs.deko3d.h"
#include "host_shaders/ui_depth_upscale_ps.deko3d.h"
#include "host_shaders/fxaa_upscale_ps.deko3d.h"
#include "host_shaders/smaa_upscale_ps.deko3d.h"
#include "host_shaders/ui_upscale_bicubic_ps.deko3d.h"
#include "host_shaders/ui_upscale_ps.deko3d.h"
#endif
#if defined(_WIN32)
#include "host_shaders/fsr_easu_ps.dxil.h"
#include "host_shaders/fsr_flat_ps.dxil.h"
#include "host_shaders/fsr_rcas_ps.dxil.h"
#include "host_shaders/smaa_vs.dxil.h"
#include "host_shaders/ui_depth_upscale_ps.dxil.h"
#include "host_shaders/fxaa_upscale_ps.dxil.h"
#include "host_shaders/smaa_upscale_ps.dxil.h"
#include "host_shaders/ui_upscale_bicubic_ps.dxil.h"
#include "host_shaders/ui_upscale_ps.dxil.h"
#endif

namespace renut::gpu {
void HandOverBeforeWholeWriteLocked(HostSurface *surface);
namespace {

struct UiScalePass {
  bool failed = false;
  std::unique_ptr<plume::RenderShader> vs, ps[4];
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> pipelines;
  const HostSurface *target = nullptr;
  uint64_t target_generation = 0;
  std::unique_ptr<plume::RenderFramebuffer> framebuffer;
  std::unique_ptr<plume::RenderShader> depth_ps;
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> depth_pipelines;
  const HostSurface *depth_target = nullptr;
  uint64_t depth_generation = 0;
  std::unique_ptr<plume::RenderFramebuffer> depth_framebuffer;
  bool depth_failed = false;
  bool fsr_failed = false;
  std::unique_ptr<plume::RenderShader> easu_ps, rcas_ps, flat_ps;
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> fsr_pipelines;
  uint32_t fsr_width = 0, fsr_height = 0;
  plume::RenderFormat fsr_format = plume::RenderFormat::UNKNOWN;
  std::unique_ptr<plume::RenderTexture> fsr;
  std::unique_ptr<plume::RenderTextureView> fsr_view;
  uint32_t fsr_slot = kInvalidDescriptor;
  plume::RenderTextureLayout fsr_layout = plume::RenderTextureLayout::UNKNOWN;
  std::unique_ptr<plume::RenderFramebuffer> fsr_framebuffer;
  std::unique_ptr<plume::RenderTexture> fsr_mask;
  plume::RenderTextureLayout fsr_mask_layout = plume::RenderTextureLayout::UNKNOWN;
  std::unique_ptr<plume::RenderFramebuffer> fsr_mask_framebuffer, fsr_ui_mask_framebuffer, fsr_both_framebuffer;
  const HostSurface *fsr_ui_target = nullptr;
  uint64_t fsr_ui_generation = 0;
};
UiScalePass g_pass;

plume::RenderPipeline *Pipeline(VideoState &s, plume::RenderFormat format, uint32_t filter) {
  UiScalePass &p = g_pass;
  if (!p.vs || !p.ps[0]) {
    if (!p.vs)
      p.vs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(smaa_vs), "smaa_vs");
    p.ps[0] = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(ui_upscale_ps), "ui_upscale_ps");
    p.ps[1] = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(ui_upscale_bicubic_ps), "ui_upscale_bicubic_ps");
    p.ps[2] = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(fxaa_upscale_ps), "fxaa_upscale_ps");
    p.ps[3] = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(smaa_upscale_ps), "smaa_upscale_ps");
    if (!p.vs || !p.ps[0] || !p.ps[1] || !p.ps[2] || !p.ps[3]) {
      p.failed = true;
      RGPU_WARN("[renut] the upscale's shaders could not be made: the HUD stays at the internal resolution");
      return nullptr;
    }
  }
  auto &pipeline = p.pipelines[uint32_t(format) << 2 | filter];
  if (!pipeline) {
    plume::RenderGraphicsPipelineDesc desc;
    desc.pipelineLayout = s.utility_layout.get();
    desc.vertexShader = p.vs.get();
    desc.pixelShader = p.ps[filter].get();
    desc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
    desc.cullMode = plume::RenderCullMode::NONE;
    desc.renderTargetCount = 1;
    desc.renderTargetFormat[0] = format;
    desc.renderTargetBlend[0] = plume::RenderBlendDesc::Copy();
    desc.depthTargetFormat = plume::RenderFormat::UNKNOWN;
    pipeline = s.device->createGraphicsPipeline(desc);
    if (!pipeline) {
      p.failed = true;
      RGPU_WARN("[renut] the upscale's pipeline could not be made: the HUD stays at the internal resolution");
      return nullptr;
    }
    pipeline->setName("renut UI upscale");
  }
  return pipeline.get();
}

enum FsrKind : uint32_t { kFsrEasu, kFsrRcas, kFsrEasuMasked, kFsrRcasMasked, kFsrFlat };
constexpr plume::RenderFormat kFsrMaskFormat = plume::RenderFormat::D16_UNORM;
plume::RenderPipeline *FsrPipeline(VideoState &s, plume::RenderFormat format, uint32_t kind) {
  UiScalePass &p = g_pass;
  if (p.fsr_failed)
    return nullptr;
  if (!p.easu_ps) {
    if (!p.vs)
      p.vs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(smaa_vs), "smaa_vs");
    p.easu_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(fsr_easu_ps), "fsr_easu_ps");
    p.rcas_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(fsr_rcas_ps), "fsr_rcas_ps");
    p.flat_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(fsr_flat_ps), "fsr_flat_ps");
    if (!p.vs || !p.easu_ps || !p.rcas_ps || !p.flat_ps) {
      p.fsr_failed = true;
      RGPU_WARN("[renut] FSR 1's shaders could not be made: the bilinear upscale instead");
      return nullptr;
    }
  }
  auto &pipeline = p.fsr_pipelines[uint32_t(format) << 3 | kind];
  if (!pipeline) {
    const bool rcas = kind == kFsrRcas || kind == kFsrRcasMasked;
    plume::RenderGraphicsPipelineDesc desc;
    desc.pipelineLayout = s.utility_layout.get();
    desc.vertexShader = p.vs.get();
    desc.pixelShader = kind == kFsrFlat ? p.flat_ps.get() : rcas ? p.rcas_ps.get() : p.easu_ps.get();
    desc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
    desc.cullMode = plume::RenderCullMode::NONE;
    desc.renderTargetCount = kind == kFsrFlat ? 2 : 1;
    for (uint32_t i = 0; i < desc.renderTargetCount; ++i) {
      desc.renderTargetFormat[i] = format;
      desc.renderTargetBlend[i] = plume::RenderBlendDesc::Copy();
    }
    desc.depthTargetFormat = plume::RenderFormat::UNKNOWN;
    if (kind >= kFsrEasuMasked) {
      desc.depthTargetFormat = kFsrMaskFormat;
      desc.depthEnabled = true;
      desc.depthWriteEnabled = kind == kFsrFlat;
      desc.depthFunction = kind == kFsrFlat ? plume::RenderComparisonFunction::ALWAYS : plume::RenderComparisonFunction::LESS;
    }
    pipeline = s.device->createGraphicsPipeline(desc);
    if (!pipeline) {
      p.fsr_failed = true;
      RGPU_WARN("[renut] FSR 1's pipeline could not be made: the bilinear upscale instead");
      return nullptr;
    }
    pipeline->setName(kind == kFsrFlat ? "renut FSR 1 flat" : rcas ? "renut FSR 1 RCAS" : "renut FSR 1 EASU");
  }
  return pipeline.get();
}

bool FsrTexture(VideoState &s, uint32_t width, uint32_t height, plume::RenderFormat format) {
  UiScalePass &p = g_pass;
  if (p.fsr && p.fsr_width == width && p.fsr_height == height && p.fsr_format == format)
    return true;
  Video::DropFramebufferLocked(p.fsr_framebuffer);
  if (p.fsr_slot != kInvalidDescriptor)
    Video::FreeTextureSlotLocked(p.fsr_slot);
  p.fsr_slot = kInvalidDescriptor;
  p.fsr_view.reset();
  p.fsr.reset();
  p.fsr_layout = plume::RenderTextureLayout::UNKNOWN;
  p.fsr_width = p.fsr_height = 0;
  p.fsr = s.device->createTexture(plume::RenderTextureDesc::ColorTarget(width, height, format));
  if (!p.fsr)
    return false;
  p.fsr->setName("renut FSR 1 EASU");
  p.fsr_view = p.fsr->createTextureView(plume::RenderTextureViewDesc::Texture2D(format));
  if (!p.fsr_view)
    return false;
  p.fsr_slot = Video::AllocateTextureSlotLocked();
  if (p.fsr_slot == kInvalidDescriptor)
    return false;
  Video::SetTextureSlotLocked(p.fsr_slot, p.fsr.get(), p.fsr_view.get());
  const plume::RenderTexture *colors[1] = {p.fsr.get()};
  Video::DropFramebufferLocked(p.fsr_framebuffer);
  p.fsr_framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(colors, 1, nullptr));
  if (!p.fsr_framebuffer)
    return false;
  Video::DropFramebufferLocked(p.fsr_mask_framebuffer);
  Video::DropFramebufferLocked(p.fsr_ui_mask_framebuffer);
  Video::DropFramebufferLocked(p.fsr_both_framebuffer);
  p.fsr_ui_target = nullptr;
  p.fsr_mask = s.device->createTexture(plume::RenderTextureDesc::DepthTarget(width, height, kFsrMaskFormat));
  p.fsr_mask_layout = plume::RenderTextureLayout::UNKNOWN;
  if (p.fsr_mask) {
    p.fsr_mask->setName("renut FSR 1 mask");
    Video::DropFramebufferLocked(p.fsr_mask_framebuffer);
    p.fsr_mask_framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(colors, 1, p.fsr_mask.get()));
  }
  p.fsr_width = width;
  p.fsr_height = height;
  p.fsr_format = format;
  return true;
}

plume::RenderPipeline *DepthPipeline(VideoState &s, plume::RenderFormat format) {
  UiScalePass &p = g_pass;
  if (!p.depth_ps) {
    if (!p.vs)
      p.vs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(smaa_vs), "smaa_vs");
    p.depth_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(ui_depth_upscale_ps), "ui_depth_upscale_ps");
    if (!p.vs || !p.depth_ps) {
      p.depth_failed = true;
      RGPU_WARN("[renut] the UI depth pass's shaders could not be made");
      return nullptr;
    }
  }
  auto &pipeline = p.depth_pipelines[uint32_t(format)];
  if (!pipeline) {
    plume::RenderGraphicsPipelineDesc desc;
    desc.pipelineLayout = s.utility_layout.get();
    desc.vertexShader = p.vs.get();
    desc.pixelShader = p.depth_ps.get();
    desc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
    desc.cullMode = plume::RenderCullMode::NONE;
    desc.renderTargetCount = 0;
    desc.depthTargetFormat = format;
    desc.depthEnabled = true;
    desc.depthWriteEnabled = true;
    desc.depthFunction = plume::RenderComparisonFunction::ALWAYS;
    pipeline = s.device->createGraphicsPipeline(desc);
    if (!pipeline) {
      p.depth_failed = true;
      RGPU_WARN("[renut] the UI depth pass's pipeline could not be made");
      return nullptr;
    }
    pipeline->setName("renut UI depth upscale");
  }
  return pipeline.get();
}

}

HostSurface *UiDepthPassLocked(HostSurface *depth, bool begin, const plume::RenderRect *rects, uint32_t rect_count);

HostSurface *UiDepthAfterCompositeLocked(HostSurface *depth) {
  return UiDepthPassLocked(depth, true, nullptr, 0);
}

bool UiDepthCopyLocked(plume::RenderFramebuffer *fb, plume::RenderFormat depth_format, uint32_t source_slot, uint32_t w,
                       uint32_t h, uint32_t source_width, uint32_t source_height) {
  VideoState &s = State();
  if (!fb || source_slot == kInvalidDescriptor || !s.command_list)
    return false;
  plume::RenderPipeline *pipeline = DepthPipeline(s, depth_format);
  if (!pipeline)
    return false;
  plume::RenderCommandList *cmd = s.command_list;
  source_width = source_width ? source_width : w;
  source_height = source_height ? source_height : h;
  UtilityPush push{};
  push.scale[0] = 1.0f / float(source_width);
  push.scale[1] = 1.0f / float(source_height);
  push.translate[0] = float(source_width);
  push.translate[1] = float(source_height);
  push.texture_index = source_slot;
  push.sampler_index = kPointClampSamplerSlot;
  cmd->setGraphicsPipelineLayout(s.utility_layout.get());
  cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
  cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);
  cmd->setFramebuffer(fb);
  cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(w), float(h)));
  cmd->setScissors(plume::RenderRect(0, 0, int32_t(w), int32_t(h)));
  cmd->setPipeline(pipeline);
  cmd->setGraphicsPushConstants(0, &push, 0, sizeof(push));
  cmd->drawInstanced(3, 1, 0, 0);
  return true;
}

HostSurface *UiDepthPassLocked(HostSurface *depth, bool begin, const plume::RenderRect *rects, uint32_t rect_count) {
  VideoState &s = State();
  UiScalePass &p = g_pass;
  if (p.depth_failed || !UiRedirectedLocked() || !depth || !depth->depth || !depth->texture ||
      depth->samples != plume::RenderSampleCount::COUNT_1 || depth->scale == UiScale() || !s.command_list)
    return nullptr;
  plume::RenderPipeline *pipeline = DepthPipeline(s, depth->format);
  if (!pipeline)
    return nullptr;
  HostSurface *ui = UiDepthSurfaceLocked(depth);
  const uint32_t source_slot = SurfaceSampleSlotLocked(depth);
  if (!ui || source_slot == kInvalidDescriptor)
    return nullptr;
  if (p.depth_target != ui || p.depth_generation != ui->generation || !p.depth_framebuffer) {
    Video::DropFramebufferLocked(p.depth_framebuffer);
    p.depth_framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(nullptr, 0, ui->texture.get()));
    p.depth_target = ui;
    p.depth_generation = ui->generation;
    if (!p.depth_framebuffer)
      return nullptr;
  }
  static const uint32_t kLabel = gpu_profile::Label("UI depth upscale");
  gpu_profile::Mark(s, kLabel);
  plume::RenderCommandList *cmd = s.command_list;
  plume::RenderTextureBarrier barriers[2];
  uint32_t count = 0;
  if (depth->layout != plume::RenderTextureLayout::SHADER_READ) {
    barriers[count++] = plume::RenderTextureBarrier(depth->texture.get(), plume::RenderTextureLayout::SHADER_READ);
    depth->layout = plume::RenderTextureLayout::SHADER_READ;
  }
  if (ui->layout != plume::RenderTextureLayout::DEPTH_WRITE) {
    barriers[count++] = plume::RenderTextureBarrier(ui->texture.get(), plume::RenderTextureLayout::DEPTH_WRITE);
    ui->layout = plume::RenderTextureLayout::DEPTH_WRITE;
  }
  if (count)
    cmd->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, barriers, count);
  const uint32_t source_width = depth->scale.Size(depth->width);
  const uint32_t source_height = depth->scale.Size(depth->height);
  const uint32_t width = ui->scale.Size(ui->width);
  const uint32_t height = ui->scale.Size(ui->height);
  UtilityPush push{};
  push.scale[0] = 1.0f / float(source_width);
  push.scale[1] = 1.0f / float(source_height);
  push.translate[0] = float(source_width);
  push.translate[1] = float(source_height);
  push.texture_index = source_slot;
  push.sampler_index = kPointClampSamplerSlot;
  cmd->setGraphicsPipelineLayout(s.utility_layout.get());
  cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
  cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);
  cmd->setFramebuffer(p.depth_framebuffer.get());
  if (begin && plume::RenderFormatIsStencil(ui->format))
    cmd->clearDepthStencil(false, true, 0.0f, 0);
  cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height)));
  cmd->setPipeline(pipeline);
  cmd->setGraphicsPushConstants(0, &push, 0, sizeof(push));
  if (!rects) {
    cmd->setScissors(plume::RenderRect(0, 0, int32_t(width), int32_t(height)));
    cmd->drawInstanced(3, 1, 0, 0);
  }
  for (uint32_t i = 0; rects && i < rect_count; ++i) {
    cmd->setScissors(rects[i]);
    cmd->drawInstanced(3, 1, 0, 0);
  }
  ++ui->writes;
  ui->write_seq = ++g_surface_write_seq;
  if (begin) {
    RedirectDepthToUiLocked();
    banjo::renut_gpu::CountUiDepth(true);
  }
  return ui;
}

bool UiScaleWillRunLocked(const HostSurface *surface) {
  return !g_pass.failed && surface && !surface->depth && surface->texture &&
         surface->samples == plume::RenderSampleCount::COUNT_1 && !(surface->scale == UiScale()) && !UiRedirectedLocked() &&
         State().command_list;
}

bool UiScaleAfterCompositeLocked(HostSurface *surface, uint32_t source_override, bool fxaa, uint32_t smaa_weights) {
  NoteCompositeLocked();
  VideoState &s = State();
  if (g_pass.failed || !surface || surface->depth || !surface->texture ||
      surface->samples != plume::RenderSampleCount::COUNT_1 || surface->scale == UiScale() || UiRedirectedLocked() ||
      !s.command_list) {
    if (surface && surface->scale == UiScale())
      banjo::renut_gpu::CountUiUpscale(false);
    return false;
  }
  const bool smaa = smaa_weights != kInvalidDescriptor;
  const int filter_key = fxaa || smaa ? 0 : banjo::renut_gpu::UpscaleFilter();
  const uint32_t filter = fxaa ? 2u : smaa ? 3u : filter_key == 1 ? 1u : 0u;
  plume::RenderPipeline *pipeline = Pipeline(s, surface->format, filter);
  if (!pipeline)
    return false;
  HostSurface *ui = UiSurfaceLocked(surface);
  const uint32_t source_slot = source_override != kInvalidDescriptor ? source_override : SurfaceSampleSlotLocked(surface);
  if (!ui || source_slot == kInvalidDescriptor)
    return false;
  plume::RenderPipeline *easu = nullptr, *rcas = nullptr;
  const bool fsr_lite = filter_key == 5;
  if (filter_key == 2 || fsr_lite) {
    easu = FsrPipeline(s, ui->format, kFsrEasu);
    rcas = easu && !fsr_lite ? FsrPipeline(s, ui->format, kFsrRcas) : nullptr;
    if (rcas && !FsrTexture(s, ui->scale.Size(ui->width), ui->scale.Size(ui->height), ui->format)) {
      RGPU_WARN("[renut] FSR 1's texture could not be made: the bilinear upscale this frame");
      rcas = nullptr;
    }
    if (!rcas && !fsr_lite)
      easu = nullptr;
  }
  HandOverBeforeWholeWriteLocked(ui);
  UiScalePass &p = g_pass;
  if (p.target != ui || p.target_generation != ui->generation || !p.framebuffer) {
    const plume::RenderTexture *colors[1] = {ui->texture.get()};
    Video::DropFramebufferLocked(p.framebuffer);
    p.framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(colors, 1, nullptr));
    p.target = ui;
    p.target_generation = ui->generation;
    if (!p.framebuffer)
      return false;
  }
  static const uint32_t kLabel = gpu_profile::Label("UI upscale");
  gpu_profile::Mark(s, kLabel);
  plume::RenderCommandList *cmd = s.command_list;
#if defined(PLUME_DEKO3D)
  if (filter_key == 4 && source_override == kInvalidDescriptor) {
    static const uint32_t kBlitLabel = gpu_profile::Label("UI upscale (blit)");
    gpu_profile::Mark(s, kBlitLabel);
    plume::RenderCommandList *bcmd = s.command_list;
    plume::RenderTextureBarrier blit_barriers[2];
    uint32_t blit_count = 0;
    if (surface->layout != plume::RenderTextureLayout::COPY_SOURCE) {
      blit_barriers[blit_count++] = plume::RenderTextureBarrier(surface->texture.get(), plume::RenderTextureLayout::COPY_SOURCE);
      surface->layout = plume::RenderTextureLayout::COPY_SOURCE;
    }
    if (ui->layout != plume::RenderTextureLayout::COPY_DEST) {
      blit_barriers[blit_count++] = plume::RenderTextureBarrier(ui->texture.get(), plume::RenderTextureLayout::COPY_DEST);
      ui->layout = plume::RenderTextureLayout::COPY_DEST;
    }
    if (blit_count)
      bcmd->barriers(plume::RenderBarrierStage::COPY, nullptr, 0, blit_barriers, blit_count);
    banjo::renut_gpu::record::BlitScaled(bcmd, ui->texture.get(), surface->texture.get(),
                                         surface->scale.Size(surface->width), surface->scale.Size(surface->height),
                                         ui->scale.Size(ui->width), ui->scale.Size(ui->height), true);
    ++ui->writes;
    ui->write_seq = ++g_surface_write_seq;
    g_blur_color_write_last = ui->write_seq;
    ui->blur_inherit_checked = g_blur_color_write_last;
    RedirectToUiSurfaceLocked();
    banjo::renut_gpu::CountUiUpscale(true);
    return true;
  }
#endif
  plume::RenderTextureBarrier barriers[3];
  uint32_t count = 0;
  if (source_override == kInvalidDescriptor && surface->layout != plume::RenderTextureLayout::SHADER_READ) {
    barriers[count++] = plume::RenderTextureBarrier(surface->texture.get(), plume::RenderTextureLayout::SHADER_READ);
    surface->layout = plume::RenderTextureLayout::SHADER_READ;
  }
  if (ui->layout != plume::RenderTextureLayout::COLOR_WRITE) {
    barriers[count++] = plume::RenderTextureBarrier(ui->texture.get(), plume::RenderTextureLayout::COLOR_WRITE);
    ui->layout = plume::RenderTextureLayout::COLOR_WRITE;
  }
  if (rcas && g_pass.fsr_layout != plume::RenderTextureLayout::COLOR_WRITE) {
    barriers[count++] = plume::RenderTextureBarrier(g_pass.fsr.get(), plume::RenderTextureLayout::COLOR_WRITE);
    g_pass.fsr_layout = plume::RenderTextureLayout::COLOR_WRITE;
  }
  if (count)
    cmd->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, barriers, count);
  static const uint32_t kDrawsLabel = gpu_profile::Label("UI upscale (draws)");
  static const uint32_t kFxaaLabel = gpu_profile::Label("FXAA + upscale");
  static const uint32_t kSmaaLabel = gpu_profile::Label("SMAA blend + upscale");
  if (!easu)
    gpu_profile::Mark(s, fxaa ? kFxaaLabel : smaa ? kSmaaLabel : kDrawsLabel);

  const uint32_t source_width = surface->scale.Size(surface->width);
  const uint32_t source_height = surface->scale.Size(surface->height);
  const uint32_t width = ui->scale.Size(ui->width);
  const uint32_t height = ui->scale.Size(ui->height);
  UtilityPush push{};
  push.scale[0] = 1.0f / float(source_width);
  push.scale[1] = 1.0f / float(source_height);
  push.translate[0] = float(source_width);
  push.translate[1] = float(source_height);
  push.texture_index = source_slot;
  push.sampler_index = filter_key == 3 ? kPointClampSamplerSlot : kLinearClampSamplerSlot;
  if (smaa)
    std::memcpy(&push.param0, &smaa_weights, 4);
  if (fxaa) {
    push.param0 = banjo::renut_gpu::FxaaThreshold();
    push.param1 = banjo::renut_gpu::FxaaThresholdMin();
  }
  cmd->setGraphicsPipelineLayout(s.utility_layout.get());
  cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
  cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);
  if (easu) {
    static const uint32_t kEasuLabel = gpu_profile::Label("FSR 1 EASU");
    static const uint32_t kRcasLabel = gpu_profile::Label("FSR 1 RCAS");
    static const uint32_t kFlatLabel = gpu_profile::Label("FSR 1 flat");
    UtilityPush easu_push{};
    easu_push.scale[0] = 1.0f / float(source_width);
    easu_push.scale[1] = 1.0f / float(source_height);
    easu_push.translate[0] = float(source_width) / float(width);
    easu_push.translate[1] = float(source_height) / float(height);
    easu_push.param0 = banjo::renut_gpu::FsrFlat();
    easu_push.texture_index = source_slot;
    easu_push.sampler_index = kLinearClampSamplerSlot;
    UtilityPush rcas_push{};
    rcas_push.texture_index = p.fsr_slot;
    rcas_push.sampler_index = kPointClampSamplerSlot;
    rcas_push.param0 = banjo::renut_gpu::FsrSharpnessLinear();
    rcas_push.param1 = banjo::renut_gpu::FsrFlat();
    plume::RenderPipeline *flat = nullptr, *easu_masked = nullptr, *rcas_masked = nullptr;
    if (!fsr_lite && banjo::renut_gpu::FsrMaskedOn() && p.fsr_mask && p.fsr_mask_framebuffer && source_width <= width &&
        source_height <= height) {
      flat = FsrPipeline(s, ui->format, kFsrFlat);
      easu_masked = flat ? FsrPipeline(s, ui->format, kFsrEasuMasked) : nullptr;
      rcas_masked = easu_masked ? FsrPipeline(s, ui->format, kFsrRcasMasked) : nullptr;
      if (rcas_masked && (p.fsr_ui_target != ui || p.fsr_ui_generation != ui->generation || !p.fsr_both_framebuffer ||
                          !p.fsr_ui_mask_framebuffer)) {
        const plume::RenderTexture *both[2] = {p.fsr.get(), ui->texture.get()};
        Video::DropFramebufferLocked(p.fsr_both_framebuffer);
        p.fsr_both_framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(both, 2, p.fsr_mask.get()));
        const plume::RenderTexture *one[1] = {ui->texture.get()};
        Video::DropFramebufferLocked(p.fsr_ui_mask_framebuffer);
        p.fsr_ui_mask_framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(one, 1, p.fsr_mask.get()));
        p.fsr_ui_target = ui;
        p.fsr_ui_generation = ui->generation;
      }
      if (!p.fsr_both_framebuffer || !p.fsr_ui_mask_framebuffer)
        rcas_masked = nullptr;
    }
    if (fsr_lite) {
      gpu_profile::Mark(s, kEasuLabel);
      cmd->setFramebuffer(p.framebuffer.get());
      cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height)));
      cmd->setScissors(plume::RenderRect(0, 0, int32_t(width), int32_t(height)));
      cmd->setPipeline(easu);
#if defined(PLUME_DEKO3D)
      if (IsDeko3D())
        banjo::renut_gpu::record::BindFragmentTextures(cmd, 0, &source_slot, 1);
#endif
      cmd->setGraphicsPushConstants(0, &easu_push, 0, sizeof(easu_push));
      cmd->drawInstanced(3, 1, 0, 0);
    } else if (rcas_masked) {
      gpu_profile::Mark(s, kFlatLabel);
      if (p.fsr_mask_layout != plume::RenderTextureLayout::DEPTH_WRITE) {
        const plume::RenderTextureBarrier to_depth(p.fsr_mask.get(), plume::RenderTextureLayout::DEPTH_WRITE);
        cmd->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, &to_depth, 1);
        p.fsr_mask_layout = plume::RenderTextureLayout::DEPTH_WRITE;
      }
      cmd->setFramebuffer(p.fsr_both_framebuffer.get());
      cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height)));
      cmd->setScissors(plume::RenderRect(0, 0, int32_t(width), int32_t(height)));
      cmd->setPipeline(flat);
      BindUtilityTextures(cmd, easu_push, 1);
      cmd->setGraphicsPushConstants(0, &easu_push, 0, sizeof(easu_push));
      cmd->drawInstanced(3, 1, 0, 0);
      gpu_profile::Mark(s, kEasuLabel);
      cmd->setFramebuffer(p.fsr_mask_framebuffer.get());
      cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height), 0.75f, 0.75f));
      cmd->setPipeline(easu_masked);
#if defined(PLUME_DEKO3D)
      if (IsDeko3D())
        banjo::renut_gpu::record::BindFragmentTextures(cmd, 0, &source_slot, 1);
#endif
      cmd->setGraphicsPushConstants(0, &easu_push, 0, sizeof(easu_push));
      cmd->drawInstanced(3, 1, 0, 0);
      gpu_profile::Mark(s, kRcasLabel);
      const plume::RenderTextureBarrier fsr_to_read(p.fsr.get(), plume::RenderTextureLayout::SHADER_READ);
      cmd->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, &fsr_to_read, 1);
      p.fsr_layout = plume::RenderTextureLayout::SHADER_READ;
      cmd->setFramebuffer(p.fsr_ui_mask_framebuffer.get());
      cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height), 0.25f, 0.25f));
      cmd->setPipeline(rcas_masked);
#if defined(PLUME_DEKO3D)
      if (IsDeko3D()) {
        const uint32_t fsr_slot = p.fsr_slot;
        banjo::renut_gpu::record::BindFragmentTextures(cmd, 0, &fsr_slot, 1);
      }
#endif
      cmd->setGraphicsPushConstants(0, &rcas_push, 0, sizeof(rcas_push));
      cmd->drawInstanced(3, 1, 0, 0);
    } else {
      gpu_profile::Mark(s, kEasuLabel);
      cmd->setFramebuffer(p.fsr_framebuffer.get());
      cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height)));
      cmd->setScissors(plume::RenderRect(0, 0, int32_t(width), int32_t(height)));
      cmd->setPipeline(easu);
#if defined(PLUME_DEKO3D)
      if (IsDeko3D())
        banjo::renut_gpu::record::BindFragmentTextures(cmd, 0, &source_slot, 1);
#endif
      cmd->setGraphicsPushConstants(0, &easu_push, 0, sizeof(easu_push));
      cmd->drawInstanced(3, 1, 0, 0);
      gpu_profile::Mark(s, kRcasLabel);
      const plume::RenderTextureBarrier to_read(p.fsr.get(), plume::RenderTextureLayout::SHADER_READ);
      cmd->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, &to_read, 1);
      p.fsr_layout = plume::RenderTextureLayout::SHADER_READ;
      cmd->setFramebuffer(p.framebuffer.get());
      cmd->setPipeline(rcas);
#if defined(PLUME_DEKO3D)
      if (IsDeko3D()) {
        const uint32_t fsr_slot = p.fsr_slot;
        banjo::renut_gpu::record::BindFragmentTextures(cmd, 0, &fsr_slot, 1);
      }
#endif
      cmd->setGraphicsPushConstants(0, &rcas_push, 0, sizeof(rcas_push));
      cmd->drawInstanced(3, 1, 0, 0);
    }
  } else {
    cmd->setFramebuffer(p.framebuffer.get());
    cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height)));
    cmd->setScissors(plume::RenderRect(0, 0, int32_t(width), int32_t(height)));
    cmd->setPipeline(pipeline);
    if (fxaa || smaa)
      BindUtilityTextures(cmd, push, smaa ? 2 : 1);
    cmd->setGraphicsPushConstants(0, &push, 0, sizeof(push));
    cmd->drawInstanced(3, 1, 0, 0);
  }

  ++ui->writes;
  ui->write_seq = ++g_surface_write_seq;
  g_blur_color_write_last = ui->write_seq;
  ui->blur_inherit_checked = g_blur_color_write_last;
  RedirectToUiSurfaceLocked();
  banjo::renut_gpu::CountUiUpscale(true);
  return true;
}

bool FxaaToUiLocked(HostSurface *surface) {
  VideoState &s = State();
  if (g_pass.failed || !surface || surface->depth || !surface->texture ||
      surface->samples != plume::RenderSampleCount::COUNT_1 || !(surface->scale == UiScale()) || UiRedirectedLocked() ||
      !s.command_list)
    return false;
  plume::RenderPipeline *pipeline = FxaaFullPipelineLocked(surface->format);
  HostSurface *ui = pipeline ? UiSurfaceLocked(surface) : nullptr;
  const uint32_t source_slot = SurfaceSampleSlotLocked(surface);
  if (!ui || source_slot == kInvalidDescriptor)
    return false;
  HandOverBeforeWholeWriteLocked(ui);
  UiScalePass &p = g_pass;
  if (p.target != ui || p.target_generation != ui->generation || !p.framebuffer) {
    const plume::RenderTexture *colors[1] = {ui->texture.get()};
    Video::DropFramebufferLocked(p.framebuffer);
    p.framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(colors, 1, nullptr));
    p.target = ui;
    p.target_generation = ui->generation;
    if (!p.framebuffer)
      return false;
  }
  static const uint32_t kLabel = gpu_profile::Label("FXAA");
  gpu_profile::Mark(s, kLabel);
  plume::RenderCommandList *cmd = s.command_list;
  plume::RenderTextureBarrier barriers[2];
  uint32_t count = 0;
  if (surface->layout != plume::RenderTextureLayout::SHADER_READ) {
    barriers[count++] = plume::RenderTextureBarrier(surface->texture.get(), plume::RenderTextureLayout::SHADER_READ);
    surface->layout = plume::RenderTextureLayout::SHADER_READ;
  }
  if (ui->layout != plume::RenderTextureLayout::COLOR_WRITE) {
    barriers[count++] = plume::RenderTextureBarrier(ui->texture.get(), plume::RenderTextureLayout::COLOR_WRITE);
    ui->layout = plume::RenderTextureLayout::COLOR_WRITE;
  }
  if (count)
    cmd->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, barriers, count);
  if (!(FxaaCopyMode() == 4 && FxaaMaskedLocked(ui, source_slot))) {
    const uint32_t width = ui->scale.Size(ui->width), height = ui->scale.Size(ui->height);
    UtilityPush push{};
    push.scale[0] = 1.0f / float(width);
    push.scale[1] = 1.0f / float(height);
    push.translate[0] = float(width);
    push.translate[1] = float(height);
    push.texture_index = source_slot;
    push.sampler_index = kLinearClampSamplerSlot;
    push.param0 = banjo::renut_gpu::FxaaThreshold();
    push.param1 = banjo::renut_gpu::FxaaThresholdMin();
    cmd->setGraphicsPipelineLayout(s.utility_layout.get());
    cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
    cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);
    cmd->setFramebuffer(p.framebuffer.get());
    cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height)));
    cmd->setScissors(plume::RenderRect(0, 0, int32_t(width), int32_t(height)));
    cmd->setPipeline(pipeline);
    BindUtilityTextures(cmd, push, 1);
    cmd->setGraphicsPushConstants(0, &push, 0, sizeof(push));
    cmd->drawInstanced(3, 1, 0, 0);
  }
  ++ui->writes;
  ui->write_seq = ++g_surface_write_seq;
  g_blur_color_write_last = ui->write_seq;
  ui->blur_inherit_checked = g_blur_color_write_last;
  RedirectToUiSurfaceLocked();
  return true;
}

}
