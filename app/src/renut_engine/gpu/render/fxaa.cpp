#include "renut_engine/gpu/render/fxaa.h"

#include <memory>
#include <unordered_map>

#include <plume_render_interface.h>

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/gpu_profile.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/render/bound_textures.h"
#include "renut_engine/gpu/render/smaa.h"
#include "renut_engine/gpu/render/surfaces.h"

#include <rex/cvar.h>

#include "host_shaders/fxaa_inplace_ps.spirv.h"
#include "host_shaders/fxaa_mark_ps.spirv.h"
#include "host_shaders/fxaa_ps.spirv.h"
#include "host_shaders/smaa_vs.spirv.h"
#include "host_shaders/ui_upscale_ps.spirv.h"
#if defined(PLUME_DEKO3D)
#include "host_shaders/fxaa_inplace_ps.deko3d.h"
#include "host_shaders/fxaa_mark_ps.deko3d.h"
#include "host_shaders/fxaa_ps.deko3d.h"
#include "host_shaders/smaa_vs.deko3d.h"
#include "host_shaders/ui_upscale_ps.deko3d.h"
#endif
#if defined(_WIN32)
#include "host_shaders/fxaa_inplace_ps.dxil.h"
#include "host_shaders/fxaa_mark_ps.dxil.h"
#include "host_shaders/fxaa_ps.dxil.h"
#include "host_shaders/smaa_vs.dxil.h"
#include "host_shaders/ui_upscale_ps.dxil.h"
#endif

REXCVAR_DEFINE_INT32(renut_fxaa_copy, 3, "Renut",
                     "FXAA without an upscale after it: how the composite's target is copied for the pass to read. 0 "
                     "the GPU's copy (dkCmdBufCopyImage), 1 a full-screen draw (one sample a pixel), 2 no copy: FXAA "
                     "reads the target and writes its edge pixels into a texture of its own with a depth mask, and a "
                     "second pass copies only those back (SMAA's mask: the GPU's coarse depth test skips the rest), 3 "
                     "no copy: FXAA draws the target into the UI target and the HUD goes there, as after the upscale "
                     "(render/ui_scale.cpp FxaaToUiLocked; a menu's composite, or failing that, takes 1), 4 as 3 in "
                     "two passes: the pixels copied and the edges marked in a depth mask, then FXAA's edge path on the "
                     "marked pixels alone")
    .range(0, 4);

namespace renut::gpu {
namespace {

struct Fxaa {
  bool failed = false;
  std::unique_ptr<plume::RenderShader> vs, ps[2];
  std::unique_ptr<plume::RenderShader> copy_ps;
  std::unique_ptr<plume::RenderShader> mark_ps;
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> pipelines;
  uint32_t width = 0, height = 0;
  plume::RenderFormat format = plume::RenderFormat::UNKNOWN;
  std::unique_ptr<plume::RenderTexture> texture;
  std::unique_ptr<plume::RenderTextureView> view;
  uint32_t slot = kInvalidDescriptor;
  plume::RenderTextureLayout layout = plume::RenderTextureLayout::UNKNOWN;
  std::unique_ptr<plume::RenderFramebuffer> texture_framebuffer;
  struct Target {
    const HostSurface *surface = nullptr;
    uint64_t generation = 0;
    uint64_t used = 0;
    std::unique_ptr<plume::RenderFramebuffer> framebuffer;
  };
  Target targets[2];
  uint64_t uses = 0;
  std::unique_ptr<plume::RenderTexture> mask;
  plume::RenderTextureLayout mask_layout = plume::RenderTextureLayout::UNKNOWN;
  std::unique_ptr<plume::RenderFramebuffer> mask_framebuffer;
  Target mask_targets[2];
};
constexpr plume::RenderFormat kFxaaMaskFormat = plume::RenderFormat::D16_UNORM;
Fxaa g_fxaa;

bool MakeShaders(VideoState &s) {
  Fxaa &f = g_fxaa;
  if (f.vs)
    return true;
  f.vs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(smaa_vs), "smaa_vs");
  f.ps[0] = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(fxaa_ps), "fxaa_ps");
  f.ps[1] = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(fxaa_inplace_ps), "fxaa_inplace_ps");
  f.copy_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(ui_upscale_ps), "ui_upscale_ps");
  f.mark_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(fxaa_mark_ps), "fxaa_mark_ps");
  if (!f.vs || !f.ps[0] || !f.ps[1] || !f.copy_ps || !f.mark_ps) {
    f.failed = true;
    RGPU_WARN("[renut] FXAA's shaders could not be made: FXAA stays off");
    return false;
  }
  return true;
}

plume::RenderPipeline *Pipeline(VideoState &s, plume::RenderFormat format, uint32_t kind) {
  Fxaa &f = g_fxaa;
  const bool in_place = kind == 1 || kind == 3;
  auto &pipeline = f.pipelines[uint32_t(format) << 3 | kind];
  if (!pipeline) {
    plume::RenderGraphicsPipelineDesc desc;
    desc.pipelineLayout = s.utility_layout.get();
    desc.vertexShader = f.vs.get();
    desc.pixelShader = kind == 5 ? f.mark_ps.get() : kind == 2 || kind == 4 ? f.copy_ps.get() : f.ps[in_place ? 1 : 0].get();
    desc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
    desc.cullMode = plume::RenderCullMode::NONE;
    desc.renderTargetCount = 1;
    desc.renderTargetFormat[0] = format;
    desc.renderTargetBlend[0] = plume::RenderBlendDesc::Copy();
    if (kind == 1 || kind == 4)
      desc.renderTargetBlend[0].renderTargetWriteMask = uint8_t(plume::RenderColorWriteEnable::RED) |
                                                        uint8_t(plume::RenderColorWriteEnable::GREEN) |
                                                        uint8_t(plume::RenderColorWriteEnable::BLUE);
    desc.depthTargetFormat = plume::RenderFormat::UNKNOWN;
    if (kind == 5) {
      desc.depthTargetFormat = kFxaaMaskFormat;
      desc.depthEnabled = true;
      desc.depthWriteEnabled = true;
      desc.depthFunction = plume::RenderComparisonFunction::ALWAYS;
    } else if (kind == 6) {
      desc.depthTargetFormat = kFxaaMaskFormat;
      desc.depthEnabled = true;
      desc.depthWriteEnabled = false;
      desc.depthFunction = plume::RenderComparisonFunction::LESS;
    } else if (kind == 3) {
      desc.depthTargetFormat = kFxaaMaskFormat;
      desc.depthEnabled = true;
      desc.depthWriteEnabled = true;
      desc.depthFunction = plume::RenderComparisonFunction::ALWAYS;
    } else if (kind == 4) {
      desc.depthTargetFormat = kFxaaMaskFormat;
      desc.depthEnabled = true;
      desc.depthWriteEnabled = false;
      desc.depthFunction = plume::RenderComparisonFunction::LESS;
    }
    pipeline = s.device->createGraphicsPipeline(desc);
    if (!pipeline) {
      f.failed = true;
      RGPU_WARN("[renut] FXAA's pipeline could not be made: FXAA stays off");
      return nullptr;
    }
    pipeline->setName(kind == 5 ? "renut FXAA copy and mark" : kind == 6 ? "renut FXAA (marked)"
                      : kind == 2 ? "renut FXAA copy" : kind == 3 ? "renut FXAA (masked)" : kind == 4 ? "renut FXAA copy back"
                      : in_place ? "renut FXAA (in place)" : "renut FXAA");
  }
  return pipeline.get();
}

bool MakeTexture(VideoState &s, uint32_t width, uint32_t height, plume::RenderFormat format) {
  Fxaa &f = g_fxaa;
  if (f.texture && f.width == width && f.height == height && f.format == format)
    return true;
  f.texture_framebuffer.reset();
  f.mask_framebuffer.reset();
  for (Fxaa::Target &mt : f.mask_targets)
    mt = {};
  f.mask.reset();
  f.mask_layout = plume::RenderTextureLayout::UNKNOWN;
  if (f.slot != kInvalidDescriptor)
    Video::FreeTextureSlotLocked(f.slot);
  f.slot = kInvalidDescriptor;
  f.view.reset();
  f.texture.reset();
  f.layout = plume::RenderTextureLayout::UNKNOWN;
  f.width = f.height = 0;
  f.texture = s.device->createTexture(plume::RenderTextureDesc::ColorTarget(width, height, format));
  if (!f.texture)
    return false;
  f.texture->setName("renut FXAA");
  f.view = f.texture->createTextureView(plume::RenderTextureViewDesc::Texture2D(format));
  if (!f.view)
    return false;
  f.slot = Video::AllocateTextureSlotLocked();
  if (f.slot == kInvalidDescriptor)
    return false;
  Video::SetTextureSlotLocked(f.slot, f.texture.get(), f.view.get());
  const plume::RenderTexture *colors[1] = {f.texture.get()};
  f.texture_framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(colors, 1, nullptr));
  if (!f.texture_framebuffer)
    return false;
  f.mask = s.device->createTexture(plume::RenderTextureDesc::DepthTarget(width, height, kFxaaMaskFormat));
  if (!f.mask)
    return false;
  f.mask->setName("renut FXAA mask");
  f.mask_framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(colors, 1, f.mask.get()));
  if (!f.mask_framebuffer)
    return false;
  f.width = width;
  f.height = height;
  f.format = format;
  return true;
}

plume::RenderFramebuffer *TargetFramebuffer(VideoState &s, HostSurface *surface, bool with_mask = false) {
  Fxaa &f = g_fxaa;
  ++f.uses;
  Fxaa::Target *targets = with_mask ? f.mask_targets : f.targets;
  Fxaa::Target *oldest = &targets[0];
  for (Fxaa::Target *tp = targets; tp != targets + 2; ++tp) {
    Fxaa::Target &t = *tp;
    if (t.surface == surface && t.generation == surface->generation && t.framebuffer) {
      t.used = f.uses;
      return t.framebuffer.get();
    }
    if (t.used < oldest->used)
      oldest = &t;
  }
  const plume::RenderTexture *colors[1] = {surface->texture.get()};
  Video::DropFramebufferLocked(oldest->framebuffer);
  oldest->framebuffer =
      s.device->createFramebuffer(plume::RenderFramebufferDesc(colors, 1, with_mask ? g_fxaa.mask.get() : nullptr));
  oldest->surface = surface;
  oldest->generation = surface->generation;
  oldest->used = f.uses;
  return oldest->framebuffer.get();
}

}

int FxaaCopyMode() {
  static const int32_t mode = REXCVAR_GET(renut_fxaa_copy);
  const int32_t bench = banjo::renut_gpu::BenchFxaaCopy();
  return bench >= 0 ? bench : mode;
}

bool FxaaMaskedLocked(HostSurface *ui, uint32_t source_slot) {
  VideoState &s = State();
  Fxaa &f = g_fxaa;
  if (f.failed || !ui || !ui->texture || !s.command_list || !MakeShaders(s))
    return false;
  const uint32_t width = ui->scale.Size(ui->width), height = ui->scale.Size(ui->height);
  plume::RenderPipeline *mark = Pipeline(s, ui->format, 5u);
  plume::RenderPipeline *edges = mark ? Pipeline(s, ui->format, 6u) : nullptr;
  if (!edges || !MakeTexture(s, width, height, ui->format))
    return false;
  plume::RenderFramebuffer *framebuffer = TargetFramebuffer(s, ui, true);
  if (!framebuffer)
    return false;
  plume::RenderCommandList *cmd = s.command_list;
  if (f.mask_layout != plume::RenderTextureLayout::DEPTH_WRITE) {
    const plume::RenderTextureBarrier to_depth(f.mask.get(), plume::RenderTextureLayout::DEPTH_WRITE);
    cmd->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, &to_depth, 1);
    f.mask_layout = plume::RenderTextureLayout::DEPTH_WRITE;
  }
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
  cmd->setFramebuffer(framebuffer);
  cmd->setScissors(plume::RenderRect(0, 0, int32_t(width), int32_t(height)));
  cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height)));
  cmd->setPipeline(mark);
  BindUtilityTextures(cmd, push, 1);
  cmd->setGraphicsPushConstants(0, &push, 0, sizeof(push));
  cmd->drawInstanced(3, 1, 0, 0);
  static const uint32_t kEdgesLabel = gpu_profile::Label("FXAA (edges)");
  gpu_profile::Mark(s, kEdgesLabel);
  cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height), 0.5f, 0.5f));
  cmd->setPipeline(edges);
  BindUtilityTextures(cmd, push, 1);
  cmd->setGraphicsPushConstants(0, &push, 0, sizeof(push));
  cmd->drawInstanced(3, 1, 0, 0);
  return true;
}

plume::RenderPipeline *FxaaFullPipelineLocked(plume::RenderFormat format) {
  VideoState &s = State();
  if (g_fxaa.failed || !MakeShaders(s))
    return nullptr;
  return Pipeline(s, format, 0u);
}

bool FxaaAfterPs(uint64_t ps_hash) {
  return banjo::renut_gpu::FxaaOn() && !g_fxaa.failed && (CompositePs(ps_hash) || SmaaOnlyCompositePs(ps_hash));
}

bool FxaaRunLocked(HostSurface *surface, bool into_texture, uint32_t *slot) {
  VideoState &s = State();
  Fxaa &f = g_fxaa;
  if (f.failed || !surface || surface->depth || !surface->texture ||
      surface->samples != plume::RenderSampleCount::COUNT_1 || !s.command_list)
    return false;
  if (!MakeShaders(s))
    return false;
  const uint32_t width = surface->scale.Size(surface->width);
  const uint32_t height = surface->scale.Size(surface->height);
  plume::RenderPipeline *pipeline = Pipeline(s, surface->format, into_texture ? 0u : 1u);
  if (!pipeline)
    return false;
  const int32_t copy_mode = FxaaCopyMode() >= 3 ? 1 : FxaaCopyMode();
  plume::RenderPipeline *copy_pipeline = !into_texture && copy_mode == 1 ? Pipeline(s, surface->format, 2u) : nullptr;
  if (!into_texture && copy_mode == 1 && !copy_pipeline)
    return false;
  if (!MakeTexture(s, width, height, surface->format)) {
    RGPU_WARN("[renut] FXAA's texture ({}x{}) could not be made: no FXAA this frame", width, height);
    return false;
  }
  plume::RenderFramebuffer *framebuffer = into_texture ? f.texture_framebuffer.get() : TargetFramebuffer(s, surface);
  if (!framebuffer)
    return false;
  const uint32_t source_slot = into_texture ? SurfaceSampleSlotLocked(surface) : f.slot;
  if (source_slot == kInvalidDescriptor)
    return false;
  static const uint32_t kLabel = gpu_profile::Label("FXAA");
  static const uint32_t kCopyLabel = gpu_profile::Label("FXAA copy");
  plume::RenderCommandList *cmd = s.command_list;
  plume::RenderTextureBarrier barriers[3];
  uint32_t count = 0;
  const auto transition = [&](plume::RenderTexture *texture, plume::RenderTextureLayout &layout,
                              plume::RenderTextureLayout want) {
    if (layout != want) {
      barriers[count++] = plume::RenderTextureBarrier(texture, want);
      layout = want;
    }
  };
  if (!into_texture && copy_mode == 2) {
    plume::RenderPipeline *masked = Pipeline(s, surface->format, 3u);
    plume::RenderPipeline *back = masked ? Pipeline(s, surface->format, 4u) : nullptr;
    plume::RenderFramebuffer *target_mask = back ? TargetFramebuffer(s, surface, true) : nullptr;
    const uint32_t surface_slot = SurfaceSampleSlotLocked(surface);
    if (!target_mask || !f.mask_framebuffer || surface_slot == kInvalidDescriptor)
      return false;
    gpu_profile::Mark(s, kLabel);
    transition(surface->texture.get(), surface->layout, plume::RenderTextureLayout::SHADER_READ);
    transition(f.texture.get(), f.layout, plume::RenderTextureLayout::COLOR_WRITE);
    transition(f.mask.get(), f.mask_layout, plume::RenderTextureLayout::DEPTH_WRITE);
    if (count)
      cmd->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, barriers, count);
    count = 0;
    UtilityPush push{};
    push.scale[0] = 1.0f / float(width);
    push.scale[1] = 1.0f / float(height);
    push.texture_index = surface_slot;
    push.sampler_index = kLinearClampSamplerSlot;
    push.param0 = banjo::renut_gpu::FxaaThreshold();
    push.param1 = banjo::renut_gpu::FxaaThresholdMin();
    cmd->setGraphicsPipelineLayout(s.utility_layout.get());
    cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
    cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);
    cmd->setFramebuffer(f.mask_framebuffer.get());
    cmd->clearDepthStencil(true, false, 0.0f, 0);
    cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height), 1.0f, 1.0f));
    cmd->setScissors(plume::RenderRect(0, 0, int32_t(width), int32_t(height)));
    cmd->setPipeline(masked);
    BindUtilityTextures(cmd, push, 1);
    cmd->setGraphicsPushConstants(0, &push, 0, sizeof(push));
    cmd->drawInstanced(3, 1, 0, 0);
    gpu_profile::Mark(s, kCopyLabel);
    transition(f.texture.get(), f.layout, plume::RenderTextureLayout::SHADER_READ);
    transition(surface->texture.get(), surface->layout, plume::RenderTextureLayout::COLOR_WRITE);
    if (count)
      cmd->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, barriers, count);
    count = 0;
    UtilityPush back_push{};
    back_push.scale[0] = 1.0f / float(width);
    back_push.scale[1] = 1.0f / float(height);
    back_push.texture_index = f.slot;
    back_push.sampler_index = kPointClampSamplerSlot;
    cmd->setFramebuffer(target_mask);
    cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height), 0.5f, 0.5f));
    cmd->setPipeline(back);
    cmd->setGraphicsPushConstants(0, &back_push, 0, sizeof(back_push));
    cmd->drawInstanced(3, 1, 0, 0);
    ++surface->writes;
    return true;
  }
  cmd->setGraphicsPipelineLayout(s.utility_layout.get());
  cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
  cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);
  if (!into_texture && copy_mode == 1) {
    gpu_profile::Mark(s, kCopyLabel);
    transition(surface->texture.get(), surface->layout, plume::RenderTextureLayout::SHADER_READ);
    transition(f.texture.get(), f.layout, plume::RenderTextureLayout::COLOR_WRITE);
    if (count)
      cmd->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, barriers, count);
    count = 0;
    const uint32_t surface_slot = SurfaceSampleSlotLocked(surface);
    if (surface_slot == kInvalidDescriptor)
      return false;
    UtilityPush copy{};
    copy.scale[0] = 1.0f / float(width);
    copy.scale[1] = 1.0f / float(height);
    copy.texture_index = surface_slot;
    copy.sampler_index = kPointClampSamplerSlot;
    cmd->setFramebuffer(f.texture_framebuffer.get());
    cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height)));
    cmd->setScissors(plume::RenderRect(0, 0, int32_t(width), int32_t(height)));
    cmd->setPipeline(copy_pipeline);
    cmd->setGraphicsPushConstants(0, &copy, 0, sizeof(copy));
    cmd->drawInstanced(3, 1, 0, 0);
    transition(f.texture.get(), f.layout, plume::RenderTextureLayout::SHADER_READ);
    transition(surface->texture.get(), surface->layout, plume::RenderTextureLayout::COLOR_WRITE);
  } else if (!into_texture) {
    gpu_profile::Mark(s, kCopyLabel);
    transition(surface->texture.get(), surface->layout, plume::RenderTextureLayout::COPY_SOURCE);
    transition(f.texture.get(), f.layout, plume::RenderTextureLayout::COPY_DEST);
    if (count)
      cmd->barriers(plume::RenderBarrierStage::COPY, nullptr, 0, barriers, count);
    count = 0;
    const plume::RenderBox box(0, 0, int32_t(width), int32_t(height));
    cmd->copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(f.texture.get()),
                           plume::RenderTextureCopyLocation::Subresource(surface->texture.get()), 0, 0, 0, &box);
    transition(f.texture.get(), f.layout, plume::RenderTextureLayout::SHADER_READ);
    transition(surface->texture.get(), surface->layout, plume::RenderTextureLayout::COLOR_WRITE);
  } else {
    transition(surface->texture.get(), surface->layout, plume::RenderTextureLayout::SHADER_READ);
    transition(f.texture.get(), f.layout, plume::RenderTextureLayout::COLOR_WRITE);
  }
  if (count)
    cmd->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, barriers, count);
  count = 0;
  gpu_profile::Mark(s, kLabel);

  UtilityPush push{};
  push.scale[0] = 1.0f / float(width);
  push.scale[1] = 1.0f / float(height);
  push.translate[0] = float(width);
  push.translate[1] = float(height);
  push.texture_index = source_slot;
  push.sampler_index = kLinearClampSamplerSlot;
  push.param0 = banjo::renut_gpu::FxaaThreshold();
  push.param1 = banjo::renut_gpu::FxaaThresholdMin();
  cmd->setFramebuffer(framebuffer);
  cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height)));
  cmd->setScissors(plume::RenderRect(0, 0, int32_t(width), int32_t(height)));
  cmd->setPipeline(pipeline);
  BindUtilityTextures(cmd, push, 1);
  cmd->setGraphicsPushConstants(0, &push, 0, sizeof(push));
  cmd->drawInstanced(3, 1, 0, 0);

  if (into_texture) {
    transition(f.texture.get(), f.layout, plume::RenderTextureLayout::SHADER_READ);
    if (count)
      cmd->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, barriers, count);
    if (slot)
      *slot = f.slot;
  } else {
    ++surface->writes;
  }
  return true;
}

}
