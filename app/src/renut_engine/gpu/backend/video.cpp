#include "renut_engine/gpu/backend/video.h"

bool SsasrPresentComputeOn();
#include "renut_engine/gpu/host_batch.h"

#include <cstdio>
#include <mutex>
#include <deque>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <system_error>
#include <vector>
#include <algorithm>
#include <functional>
#include <set>
#include <atomic>
#include <chrono>
#include <string>
#include <fmt/format.h>

#if defined(_WIN32)
#include <io.h>
#include <share.h>
#endif

#include <plume_render_interface.h>
#include <plume_render_interface_builders.h>

#include "renut_engine/perf/frame_stats.h"
#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/gpu_profile.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/backend/native_window.h"
#include "renut_engine/gpu/render/pipeline.h"
#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/backend/video_internal.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/ultimate.h"
#include "renut_engine/gpu/banjo_renut_record.h"
#include "renut_engine/gpu/render/surfaces.h"
#include "renut_engine/gpu/render/textures.h"
#include <rex/frame_latency.h>
#include <rex/cvar.h>
#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>
#endif

#include "host_shaders/depth_resolve_ms_ps.spirv.h"
#include "host_shaders/depth_resolve_ps.spirv.h"
#include "host_shaders/depth_resolve_float_ps.spirv.h"
#include "host_shaders/present_ps.spirv.h"
#include "host_shaders/present_lut_ps.spirv.h"
#include "host_shaders/present_vs.spirv.h"
#include "host_shaders/rectangle_list_gs.spirv.h"
#include "host_shaders/point_sprite_gs.spirv.h"
#include "host_shaders/rectangle_list_noclip_gs.spirv.h"
#include "host_shaders/point_sprite_noclip_gs.spirv.h"
#include "host_shaders/point_sprite_lean_gs.spirv.h"
#include "host_shaders/point_sprite_lean_noclip_gs.spirv.h"
#include "host_shaders/stream_convert_cs.spirv.h"
#include "host_shaders/fetch_copy_cs.spirv.h"
#include "host_shaders/texel_readback_cs.spirv.h"
#include "host_shaders/rcp_table_cs.spirv.h"
#include "host_shaders/rcp_mantissa_cs.spirv.h"
#include "host_shaders/present_lut_cs.spirv.h"
#include "host_shaders/target_readback_cs.spirv.h"
#include "host_shaders/texture_mip_ps.spirv.h"
#include "host_shaders/resolve_copy_ps.spirv.h"
#include "host_shaders/resolve_ms2_ps.spirv.h"
#include "host_shaders/resolve_ms4_ps.spirv.h"
#include "host_shaders/stencil_from_colour_ps.spirv.h"
#include "host_shaders/view_fp10_encode_ps.spirv.h"
#include "host_shaders/view_fp10_encode_1x_ps.spirv.h"
#include "host_shaders/view_fp10_decode_ps.spirv.h"
#include "host_shaders/view_fp10_decode_m0_ps.spirv.h"
#include "host_shaders/s4ep2_view_bits_ps.spirv.h"
#include "host_shaders/sample_grid_resolve_ps.spirv.h"
#include "host_shaders/edram_inherit_ps.spirv.h"
#include "host_shaders/edram_inherit_src_ms_ps.spirv.h"
#include "host_shaders/edram_inherit_dst_ms_ps.spirv.h"
#include "host_shaders/edram_inherit_ms_ms_ps.spirv.h"
#if defined(PLUME_DEKO3D)
#include "host_shaders/depth_resolve_ms_ps.deko3d.h"
#include "host_shaders/depth_resolve_ps.deko3d.h"
#include "host_shaders/depth_resolve_float_ps.deko3d.h"
#include "host_shaders/present_ps.deko3d.h"
#include "host_shaders/present_lut_ps.deko3d.h"
#include "host_shaders/present_vs.deko3d.h"
#include "host_shaders/rectangle_list_gs.deko3d.h"
#include "host_shaders/point_sprite_gs.deko3d.h"
#include "host_shaders/rectangle_list_noclip_gs.deko3d.h"
#include "host_shaders/point_sprite_noclip_gs.deko3d.h"
#include "host_shaders/point_sprite_lean_gs.deko3d.h"
#include "host_shaders/point_sprite_lean_noclip_gs.deko3d.h"
#include "host_shaders/stream_convert_cs.deko3d.h"
#include "host_shaders/fetch_copy_cs.deko3d.h"
#include "host_shaders/texel_readback_cs.deko3d.h"
#include "host_shaders/rcp_table_cs.deko3d.h"
#include "host_shaders/rcp_mantissa_cs.deko3d.h"
#include "host_shaders/present_lut_cs.deko3d.h"
#include "host_shaders/target_readback_cs.deko3d.h"
#include "host_shaders/texture_mip_ps.deko3d.h"
#include "host_shaders/resolve_copy_ps.deko3d.h"
#include "host_shaders/resolve_ms2_ps.deko3d.h"
#include "host_shaders/resolve_ms4_ps.deko3d.h"
#include "host_shaders/stencil_from_colour_ps.deko3d.h"
#include "host_shaders/view_fp10_encode_ps.deko3d.h"
#include "host_shaders/view_fp10_encode_1x_ps.deko3d.h"
#include "host_shaders/view_fp10_decode_ps.deko3d.h"
#include "host_shaders/view_fp10_decode_m0_ps.deko3d.h"
#include "host_shaders/s4ep2_view_bits_ps.deko3d.h"
#include "host_shaders/sample_grid_resolve_ps.deko3d.h"
#include "host_shaders/edram_inherit_ps.deko3d.h"
#include "host_shaders/edram_inherit_src_ms_ps.deko3d.h"
#include "host_shaders/edram_inherit_dst_ms_ps.deko3d.h"
#include "host_shaders/edram_inherit_ms_ms_ps.deko3d.h"
#endif
#if defined(_WIN32)
#include "host_shaders/depth_resolve_ms_ps.dxil.h"
#include "host_shaders/depth_resolve_ps.dxil.h"
#include "host_shaders/depth_resolve_float_ps.dxil.h"
#include "host_shaders/present_ps.dxil.h"
#include "host_shaders/present_lut_ps.dxil.h"
#include "host_shaders/present_vs.dxil.h"
#include "host_shaders/rectangle_list_gs.dxil.h"
#include "host_shaders/point_sprite_gs.dxil.h"
#include "host_shaders/rectangle_list_noclip_gs.dxil.h"
#include "host_shaders/point_sprite_noclip_gs.dxil.h"
#include "host_shaders/point_sprite_lean_gs.dxil.h"
#include "host_shaders/point_sprite_lean_noclip_gs.dxil.h"
#include "host_shaders/stream_convert_cs.dxil.h"
#include "host_shaders/fetch_copy_cs.dxil.h"
#include "host_shaders/texel_readback_cs.dxil.h"
#include "host_shaders/rcp_table_cs.dxil.h"
#include "host_shaders/rcp_mantissa_cs.dxil.h"
#include "host_shaders/present_lut_cs.dxil.h"
#include "host_shaders/target_readback_cs.dxil.h"
#include "host_shaders/texture_mip_ps.dxil.h"
#include "host_shaders/resolve_copy_ps.dxil.h"
#include "host_shaders/resolve_ms2_ps.dxil.h"
#include "host_shaders/resolve_ms4_ps.dxil.h"
#include "host_shaders/stencil_from_colour_ps.dxil.h"
#include "host_shaders/view_fp10_encode_ps.dxil.h"
#include "host_shaders/view_fp10_encode_1x_ps.dxil.h"
#include "host_shaders/view_fp10_decode_ps.dxil.h"
#include "host_shaders/view_fp10_decode_m0_ps.dxil.h"
#include "host_shaders/s4ep2_view_bits_ps.dxil.h"
#include "host_shaders/sample_grid_resolve_ps.dxil.h"
#include "host_shaders/edram_inherit_ps.dxil.h"
#include "host_shaders/edram_inherit_src_ms_ps.dxil.h"
#include "host_shaders/edram_inherit_dst_ms_ps.dxil.h"
#include "host_shaders/edram_inherit_ms_ms_ps.dxil.h"
#endif

REXCVAR_DEFINE_BOOL(dmc_upload_ring_reclaim, true, "Banjo/Renut",
                    "An upload chunk that could not be made: cold, parked and pooled textures released and deko3d's spare "
                    "GPU memory given back, the chunk tried again, then smaller chunks (8 MB, 4 MB, the request). false: "
                    "one try, the upload failing as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(dmc_upload_ring_fail_inject, 0, "Banjo/Debug",
                     "A test of dmc_upload_ring_reclaim: every this many new upload chunks, the full-size tries are "
                     "refused as a driver short of memory would (0: off; a test run only)")
    .range(0, 100000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_stage_submit, true, "Banjo/Enhancements",
                    "deko3d command stage (banjo_deko3d_command_stage): the stage ends the frame's list, submits it "
                    "(once the ring cleaner has its ranges) and presents, in stream order: the render thread hands the "
                    "frame over and goes on, instead of waiting for the stage to play the frame's last commands. "
                    "In-run A/B target 183 (its off half: the render thread drains, ends and submits as before)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(sasrt_ring_cleaner_take_over, true, "Banjo/Enhancements",
                    "From sasrt-nx: a submit that needs the range the ring cleaner thread is cleaning cleans it itself (a "
                    "cache clean by address, repeatable) instead of waiting for the thread, which runs at the lowest "
                    "priority on the system core and was kept off it for 280-350 ms at SASRT's race start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(asura_renut_null_texel_opaque, false, "Banjo/Renut",
                    "From asura-nx: an unbound texture reads (0, 0, 0, 1), not (0, 0, 0, 0). false: as before. Read at "
                    "start")
    .lifecycle(::rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(asura_renut_set_texture_null_clears_fetch, false, "Banjo/Renut",
                    "From asura-nx: SetTexture(NULL) clears the slot's fetch constant type (an unbound slot); this "
                    "overrides rr6_fetch_over_pointer for SetTexture(NULL). false: the fetch constant left as it was, as "
                    "before. Read at start")
    .lifecycle(::rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(pacman_renut_double_buffer, false, "PacMan/Renderer",
                    "Renut's renderer: a swapchain of 2 images instead of 3 (input latency: a finished frame is shown at "
                    "the next refresh instead of queueing behind one already waiting). A frame that misses a refresh then "
                    "waits a whole one. Takes effect at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu {

bool PreshaderRcpWanted();

plume::RenderTexture *g_s4_slot_textures[kTextureDescriptorCount] = {};
static bool S4SlotTableOn() {
  static const bool on = REXCVAR_QUERY(bool, s4ep2_frame_capture);
  return on;
}

VideoState *g_state = nullptr;

VideoState &StateSlow() {
  static VideoState s;
  g_state = &s;
  return s;
}

namespace {
void NoteTextureSlotDims(VideoState &s, uint32_t slot, plume::RenderTexture *texture, plume::RenderTextureView *view);

constexpr plume::RenderFormat kSwapChainFormat = plume::RenderFormat::B8G8R8A8_UNORM;

bool BuildUtilityLayout(VideoState &s) {
  plume::RenderDescriptorSetBuilder textures;
  textures.begin();
  textures.addTexture(0, kTextureDescriptorCount);
  textures.end(true, kTextureDescriptorCount);

  plume::RenderDescriptorSetBuilder samplers;
  samplers.begin();
  samplers.addSampler(0, kSamplerDescriptorCount);
  samplers.end(true, kSamplerDescriptorCount);

  s.texture_set = textures.create(s.device.get());
  s.sampler_set = samplers.create(s.device.get());
  if (!s.texture_set || !s.sampler_set) {
    RGPU_ERROR("Bindless descriptor set creation failed");
    return false;
  }
  s.texture_slot_used.assign(kTextureDescriptorCount, false);
  s.sampler_slot_used.assign(kSamplerDescriptorCount, false);
  s.texture_slot_used[kNullTextureSlot] = true;
  s.sampler_slot_used[kLinearClampSamplerSlot] = true;
  s.sampler_slot_used[kPointClampSamplerSlot] = true;

  plume::RenderPipelineLayoutBuilder layout;
  layout.begin(false, true);
  layout.addDescriptorSet(textures);
  layout.addDescriptorSet(samplers);
  layout.addDescriptorSet(textures);
  layout.addPushConstant(0, 2, sizeof(UtilityPush),
                         plume::RenderShaderStageFlag::VERTEX |
                             plume::RenderShaderStageFlag::PIXEL);
  layout.end();
  s.utility_layout = layout.create(s.device.get());
  if (!s.utility_layout) {
    RGPU_ERROR("Utility pipeline layout creation failed");
    return false;
  }
  return true;
}

bool BuildSamplers(VideoState &s) {
  plume::RenderSamplerDesc linear;
  linear.minFilter = plume::RenderFilter::LINEAR;
  linear.magFilter = plume::RenderFilter::LINEAR;
  linear.mipmapMode = plume::RenderMipmapMode::LINEAR;
  linear.addressU = linear.addressV = linear.addressW = plume::RenderTextureAddressMode::CLAMP;
  s.linear_clamp_sampler = s.device->createSampler(linear);

  plume::RenderSamplerDesc point = linear;
  point.minFilter = plume::RenderFilter::NEAREST;
  point.magFilter = plume::RenderFilter::NEAREST;
  point.mipmapMode = plume::RenderMipmapMode::NEAREST;
  s.point_clamp_sampler = s.device->createSampler(point);

  if (!s.linear_clamp_sampler || !s.point_clamp_sampler) {
    RGPU_ERROR("Sampler creation failed");
    return false;
  }
  s.sampler_set->setSampler(kLinearClampSamplerSlot, s.linear_clamp_sampler.get());
  s.sampler_set->setSampler(kPointClampSamplerSlot, s.point_clamp_sampler.get());
  for (uint32_t slot = kPointClampSamplerSlot + 1; slot < kFirstDynamicSamplerSlot; ++slot)
    s.sampler_set->setSampler(slot, s.linear_clamp_sampler.get());
  return true;
}

bool BuildNullTexture(VideoState &s) {
  constexpr auto kFormat = plume::RenderFormat::R8G8B8A8_UNORM;
  s.null_texture = s.device->createTexture(plume::RenderTextureDesc::Texture2D(1, 1, 1, kFormat));
  s.null_texture_3d =
      s.device->createTexture(plume::RenderTextureDesc::Texture3D(1, 1, 1, 1, kFormat));
  s.null_texture_cube = s.device->createTexture(plume::RenderTextureDesc::Texture(
      plume::RenderTextureDimension::TEXTURE_2D, 1, 1, 1, 1, 6, kFormat,
      plume::RenderTextureFlag::CUBE));
  if (!s.null_texture || !s.null_texture_3d || !s.null_texture_cube) {
    RGPU_ERROR("Null texture creation failed");
    return false;
  }
  s.null_texture->setName("renut null texture");
  s.null_texture_3d->setName("renut null texture 3d");
  s.null_texture_cube->setName("renut null texture cube");
  s.null_texture_view =
      s.null_texture->createTextureView(plume::RenderTextureViewDesc::Texture2D(kFormat));
  s.null_texture_3d_view =
      s.null_texture_3d->createTextureView(plume::RenderTextureViewDesc::Texture3D(kFormat));
  s.null_texture_cube_view =
      s.null_texture_cube->createTextureView(plume::RenderTextureViewDesc::TextureCube(kFormat));
  if (!s.null_texture_view || !s.null_texture_3d_view || !s.null_texture_cube_view)
    return false;
  for (uint32_t i = 0; i < kTextureDescriptorCount; ++i) {
    s.texture_set->setTexture(i, s.null_texture.get(), plume::RenderTextureLayout::SHADER_READ,
                              s.null_texture_view.get());
  }
  s.texture_set->setTexture(kNullTexture3DSlot, s.null_texture_3d.get(),
                            plume::RenderTextureLayout::SHADER_READ, s.null_texture_3d_view.get());
  s.texture_set->setTexture(kNullTextureCubeSlot, s.null_texture_cube.get(),
                            plume::RenderTextureLayout::SHADER_READ,
                            s.null_texture_cube_view.get());
  s.texture_slot_used[kNullTexture3DSlot] = true;
  s.texture_slot_used[kNullTextureCubeSlot] = true;
  s.texture_slot_dims.assign(kTextureDescriptorCount, std::array<uint32_t, 3>{});
  {
    std::array<uint32_t, 3> null_dims{};
#if defined(PLUME_DEKO3D)
    plume::Deko3DViewQuerySize(s.null_texture.get(), s.null_texture_view.get(), null_dims.data());
#endif
    s.texture_slot_dims.assign(kTextureDescriptorCount, null_dims);
    const bool null_ok = null_dims[0] && null_dims[1] && null_dims[0] <= 16384 && null_dims[1] <= 16384;
    s.texture_slot_dims_ok.assign(kTextureDescriptorCount, uint8_t(null_ok));
    NoteTextureSlotDims(s, kNullTexture3DSlot, s.null_texture_3d.get(), s.null_texture_3d_view.get());
    NoteTextureSlotDims(s, kNullTextureCubeSlot, s.null_texture_cube.get(), s.null_texture_cube_view.get());
  }
  if (banjo::renut_gpu::PoisonSlotsOn()) {
    s.poison_texture = s.device->createTexture(plume::RenderTextureDesc::Texture2D(1, 1, 1, kFormat));
    if (s.poison_texture) {
      s.poison_texture->setName("banjo-nx poison texture");
      s.poison_texture_view =
          s.poison_texture->createTextureView(plume::RenderTextureViewDesc::Texture2D(kFormat));
    }
    if (!s.poison_texture_view)
      s.poison_texture.reset();
  }
  return true;
}

constexpr uint32_t kRcpTableCount = 16384;
constexpr uint32_t kRcpMantissas = 8388608u, kRcpTests = 4096u, kMinMaxTests = 16u;
constexpr uint32_t kRcpMantissaWords = kRcpMantissas + kRcpTests + 2u * kMinMaxTests;
void CompleteRcpMantissasLocked(VideoState &s);
void RequestRcpTableLocked(VideoState &s) {
  s.rcp_table_requested = true;
#if defined(PLUME_DEKO3D)
  if (!IsDeko3D() || !s.rcp_table_pipeline || !s.target_readback_layout)
    return;
  s.rcp_table_buffer = s.device->createBuffer(plume::RenderBufferDesc::ReadbackBuffer(kRcpTableCount * 4));
  if (!s.rcp_table_buffer)
    return;
  s.rcp_table_set = detail::CreateTargetReadbackSet(s);
  if (!s.rcp_table_set)
    return;
  s.rcp_table_set->setBuffer(0, s.rcp_table_buffer.get());
  plume::RenderCommandList *cmd = s.command_list;
  cmd->setComputePipelineLayout(s.target_readback_layout.get());
  cmd->setPipeline(s.rcp_table_pipeline.get());
  cmd->setComputeDescriptorSet(s.texture_set.get(), 0);
  cmd->setComputeDescriptorSet(s.rcp_table_set.get(), 1);
  uint32_t push[8] = {kRcpTableCount, 0, 0, 0, 0, 0, 0, 0};
  static_assert(sizeof(push) == sizeof(TargetReadbackPush));
  cmd->setComputePushConstants(0, push, 0, sizeof(push));
  cmd->dispatch(kRcpTableCount / 64, 1, 1);
  if (s.rcp_mantissa_pipeline && PreshaderRcpWanted()) {
    s.rcp_mantissa_buffer =
        s.device->createBuffer(plume::RenderBufferDesc::ReadbackBuffer(uint64_t(kRcpMantissaWords) * 4));
    s.rcp_mantissa_set = s.rcp_mantissa_buffer ? detail::CreateTargetReadbackSet(s) : nullptr;
    if (s.rcp_mantissa_set) {
      s.rcp_mantissa_set->setBuffer(0, s.rcp_mantissa_buffer.get());
      cmd->setPipeline(s.rcp_mantissa_pipeline.get());
      cmd->setComputeDescriptorSet(s.rcp_mantissa_set.get(), 1);
      uint32_t none[8] = {};
      cmd->setComputePushConstants(0, none, 0, sizeof(none));
      cmd->dispatch((kRcpMantissas + kRcpTests + kMinMaxTests + 255) / 256, 1, 1);
    }
  }
  banjo::renut_gpu::record::FlushL2(cmd);
  s.rcp_table_slot = int(s.frame);
#endif
}

constexpr uint32_t kRcpSpecial[32] = {
    0x00000000u, 0x80000000u, 0x7F800000u, 0xFF800000u, 0x7FC00000u, 0x7FFFFFFFu, 0x00000001u, 0x807FFFFFu,
    0x00800000u, 0x80800000u, 0x7F7FFFFFu, 0xFF7FFFFFu, 0x7E800000u, 0x7EC00000u, 0x7F000000u, 0x7F400000u,
    0x3F800000u, 0xBF800000u, 0x40000000u, 0x3F000000u, 0x40400000u, 0x3FC00000u, 0x00FFFFFFu, 0x01000000u,
    0x7E7FFFFFu, 0x7EFFFFFFu, 0x3F7FFFFFu, 0x3F800001u, 0x447A0000u, 0x3A83126Fu, 0x4B800000u, 0x34000000u};
constexpr uint32_t kMinMaxA[16] = {
    0x7FC00000u, 0x3F800000u, 0x00000000u, 0x80000000u, 0x7FC00000u, 0xFF7FFFFFu, 0x7F800000u, 0xFF800000u,
    0x00000001u, 0x80000001u, 0x3F800000u, 0xBF800000u, 0x7FC00000u, 0x7F7FFFFFu, 0x80000000u, 0x3F000000u};
constexpr uint32_t kMinMaxB[16] = {
    0x3F800000u, 0x7FC00000u, 0x80000000u, 0x00000000u, 0xFF7FFFFFu, 0x7FC00000u, 0x7F7FFFFFu, 0xFF7FFFFFu,
    0x00000000u, 0x00000000u, 0x40000000u, 0x3F800000u, 0x7FC00000u, 0x7F800000u, 0x3F800000u, 0xBF000000u};
uint32_t RcpTestInput(uint32_t k) {
  if (k < 32u)
    return kRcpSpecial[k];
  const uint32_t h = k * 2654435761u;
  const uint32_t e = 1u + (h >> 24) % 254u;
  const uint32_t m = (h * 2246822519u) >> 9;
  return ((k & 1u) << 31) | (e << 23) | (m & 0x7FFFFFu);
}

void CompleteRcpMantissasLocked(VideoState &s) {
#if defined(PLUME_DEKO3D)
  if (!s.rcp_mantissa_buffer)
    return;
  const plume::RenderRange range(0, uint64_t(kRcpMantissaWords) * 4);
  const auto *data = static_cast<const uint32_t *>(s.rcp_mantissa_buffer->map(0, &range));
  if (!data) {
    RGPU_WARN("[ssasr] reciprocal model: the readback buffer did not map (preshader reciprocals off)");
    s.rcp_mantissa_buffer.reset();
    return;
  }
  const bool table_ok = plume::Deko3DSetRcpMantissas(data);
  uint32_t rcp_bad = 0, minmax_bad = 0, first_bad = 0, first_bad_got = 0;
  for (uint32_t k = 0; k < kRcpTests; ++k) {
    const uint32_t in = RcpTestInput(k), got = data[kRcpMantissas + k], want = plume::Deko3DGpuRcp(in);
    if (got != want && !rcp_bad++) {
      first_bad = in;
      first_bad_got = got;
    }
  }
  uint32_t ties = 0;
  for (uint32_t t = 0; t < kMinMaxTests; ++t) {
    const uint32_t a = kMinMaxA[t], b = kMinMaxB[t];
    const uint32_t mn = data[kRcpMantissas + kRcpTests + 2 * t], mx = data[kRcpMantissas + kRcpTests + 2 * t + 1];
    const auto flushed_zero = [](uint32_t v) { return (v & 0x7F800000u) == 0; };
    const auto nan = [](uint32_t v) { return (v & 0x7F800000u) == 0x7F800000u && (v & 0x7FFFFFu); };
    if ((flushed_zero(a) && flushed_zero(b)) || (nan(a) && nan(b))) {
      ++ties;
      continue;
    }
    minmax_bad += (mn != plume::Deko3DGpuMinMax(a, b, false)) + (mx != plume::Deko3DGpuMinMax(a, b, true));
  }
  s.rcp_mantissa_buffer->unmap();
  s.rcp_mantissa_buffer.reset();
  const bool ready = table_ok && rcp_bad == 0 && minmax_bad == 0;
  plume::Deko3DSetRcpModelReady(ready);
  RGPU_INFO("[ssasr] reciprocal model: the GPU's reciprocals of 2^23 significands {}; {} test reciprocals of {} differ "
            "from the model (first: {:08X} -> {:08X}), {} min / max of {} ({} pairs of zeros or NaNs not tested): {} "
            "(ssasr_gpu_preshader_rcp)",
            table_ok ? "taken" : "not taken (too many beyond an ulp)", rcp_bad, kRcpTests, first_bad, first_bad_got,
            minmax_bad, 2 * (kMinMaxTests - ties), ties, ready ? "on" : "off");
#else
  (void)s;
#endif
}

void CompleteRcpTableLocked(VideoState &s, uint32_t slot) {
#if defined(PLUME_DEKO3D)
  if (s.rcp_table_slot != int(slot) || !s.rcp_table_buffer)
    return;
  s.rcp_table_slot = -1;
  CompleteRcpMantissasLocked(s);
  const plume::RenderRange range(0, uint64_t(kRcpTableCount) * 4);
  const auto *data = static_cast<const uint32_t *>(s.rcp_table_buffer->map(0, &range));
  if (!data) {
    RGPU_WARN("[ssasr] reciprocal table: the readback buffer did not map (pass rcptab off)");
    return;
  }
  std::vector<uint32_t> bits(data, data + kRcpTableCount);
  s.rcp_table_buffer->unmap();
  uint32_t exact = 0, pow2_exact = 0, pow2 = 0, worst = 0, sane = 0;
  for (uint32_t n = 1; n <= kRcpTableCount; ++n) {
    const float want = float(1.0 / double(n));
    uint32_t want_bits;
    std::memcpy(&want_bits, &want, 4);
    const uint32_t got = bits[n - 1];
    const uint32_t ulps = got > want_bits ? got - want_bits : want_bits - got;
    exact += ulps == 0;
    worst = std::max(worst, ulps);
    sane += ulps <= 4;
    if ((n & (n - 1)) == 0) {
      ++pow2;
      pow2_exact += ulps == 0;
    }
  }
  if (sane != kRcpTableCount) {
    RGPU_WARN("[ssasr] reciprocal table: {} of {} within 4 ulps of 1/n (worst {}): not taken (pass rcptab off)", sane,
              kRcpTableCount, worst);
    return;
  }
  plume::Deko3DSetRcpTable(bits.data(), kRcpTableCount);
  RGPU_INFO("[ssasr] reciprocal table: the GPU's 1/n for n = 1..{}: {} correctly rounded, the rest at most {} ulps "
            "away; powers of two {} of {} exact (ssasr_gpu_texel_step_rcp)",
            kRcpTableCount, exact, worst, pow2_exact, pow2);
#else
  (void)s;
  (void)slot;
#endif
}

bool InitializeNullTextures(VideoState &s) {
  UploadAllocation zero = s.uploads[s.frame].Allocate(256, 512);
  if (!zero)
    return false;
  std::memset(zero.cpu, 0, 256);
  if (REXCVAR_GET(asura_renut_null_texel_opaque))
    static_cast<uint8_t *>(zero.cpu)[3] = 0xFF;
  plume::RenderCommandList *cmd = s.command_list;
  plume::RenderTexture *textures[] = {s.null_texture.get(), s.null_texture_3d.get(),
                                      s.null_texture_cube.get()};
  const uint32_t slices[] = {1, 1, 6};
  for (uint32_t t = 0; t < 3; ++t) {
    cmd->barriers(plume::RenderBarrierStage::COPY,
                  plume::RenderTextureBarrier(textures[t], plume::RenderTextureLayout::COPY_DEST));
    for (uint32_t slice = 0; slice < slices[t]; ++slice) {
      cmd->copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(textures[t], 0, slice),
                             plume::RenderTextureCopyLocation::PlacedFootprint(
                                 zero.ref.ref, plume::RenderFormat::R8G8B8A8_UNORM, 1, 1, 1, 64,
                                 zero.ref.offset));
    }
    cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                  plume::RenderTextureBarrier(textures[t], plume::RenderTextureLayout::SHADER_READ));
  }
  if (s.poison_texture) {
    UploadAllocation magenta = s.uploads[s.frame].Allocate(256, 512);
    if (!magenta)
      return false;
    const uint8_t texel[4] = {0xFF, 0x00, 0xFF, 0xFF};
    std::memset(magenta.cpu, 0, 256);
    std::memcpy(magenta.cpu, texel, sizeof(texel));
    cmd->barriers(plume::RenderBarrierStage::COPY,
                  plume::RenderTextureBarrier(s.poison_texture.get(), plume::RenderTextureLayout::COPY_DEST));
    cmd->copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(s.poison_texture.get(), 0, 0),
                           plume::RenderTextureCopyLocation::PlacedFootprint(
                               magenta.ref.ref, plume::RenderFormat::R8G8B8A8_UNORM, 1, 1, 1, 64,
                               magenta.ref.offset));
    cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                  plume::RenderTextureBarrier(s.poison_texture.get(), plume::RenderTextureLayout::SHADER_READ));
  }
  return true;
}

bool BuildPresentPipeline(VideoState &s) {
  s.present_vs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(present_vs), "present_vs");
  s.present_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(present_ps), "present_ps");
  if (!s.present_vs || !s.present_ps)
    return false;

  plume::RenderGraphicsPipelineDesc desc;
  desc.pipelineLayout = s.utility_layout.get();
  desc.vertexShader = s.present_vs.get();
  desc.pixelShader = s.present_ps.get();
  desc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
  desc.cullMode = plume::RenderCullMode::NONE;
  desc.renderTargetCount = 1;
  desc.renderTargetFormat[0] = kSwapChainFormat;
  desc.renderTargetBlend[0] = plume::RenderBlendDesc::Copy();
  desc.depthTargetFormat = plume::RenderFormat::UNKNOWN;
  s.present_pipeline = s.device->createGraphicsPipeline(desc);
  if (!s.present_pipeline) {
    RGPU_ERROR("Present pipeline creation failed");
    return false;
  }
  s.present_pipeline->setName("renut present");
  s.present_lut_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(present_lut_ps), "present_lut_ps");
  if (s.present_lut_ps) {
    desc.pixelShader = s.present_lut_ps.get();
    s.present_lut_pipeline = s.device->createGraphicsPipeline(desc);
    if (s.present_lut_pipeline)
      s.present_lut_pipeline->setName("renut present (gamma table)");
  }
  return true;
}

bool BuildDepthResolvePipelines(VideoState &s) {
  s.resolve_copy_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(resolve_copy_ps), "resolve_copy_ps");
  if (REXCVAR_QUERY(bool, renut_ms_resolve_draw)) {
    s.resolve_ms_ps[0] = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(resolve_ms2_ps), "resolve_ms2_ps");
    s.resolve_ms_ps[1] = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(resolve_ms4_ps), "resolve_ms4_ps");
  }
  s.stencil_from_colour_ps =
      CreateHostShader(s.device.get(), RENUT_HOST_SHADER(stencil_from_colour_ps), "stencil_from_colour_ps");
  s.view_fp10_encode_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(view_fp10_encode_ps), "view_fp10_encode_ps");
  if (REXCVAR_QUERY(bool, asura_renut_view_sync_32bpp)) {
    s.view_fp10_encode_1x_ps =
        CreateHostShader(s.device.get(), RENUT_HOST_SHADER(view_fp10_encode_1x_ps), "view_fp10_encode_1x_ps");
    s.view_fp10_decode_ps =
        CreateHostShader(s.device.get(), RENUT_HOST_SHADER(view_fp10_decode_ps), "view_fp10_decode_ps");
    s.view_fp10_decode_m0_ps =
        CreateHostShader(s.device.get(), RENUT_HOST_SHADER(view_fp10_decode_m0_ps), "view_fp10_decode_m0_ps");
    if (REXCVAR_QUERY(bool, s4ep2_view_sync_32float))
      s.s4ep2_view_bits_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(s4ep2_view_bits_ps), "s4ep2_view_bits_ps");
  }
  s.sample_grid_resolve_ps =
      CreateHostShader(s.device.get(), RENUT_HOST_SHADER(sample_grid_resolve_ps), "sample_grid_resolve_ps");
  s.edram_inherit_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(edram_inherit_ps), "edram_inherit_ps");
  s.edram_inherit_src_ms_ps =
      CreateHostShader(s.device.get(), RENUT_HOST_SHADER(edram_inherit_src_ms_ps), "edram_inherit_src_ms_ps");
  s.edram_inherit_dst_ms_ps =
      CreateHostShader(s.device.get(), RENUT_HOST_SHADER(edram_inherit_dst_ms_ps), "edram_inherit_dst_ms_ps");
  s.edram_inherit_ms_ms_ps =
      CreateHostShader(s.device.get(), RENUT_HOST_SHADER(edram_inherit_ms_ms_ps), "edram_inherit_ms_ms_ps");
  s.depth_resolve_ps[0] =
      CreateHostShader(s.device.get(), RENUT_HOST_SHADER(depth_resolve_ps), "depth_resolve_ps");
  s.depth_resolve_ps[1] = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(depth_resolve_ms_ps),
                                           "depth_resolve_ms_ps");
  for (uint32_t i = 0; i < 2; ++i) {
    if (!s.depth_resolve_ps[i])
      return false;
    plume::RenderGraphicsPipelineDesc desc;
    desc.pipelineLayout = s.utility_layout.get();
    desc.vertexShader = s.present_vs.get();
    desc.pixelShader = s.depth_resolve_ps[i].get();
    desc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
    desc.cullMode = plume::RenderCullMode::NONE;
    desc.renderTargetCount = 2;
    desc.renderTargetFormat[0] = kDepthResolveFormat;
    desc.renderTargetFormat[1] = kDepthResolveWordsFormat;
    desc.renderTargetBlend[0] = plume::RenderBlendDesc::Copy();
    desc.renderTargetBlend[1] = plume::RenderBlendDesc::Copy();
    desc.depthTargetFormat = plume::RenderFormat::UNKNOWN;
    s.depth_resolve_pipeline[i] = s.device->createGraphicsPipeline(desc);
    if (!s.depth_resolve_pipeline[i]) {
      RGPU_ERROR("Depth resolve pipeline creation failed");
      return false;
    }
    s.depth_resolve_pipeline[i]->setName(i ? "renut depth resolve (msaa)" : "renut depth resolve");
    desc.renderTargetBlend[1].renderTargetWriteMask = 0;
    s.depth_resolve_float_pipeline[i] = s.device->createGraphicsPipeline(desc);
    if (s.depth_resolve_float_pipeline[i])
      s.depth_resolve_float_pipeline[i]->setName(i ? "renut depth resolve, depth only (msaa)"
                                                   : "renut depth resolve, depth only");
    if (i == 0) {
      s.sasrt_depth_float_ps =
          CreateHostShader(s.device.get(), RENUT_HOST_SHADER(depth_resolve_float_ps), "depth_resolve_float_ps");
      if (s.sasrt_depth_float_ps) {
        desc.pixelShader = s.sasrt_depth_float_ps.get();
        s.sasrt_depth_float_pipeline = s.device->createGraphicsPipeline(desc);
      }
      if (s.sasrt_depth_float_pipeline)
        s.sasrt_depth_float_pipeline->setName("sasrt depth resolve, the float alone");
      if (s.sasrt_depth_float_ps && REXCVAR_QUERY(bool, dmc_gpu_depth_resolve_float_only_fb)) {
        plume::RenderGraphicsPipelineDesc float_only = desc;
        float_only.renderTargetCount = 1;
        s.sasrt_depth_float_only_pipeline = s.device->createGraphicsPipeline(float_only);
        if (s.sasrt_depth_float_only_pipeline)
          s.sasrt_depth_float_only_pipeline->setName("dmc depth resolve, the float alone, one target");
      }
    }
  }
  return true;
}

void BuildRectangleListShader(VideoState &s) {
  if (!s.device->getCapabilities().geometryShader) {
    RGPU_WARN("No geometry shader support; rectangle lists are drawn as triangle lists and "
              "point sprites as points");
    return;
  }
  s.rectangle_list_gs =
      CreateHostShader(s.device.get(), RENUT_HOST_SHADER(rectangle_list_gs), "rectangle_list_gs");
  s.point_sprite_gs =
      CreateHostShader(s.device.get(), RENUT_HOST_SHADER(point_sprite_gs), "point_sprite_gs");
  if (banjo::renut_gpu::IlomiloGsNoClipOn()) {
    s.rectangle_list_noclip_gs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(rectangle_list_noclip_gs),
                                                  "rectangle_list_noclip_gs");
    s.point_sprite_noclip_gs =
        CreateHostShader(s.device.get(), RENUT_HOST_SHADER(point_sprite_noclip_gs), "point_sprite_noclip_gs");
  }
#if defined(PLUME_DEKO3D)
  if (banjo::renut_gpu::PointLeanGsOn()) {
    s.point_sprite_lean_gs =
        CreateHostShader(s.device.get(), RENUT_HOST_SHADER(point_sprite_lean_gs), "point_sprite_lean_gs");
    if (s.point_sprite_noclip_gs)
      s.point_sprite_lean_noclip_gs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(point_sprite_lean_noclip_gs),
                                                       "point_sprite_lean_noclip_gs");
  }
#endif
}

plume::RenderDescriptorSetBuilder StreamConvertSetBuilder() {
  plume::RenderDescriptorSetBuilder buffers;
  buffers.begin();
  buffers.addReadWriteByteAddressBuffer(0, kStreamConvertBuffers);
  buffers.end();
  return buffers;
}

void BuildStreamConvertPipeline(VideoState &s) {
  plume::RenderPipelineLayoutBuilder layout;
  layout.begin(false, false);
  layout.addDescriptorSet(StreamConvertSetBuilder());
  layout.addPushConstant(0, 1, sizeof(StreamConvertPush), plume::RenderShaderStageFlag::COMPUTE);
  layout.end();
  s.stream_convert_layout = layout.create(s.device.get());
  s.stream_convert_cs =
      CreateHostShader(s.device.get(), RENUT_HOST_SHADER(stream_convert_cs), "stream_convert_cs");
  if (s.stream_convert_layout && s.stream_convert_cs) {
    s.stream_convert_pipeline = s.device->createComputePipeline(plume::RenderComputePipelineDesc(
        s.stream_convert_layout.get(), s.stream_convert_cs.get(), 64, 1, 1));
  }
  if (!s.stream_convert_pipeline) {
    RGPU_WARN("Stream conversion pipeline creation failed; draws reading memexport results as "
              "vertices wait for them");
    return;
  }
  s.stream_convert_pipeline->setName("renut stream convert");
}

plume::RenderDescriptorSetBuilder FetchCopySetBuilder() {
  plume::RenderDescriptorSetBuilder buffers;
  buffers.begin();
  buffers.addReadWriteByteAddressBuffer(0, kFetchCopyBuffers);
  buffers.end();
  return buffers;
}

void BuildFetchCopyPipeline(VideoState &s) {
  if (!IsDeko3D())
    return;
  plume::RenderPipelineLayoutBuilder layout;
  layout.begin(false, false);
  layout.addDescriptorSet(FetchCopySetBuilder());
  layout.addPushConstant(0, 1, sizeof(FetchCopyPush), plume::RenderShaderStageFlag::COMPUTE);
  layout.end();
  s.fetch_copy_layout = layout.create(s.device.get());
  s.fetch_copy_cs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(fetch_copy_cs), "fetch_copy_cs");
  if (s.fetch_copy_layout && s.fetch_copy_cs) {
    s.fetch_copy_pipeline = s.device->createComputePipeline(
        plume::RenderComputePipelineDesc(s.fetch_copy_layout.get(), s.fetch_copy_cs.get(), 64, 1, 1));
  }
  if (!s.fetch_copy_pipeline) {
    RGPU_WARN("[sasrt] fetch copy pipeline creation failed: the copy engine copies the fetch data (as before)");
    return;
  }
  s.fetch_copy_pipeline->setName("sasrt fetch copy");
}

plume::RenderDescriptorSetBuilder TargetReadbackSetBuilder() {
  plume::RenderDescriptorSetBuilder buffers;
  buffers.begin();
  buffers.addReadWriteByteAddressBuffer(0, 1);
  buffers.end();
  return buffers;
}

#if defined(PLUME_DEKO3D)
plume::RenderDescriptorSetBuilder PresentCsTableSetBuilder() {
  plume::RenderDescriptorSetBuilder b;
  b.begin();
  b.addReadWriteByteAddressBuffer(0, 1);
  b.end();
  return b;
}
#endif
void BuildPresentComputePipeline(VideoState &s) {
#if defined(PLUME_DEKO3D)
  if (!IsDeko3D() || !SsasrPresentComputeOn())
    return;
  plume::RenderDescriptorSetBuilder textures;
  textures.begin();
  textures.addTexture(0, kTextureDescriptorCount);
  textures.end(true, kTextureDescriptorCount);
  plume::RenderPipelineLayoutBuilder layout;
  layout.begin(false, false);
  layout.addDescriptorSet(textures);
  layout.addDescriptorSet(PresentCsTableSetBuilder());
  layout.addPushConstant(0, 3, 32, plume::RenderShaderStageFlag::COMPUTE);
  layout.end();
  s.present_cs_layout = layout.create(s.device.get());
  s.present_lut_cs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(present_lut_cs), "present_lut_cs");
  if (s.present_cs_layout && s.present_lut_cs)
    s.present_cs_pipeline = s.device->createComputePipeline(
        plume::RenderComputePipelineDesc(s.present_cs_layout.get(), s.present_lut_cs.get(), 16, 16, 1));
  for (uint32_t k = 0; k < kFramesInFlight && s.present_cs_pipeline; ++k) {
    s.present_cs_table[k] = s.device->createBuffer(plume::RenderBufferDesc::UploadBuffer(256 * 4));
    s.present_cs_table_set[k] = s.present_cs_table[k] ? PresentCsTableSetBuilder().create(s.device.get()) : nullptr;
    if (!s.present_cs_table_set[k]) {
      s.present_cs_pipeline.reset();
      break;
    }
    s.present_cs_table_set[k]->setBuffer(0, s.present_cs_table[k].get());
    s.present_cs_table_version[k] = 0;
  }
  if (s.present_cs_pipeline)
    s.present_cs_pipeline->setName("ssasr compute scan-out");
  else
    RGPU_WARN("[ssasr] compute scan-out pipeline creation failed: the scan-out draws as before");
#else
  (void)s;
#endif
}

void BuildTargetReadbackPipeline(VideoState &s) {
  plume::RenderDescriptorSetBuilder textures;
  textures.begin();
  textures.addTexture(0, kTextureDescriptorCount);
  textures.end(true, kTextureDescriptorCount);

  plume::RenderPipelineLayoutBuilder layout;
  layout.begin(false, false);
  layout.addDescriptorSet(textures);
  layout.addDescriptorSet(TargetReadbackSetBuilder());
  layout.addPushConstant(0, 2, sizeof(TargetReadbackPush),
                         plume::RenderShaderStageFlag::COMPUTE);
  layout.end();
  s.target_readback_layout = layout.create(s.device.get());
  s.target_readback_cs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(target_readback_cs),
                                          "target_readback_cs");
  if (s.target_readback_layout && s.target_readback_cs) {
    s.target_readback_pipeline = s.device->createComputePipeline(plume::RenderComputePipelineDesc(
        s.target_readback_layout.get(), s.target_readback_cs.get(), 8, 8, 1));
  }
  if (!s.target_readback_pipeline) {
    RGPU_WARN("Render target readback pipeline creation failed; photos stay black");
    return;
  }
  s.target_readback_pipeline->setName("renut target readback");
  if (IsDeko3D()) {
    s.texel_readback_cs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(texel_readback_cs), "texel_readback_cs");
    if (s.texel_readback_cs)
      s.texel_readback_pipeline = s.device->createComputePipeline(plume::RenderComputePipelineDesc(
          s.target_readback_layout.get(), s.texel_readback_cs.get(), 1, 1, 1));
    if (s.texel_readback_pipeline)
      s.texel_readback_pipeline->setName("sasrt texel readback");
    else
      RGPU_WARN("[sasrt] texel readback pipeline creation failed: the copy engine reads the 1x1 resolves back (as before)");
    s.rcp_table_cs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(rcp_table_cs), "rcp_table_cs");
    if (s.rcp_table_cs)
      s.rcp_table_pipeline = s.device->createComputePipeline(plume::RenderComputePipelineDesc(
          s.target_readback_layout.get(), s.rcp_table_cs.get(), 64, 1, 1));
    if (s.rcp_table_pipeline)
      s.rcp_table_pipeline->setName("ssasr reciprocal table");
    else
      RGPU_WARN("[ssasr] reciprocal table pipeline creation failed: the texel steps divide as before (pass rcptab off)");
    s.rcp_mantissa_cs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(rcp_mantissa_cs), "rcp_mantissa_cs");
    if (s.rcp_mantissa_cs)
      s.rcp_mantissa_pipeline = s.device->createComputePipeline(plume::RenderComputePipelineDesc(
          s.target_readback_layout.get(), s.rcp_mantissa_cs.get(), 256, 1, 1));
    if (s.rcp_mantissa_pipeline)
      s.rcp_mantissa_pipeline->setName("ssasr reciprocal model");
    BuildPresentComputePipeline(s);
  }
}

}

namespace detail {

std::unique_ptr<plume::RenderDescriptorSet> CreateStreamConvertSet(VideoState &s) {
  return StreamConvertSetBuilder().create(s.device.get());
}

std::unique_ptr<plume::RenderDescriptorSet> CreateFetchCopySet(VideoState &s) {
  return FetchCopySetBuilder().create(s.device.get());
}

std::unique_ptr<plume::RenderDescriptorSet> CreateTargetReadbackSet(VideoState &s) {
  return TargetReadbackSetBuilder().create(s.device.get());
}

}

namespace detail {

bool BuildSwapChainTargets(VideoState &s) {
  s.swap_framebuffers.clear();
  s.present_semaphores.clear();
  const uint32_t count = s.swap_chain->getTextureCount();
  for (uint32_t i = 0; i < count; ++i) {
    const plume::RenderTexture *texture = s.swap_chain->getTexture(i);
    plume::RenderFramebufferDesc desc(&texture, 1);
    auto framebuffer = s.device->createFramebuffer(desc);
    if (!framebuffer) {
      RGPU_ERROR("Swapchain framebuffer {} creation failed", i);
      s.swap_framebuffers.clear();
      return false;
    }
    s.swap_framebuffers.push_back(std::move(framebuffer));
    s.present_semaphores.push_back(s.device->createCommandSemaphore());
  }
  s.present_cs_image_written.assign(s.present_cs_image_written.size(), false);
  return count != 0;
}

namespace {
bool g_slot_played[kFramesInFlight] = {};
}

void DrainSlot(VideoState &s, uint32_t slot) {
  const banjo::renut_gpu::record::RetiredFreeScope retired_free(g_slot_played[slot]);
  g_slot_played[slot] = false;
  s.retired_framebuffers[slot].clear();
  s.retired_views[slot].clear();
  s.retired_textures[slot].clear();
  if (!s.retired_pool[slot].empty()) {
    constexpr uint64_t kTexturePoolBytes = 96ull << 20;
    constexpr size_t kTexturePoolCount = 48;
    for (VideoState::PooledTexture &p : s.retired_pool[slot]) {
      s.texture_pool_bytes += p.bytes;
      s.texture_pool.push_back(std::move(p));
    }
    s.retired_pool[slot].clear();
    size_t drop = 0;
    while (drop < s.texture_pool.size() &&
           (s.texture_pool_bytes > kTexturePoolBytes || s.texture_pool.size() - drop > kTexturePoolCount)) {
      s.texture_pool_bytes -= s.texture_pool[drop].bytes;
      ++drop;
    }
    if (drop) {
      s.texture_pool.erase(s.texture_pool.begin(), s.texture_pool.begin() + ptrdiff_t(drop));
      s.texture_pool_dropped.fetch_add(drop, std::memory_order_relaxed);
    }
    s.texture_pool_kept.store(s.texture_pool.size(), std::memory_order_relaxed);
    s.texture_pool_kept_bytes.store(s.texture_pool_bytes, std::memory_order_relaxed);
  }
  s.retired_buffers[slot].clear();
  s.retired_sets[slot].clear();
  ReleaseCacheCopiesLocked(slot);
  s.exported_streams_used[slot] = 0;
  s.gpu_fetch_data_used[slot] = 0;
  s.memexport_scratch_used[slot] = 0;
  for (uint32_t index : s.retired_texture_slots[slot]) {
    if (index >= kFirstDynamicTextureSlot && index < kTextureDescriptorCount) {
      if (S4SlotTableOn()) [[unlikely]]
        g_s4_slot_textures[index] = nullptr;
      const bool poison = s.poison_texture != nullptr;
      s.texture_set->setTexture(index, poison ? s.poison_texture.get() : s.null_texture.get(),
                                plume::RenderTextureLayout::SHADER_READ,
                                poison ? s.poison_texture_view.get() : s.null_texture_view.get());
      NoteTextureSlotDims(s, index, poison ? s.poison_texture.get() : s.null_texture.get(),
                          poison ? s.poison_texture_view.get() : s.null_texture_view.get());
      if (s.texture_slot_used[index] && s.texture_slots_in_use)
        --s.texture_slots_in_use;
      s.texture_slot_used[index] = false;
    }
  }
  s.retired_texture_slots[slot].clear();
  s.uploads[slot].Reset();
}

namespace {

constexpr uint32_t kKickSubmitDraws = 200;
constexpr uint32_t kKickListsAFrame = 3;
constexpr uint32_t kEagerKickDraws = 100;
static_assert(kKickListsAFrame <= VideoState::kKickLists);
constexpr uint32_t kPiecesAFrame = 4;
constexpr uint32_t kPieceMinDraws = 40;
uint32_t PieceDraws(const VideoState &s) {
  return std::max(kPieceMinDraws, s.last_frame_draws / kPiecesAFrame);
}

REXCVAR_DEFINE_BOOL(renut_upload_clean_evict, false, "Renut",
                    "Renut's renderer, the Switch: the upload ring's published ranges cleaned and dropped from the CPU "
                    "caches (dc civac) instead of cleaned and kept (dc cvac), leaving the shared L2 to the render "
                    "thread. The same bytes for the GPU. In-run A/B 521")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool UploadCleanEvictOn() {
  static const bool on = REXCVAR_GET(renut_upload_clean_evict);
  return on && banjo::renut_gpu::g_ab_off_plain != 521;
}
class RingCleaner {
public:
  uint64_t Enqueue(std::vector<UploadRing::Range> &&ranges) {
    if (ranges.empty()) {
      std::lock_guard lock(mutex_);
      return work_done_ < work_issued_ ? last_work_ticket_ : 0;
    }
    std::lock_guard lock(mutex_);
    Start();
    for (const UploadRing::Range &r : ranges)
      queue_.push_back({r, ++last_ticket_, {}, 0, work_issued_});
    const uint64_t ticket = last_ticket_;
    cv_.notify_one();
    return ticket;
  }

  uint64_t EnqueueWork(std::function<void()> &&work) {
    std::lock_guard lock(mutex_);
    Start();
    const uint64_t seq = ++work_issued_;
    queue_.push_back({UploadRing::Range{}, ++last_ticket_, std::move(work), seq, work_issued_ - 1});
    last_work_ticket_ = last_ticket_;
    cv_.notify_one();
    return seq;
  }

  void WaitWork() {
    uint64_t ticket;
    {
      std::lock_guard lock(mutex_);
      if (work_done_ >= work_issued_)
        return;
      ticket = last_work_ticket_;
    }
    Wait(ticket);
  }

  void Wait(uint64_t ticket) {
    std::unique_lock lock(mutex_);
    if (ticket == UINT64_MAX)
      ticket = last_ticket_;
    for (;;) {
      while (!queue_.empty() && queue_.front().ticket <= ticket) {
        Job job = std::move(queue_.front());
        queue_.pop_front();
        taken_.push_back(job.ticket);
        RunJobLocked(job, lock, 2);
        taken_.erase(std::find(taken_.begin(), taken_.end(), job.ticket));
        if (waiters_)
          done_cv_.notify_all();
      }
      if (!BusyLocked(ticket))
        return;
      static const bool take_over = REXCVAR_GET(sasrt_ring_cleaner_take_over);
      if (take_over && working_ != 0 && working_ <= ticket && !working_is_work_ && working_after_work_ <= work_done_ &&
          !TakenLocked(ticket)) {
        const UploadRing::Range r = working_range_;
        lock.unlock();
        Clean(r);
        banjo::renut_gpu::CountKickSubmit(2);
        return;
      }
      render_thread::WaitScope wait;
      ++waiters_;
      done_cv_.wait(lock, [&] { return !BusyLocked(ticket); });
      --waiters_;
    }
  }

private:
  struct Job {
    UploadRing::Range range;
    uint64_t ticket;
    std::function<void()> work;
    uint64_t work_seq;
    uint64_t after_work;
  };

  bool TakenLocked(uint64_t ticket) const {
    return std::any_of(taken_.begin(), taken_.end(), [ticket](uint64_t t) { return t <= ticket; });
  }
  bool BusyLocked(uint64_t ticket) const { return (working_ != 0 && working_ <= ticket) || TakenLocked(ticket); }

  void RunJobLocked(Job &job, std::unique_lock<std::mutex> &lock, int counter) {
    if (job.after_work > work_done_) {
      render_thread::WaitScope wait;
      ++waiters_;
      done_cv_.wait(lock, [&] { return work_done_ >= job.after_work; });
      --waiters_;
    }
    if (job.work) {
      lock.unlock();
      job.work();
      lock.lock();
      work_finished_.insert(job.work_seq);
      while (!work_finished_.empty() && *work_finished_.begin() == work_done_ + 1) {
        work_finished_.erase(work_finished_.begin());
        ++work_done_;
      }
      const uint64_t done = work_done_;
      done_cv_.notify_all();
      lock.unlock();
      render_thread::DeferredReadsDone(done);
      lock.lock();
      return;
    }
    lock.unlock();
    Clean(job.range);
    banjo::renut_gpu::CountKickSubmit(counter);
    lock.lock();
  }

  static void Clean(const UploadRing::Range &r) {
#if defined(__aarch64__)
    if (UploadCleanEvictOn()) {
      if (auto *cpu = static_cast<uint8_t *>(r.buffer->map(0, nullptr))) {
        const uintptr_t end = uintptr_t(cpu + r.end);
        for (uintptr_t p = uintptr_t(cpu + r.begin) & ~uintptr_t(63); p < end; p += 64)
          asm volatile("dc civac, %0" ::"r"(p) : "memory");
        asm volatile("dsb ish" ::: "memory");
        return;
      }
    }
#endif
    const plume::RenderRange range(r.begin, r.end);
    r.buffer->unmap(0, &range);
  }

  void Start() {
    if (started_)
      return;
    started_ = true;
    banjo::renut_gpu::StartLongLivedThread(
        [] { Instance().Run(); }, 64 * 1024);
  }

  void Run() {
    banjo::renut_gpu::OnBackgroundThreadStart("ring cleaner");
    int priority = ::renut::gpu::host_batch::BackgroundPriority();
    const auto follow = [&priority] {
      const int want = ::renut::gpu::host_batch::On(::renut::gpu::host_batch::kCleanerPriority)
                           ? ::renut::gpu::host_batch::CleanerPriority()
                           : ::renut::gpu::host_batch::BackgroundPriority();
      if (want != priority) {
        ::renut::gpu::host_batch::SetThisThreadPriority(want);
        priority = want;
      }
    };
    follow();
    std::unique_lock lock(mutex_);
    for (;;) {
      cv_.wait(lock, [this] { return !queue_.empty(); });
      follow();
      Job job = std::move(queue_.front());
      queue_.pop_front();
      working_ = job.ticket;
      working_range_ = job.range;
      working_is_work_ = bool(job.work);
      working_after_work_ = job.after_work;
      RunJobLocked(job, lock, 1);
      working_ = 0;
      done_cv_.notify_all();
    }
  }

public:
  static RingCleaner &Instance() {
    static RingCleaner cleaner;
    return cleaner;
  }

private:
  std::mutex mutex_;
  std::condition_variable cv_, done_cv_;
  std::deque<Job> queue_;
  uint64_t last_ticket_ = 0, working_ = 0;
  UploadRing::Range working_range_{};
  bool started_ = false;
  std::set<uint64_t> work_finished_;
  uint64_t work_issued_ = 0, work_done_ = 0, working_after_work_ = 0;
  uint64_t last_work_ticket_ = 0;
  bool working_is_work_ = false;
  std::vector<uint64_t> taken_;
  uint32_t waiters_ = 0;
};

bool UseRingCleaner() {
  return IsDeko3D() && banjo::renut_gpu::RingCleanerOn();
}

uint64_t g_stage_submit[kFramesInFlight] = {};
bool StageSubmitOn(VideoState &s) {
#if defined(PLUME_DEKO3D)
  static const bool on = REXCVAR_GET(banjo_deko3d_stage_submit);
  return on && banjo::renut_gpu::record::IsProxy(s.command_list) && UseRingCleaner() &&
         !banjo::renut_gpu::LatencyTrimOn() && banjo::renut_gpu::g_ab_off_plain != 183;
#else
  (void)s;
  return false;
#endif
}
struct StageSubmitArgs {
  plume::RenderCommandQueue *queue;
  const plume::RenderCommandList *lists[2];
  uint32_t count;
  plume::RenderCommandSemaphore *wait, *signal;
  plume::RenderCommandFence *fence;
  uint64_t ticket;
  uint64_t copy_ticket;
};
void StageSubmitCall(const void *a) {
  StageSubmitArgs args;
  std::memcpy(&args, a, sizeof(args));
  RingCleaner::Instance().Wait(args.ticket);
  render_thread::KickCopiesWait(args.copy_ticket);
  const_cast<plume::RenderCommandList *>(args.lists[args.count - 1])->end();
  plume::RenderCommandSemaphore *waits[] = {args.wait};
  plume::RenderCommandSemaphore *signals[] = {args.signal};
  args.queue->executeCommandLists(args.lists, args.count, args.wait ? waits : nullptr, args.wait ? 1 : 0,
                                  args.signal ? signals : nullptr, args.signal ? 1 : 0, args.fence);
}

REXCVAR_DEFINE_BOOL(banjo_deko3d_stage_kick_submit, true, "Renut",
                    "Renut's renderer (deko3d, with the command stage's submit on): an eager kick's command list is "
                    "ended and submitted by the command stage after its last command, as the frame's last list is, "
                    "instead of the render thread waiting for the stage to drain at each kick")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
uint64_t g_last_kick_call = 0;
bool StageKickSubmitOn(VideoState &s) {
  static const bool on = REXCVAR_GET(banjo_deko3d_stage_kick_submit);
  return on && banjo::renut_gpu::g_ab_off_plain != 253 && StageSubmitOn(s);
}
struct StageKickArgs {
  plume::RenderCommandQueue *queue;
  plume::RenderCommandList *list;
  uint64_t ticket;
  uint64_t copy_ticket;
};
void StageKickCall(const void *a) {
  StageKickArgs args;
  std::memcpy(&args, a, sizeof(args));
  RingCleaner::Instance().Wait(args.ticket);
  render_thread::KickCopiesWait(args.copy_ticket);
  args.list->end();
  const plume::RenderCommandList *lists[] = {args.list};
  args.queue->executeCommandLists(lists, 1, nullptr, 0, nullptr, 0, nullptr);
}

REXCVAR_DEFINE_BOOL(deadpool_publish_all_direct, true, "Banjo/Enhancements",
                    "deadpool-nx (exact): at a submit the upload ranges written since the last hand-off are cleaned by "
                    "the submitting thread (UploadRing::Publish) once the ring cleaner has the ones handed to it, "
                    "instead of being queued to the cleaner only to be waited for (RingCleaner::Wait takes queued ranges "
                    "over anyway): no queue lock, no wake of the cleaner. The same ranges cleaned. false: the base's")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
void PublishAll(VideoState &s, uint32_t slot) {
  static const bool direct = REXCVAR_GET(deadpool_publish_all_direct);
  render_thread::KickCopiesWait(UINT64_MAX);
  if (UseRingCleaner() && direct) {
    RingCleaner::Instance().Wait(UINT64_MAX);
  } else if (UseRingCleaner()) {
    std::vector<UploadRing::Range> ranges;
    s.uploads[slot].HandOff(ranges);
    RingCleaner::Instance().Enqueue(std::move(ranges));
    RingCleaner::Instance().Wait(UINT64_MAX);
  }
  s.uploads[slot].Publish();
}

plume::RenderCommandList *SlotList(VideoState &s, uint32_t slot) {
  return s.slot_list[slot] ? s.slot_list[slot] : s.command_lists[slot].get();
}

}

bool SubmitWasStaged(uint32_t slot) { return g_stage_submit[slot] != 0; }
void WaitStagedKicksLocked() {
  if (g_last_kick_call) {
    banjo::renut_gpu::record::WaitStageCall(g_last_kick_call);
    g_last_kick_call = 0;
  }
}

namespace {

void CollectGpuTime(VideoState &s, uint32_t slot) {
  const uint32_t lists = s.timed_lists[slot];
  s.timed_lists[slot] = 0;
  plume::RenderQueryPool *pool = s.timestamps[slot].get();
  if (!pool || !lists)
    return;
  pool->queryResults();
  const uint64_t *ns = pool->getResults();
  uint64_t total = 0;
  for (uint32_t i = 0; i < lists; ++i) {
    if (ns[2 * i + 1] > ns[2 * i])
      total += ns[2 * i + 1] - ns[2 * i];
  }
  frame_stats::OnGpuFrame(double(total) / 1e6);
  NoteGpuFrameForDynamicResolution(double(total) / 1e6);
}

}

void BeginListTiming(VideoState &s) {
  gpu_profile::BeginList(s);
  s.timing_open = false;
  plume::RenderQueryPool *pool = s.timestamps[s.frame].get();
  uint32_t &lists = s.timed_lists[s.frame];
  if (!pool || lists >= VideoState::kTimedLists)
    return;
  if (lists == 0)
    s.command_list->resetQueryPool(pool, 0, 2 * VideoState::kTimedLists);
  s.command_list->writeTimestamp(pool, 2 * lists);
  s.timing_open = true;
}

void EndListTiming(VideoState &s, bool last_in_frame) {
  gpu_profile::EndList(s, last_in_frame);
  plume::RenderQueryPool *pool = s.timestamps[s.frame].get();
  if (!pool || !s.timing_open)
    return;
  uint32_t &lists = s.timed_lists[s.frame];
  s.command_list->writeTimestamp(pool, 2 * lists + 1);
  ++lists;
  s.timing_open = false;
  if (last_in_frame && IsVulkan()) {
    for (uint32_t i = 2 * lists; i < 2 * VideoState::kTimedLists; ++i)
      s.command_list->writeTimestamp(pool, i);
  }
}

namespace {
#if defined(PLUME_DEKO3D)
struct LatencyTrim {
  std::unique_ptr<plume::RenderCommandFence> kick_fences[kFramesInFlight][VideoState::kKickLists];
  uint32_t kick_submits[kFramesInFlight] = {};
  plume::Deko3DFenceCopy last_kick[kFramesInFlight];
  plume::Deko3DFenceCopy frame_end[kFramesInFlight];
  bool sent[kFramesInFlight] = {};
  bool held_back = false;
  uint32_t backoff = 0;
  std::atomic<uint64_t> frames{0}, held{0}, held_us{0}, starved{0};
};
LatencyTrim g_trim;
constexpr uint32_t kTrimBackoffFrames = 60;
#endif
uint64_t g_presenting_swap = 0;
uint64_t g_slot_swap[kFramesInFlight] = {};
bool g_gpu_done_noted[kFramesInFlight] = {true, true};
}

void NoteGpuDoneSeenLocked(uint32_t slot, bool waited) {
  if (g_gpu_done_noted[slot])
    return;
#if defined(PLUME_DEKO3D)
  if (!waited && !plume::Deko3DFenceCopyDone(g_trim.frame_end[slot]))
    return;
#else
  if (!waited)
    return;
#endif
  g_gpu_done_noted[slot] = true;
  rex::latency::NoteGpuDone(g_slot_swap[slot]);
}

#if defined(PLUME_DEKO3D)
void FirstGpuWorkLocked(uint32_t slot) {
  LatencyTrim &t = g_trim;
  if (t.sent[slot])
    return;
  t.sent[slot] = true;
  const uint32_t prev = (slot + kFramesInFlight - 1) % kFramesInFlight;
  if (t.held_back && plume::Deko3DFenceCopyDone(t.frame_end[prev])) {
    t.starved.fetch_add(1, std::memory_order_relaxed);
    t.backoff = kTrimBackoffFrames;
  }
  t.held_back = false;
}
#endif

void LatencyTrimLocked(VideoState &s) {
#if defined(PLUME_DEKO3D)
  LatencyTrim &t = g_trim;
  t.frames.fetch_add(1, std::memory_order_relaxed);
  const uint32_t prev = (s.frame + kFramesInFlight - 1) % kFramesInFlight;
  NoteGpuDoneSeenLocked((prev + kFramesInFlight - 1) % kFramesInFlight, false);
  if (!banjo::renut_gpu::LatencyTrimOn())
    return;
  if (t.backoff) {
    --t.backoff;
    return;
  }
  if (!t.kick_submits[prev])
    return;
  const auto start = std::chrono::steady_clock::now();
  {
    render_thread::WaitScope wait;
    plume::Deko3DFenceCopyWait(t.last_kick[prev], s.device.get());
  }
  const uint64_t us = uint64_t(
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
  if (us >= 500) {
    t.held_back = true;
    t.held.fetch_add(1, std::memory_order_relaxed);
    t.held_us.fetch_add(us, std::memory_order_relaxed);
  }
#else
  (void)s;
#endif
}

std::string LatencyTrimReport() {
#if defined(PLUME_DEKO3D)
  LatencyTrim &t = g_trim;
  if (!banjo::renut_gpu::LatencyTrimOn())
    return {};
  const uint64_t frames = t.frames.exchange(0, std::memory_order_relaxed);
  const uint64_t held = t.held.exchange(0, std::memory_order_relaxed);
  const uint64_t held_us = t.held_us.exchange(0, std::memory_order_relaxed);
  const uint64_t starved = t.starved.exchange(0, std::memory_order_relaxed);
  return fmt::format("latency trim (banjo_deko3d_latency_trim): {} of {} frames held back {:.1f} ms on average; the "
                     "GPU ran dry after one {} times (held back no more for {} frames each)",
                     held, frames, held ? double(held_us) / 1000.0 / double(held) : 0.0, starved, kTrimBackoffFrames);
#else
  return {};
#endif
}

void WaitSlotLocked(VideoState &s, uint32_t slot) {
  if (!s.submitted[slot])
    return;
  g_slot_played[slot] = true;
  if (g_stage_submit[slot]) {
    banjo::renut_gpu::record::WaitStageCall(g_stage_submit[slot]);
    g_stage_submit[slot] = 0;
  }
  NoteGpuDoneSeenLocked(slot, false);
  {
    render_thread::WaitScope wait;
    s.queue->waitForCommandFence(s.fences[slot].get());
  }
  NoteGpuDoneSeenLocked(slot, true);
  s.submitted[slot] = false;
  CollectGpuTime(s, slot);
  gpu_profile::Collect(s, slot);
  s.kick_lists_used[slot] = 0;
  s.slot_list[slot] = nullptr;
}

void WaitAllSubmitted(VideoState &s) {
  for (uint32_t k = 1; k <= kFramesInFlight; ++k) {
    const uint32_t i = (s.frame + k) % kFramesInFlight;
    if (s.submitted[i]) {
      WaitSlotLocked(s, i);
      CompleteMemExportsLocked(i);
      CompleteRcpTableLocked(s, i);
      CompletePresentCheckLocked(s, i);
      if (i != s.frame)
        DrainSlot(s, i);
    }
  }
}

void SubmitAndWaitLocked(VideoState &s) {
  if (!s.list_open)
    return;
  const uint32_t cur = s.frame;
  FinishRecordingLocked(s);
  EndListTiming(s, false);
  banjo::renut_gpu::record::Drain();
  plume::RenderCommandList *current = SlotList(s, cur);
  current->end();
  PublishAll(s, cur);
  const plume::RenderCommandList *lists[] = {s.pending_list ? s.pending_list : current, current};
  const uint32_t count = s.pending_list ? 2 : 1;
  s.pending_list = nullptr;
  s.queue->executeCommandLists(lists, count, nullptr, 0, nullptr, 0, s.fences[cur].get());
  banjo::renut_gpu::NoteWorkloadSubmit();
  {
    render_thread::WaitScope wait;
    s.queue->waitForCommandFence(s.fences[cur].get());
  }
  s.submitted[cur] = false;
  s.kick_lists_used[cur] = 0;
  s.slot_list[cur] = nullptr;
  s.command_list = banjo::renut_gpu::record::Wrap(s.command_lists[cur].get());
  s.command_list->begin();
  s.list_draws = 0;
  ++s.list_generation;
  BeginListTiming(s);
}

void SubmitAndAdvance(VideoState &s, plume::RenderCommandSemaphore *wait,
                      plume::RenderCommandSemaphore *signal) {
  const uint32_t cur = s.frame;
  if (s.list_open && StageSubmitOn(s)) {
    FinishRecordingLocked(s);
    EndListTiming(s, true);
    plume::RenderCommandList *current = SlotList(s, cur);
    std::vector<UploadRing::Range> ranges;
    s.uploads[cur].HandOff(ranges);
    StageSubmitArgs args{};
    args.queue = s.queue.get();
    args.lists[0] = s.pending_list ? s.pending_list : current;
    args.lists[1] = current;
    args.count = s.pending_list ? 2 : 1;
    args.wait = wait;
    args.signal = signal;
    args.fence = s.fences[cur].get();
    args.ticket = RingCleaner::Instance().Enqueue(std::move(ranges));
    args.copy_ticket = render_thread::KickCopiesLastTicket();
    s.pending_list = nullptr;
    g_stage_submit[cur] = banjo::renut_gpu::record::StageCall(&StageSubmitCall, &args, sizeof(args));
    banjo::renut_gpu::record::Hand();
    s.list_open = false;
    s.command_list = nullptr;
    banjo::renut_gpu::NoteWorkloadSubmit();
    s.submitted[cur] = true;
    g_slot_swap[cur] = g_presenting_swap;
    g_gpu_done_noted[cur] = g_presenting_swap == 0;
    s.last_frame_draws = s.frame_draws;
    s.frame_draws = 0;
  } else if (s.list_open) {
    FinishRecordingLocked(s);
    EndListTiming(s, true);
    banjo::renut_gpu::record::Drain();
    plume::RenderCommandList *current = SlotList(s, cur);
    current->end();
    s.list_open = false;
    s.command_list = nullptr;
    PublishAll(s, cur);
    const plume::RenderCommandList *lists[] = {s.pending_list ? s.pending_list : current, current};
    const uint32_t count = s.pending_list ? 2 : 1;
    s.pending_list = nullptr;
    plume::RenderCommandSemaphore *waits[] = {wait};
    plume::RenderCommandSemaphore *signals[] = {signal};
    s.queue->executeCommandLists(lists, count, wait ? waits : nullptr, wait ? 1 : 0,
                                 signal ? signals : nullptr, signal ? 1 : 0,
                                 s.fences[cur].get());
    banjo::renut_gpu::NoteWorkloadSubmit();
    s.submitted[cur] = true;
    g_slot_swap[cur] = g_presenting_swap;
    g_gpu_done_noted[cur] = g_presenting_swap == 0;
    s.last_frame_draws = s.frame_draws;
    s.frame_draws = 0;
#if defined(PLUME_DEKO3D)
    g_trim.frame_end[cur] = plume::Deko3DCopyFence(s.fences[cur].get());
    FirstGpuWorkLocked(cur);
#endif
  }
  g_presenting_swap = 0;

  s.frame = (cur + 1) % kFramesInFlight;
  WaitSlotLocked(s, s.frame);
#if defined(PLUME_DEKO3D)
  g_trim.kick_submits[s.frame] = 0;
  g_trim.last_kick[s.frame] = {};
  g_trim.sent[s.frame] = false;
#endif
  CompleteMemExportsLocked(s.frame);
  CompleteRcpTableLocked(s, s.frame);
  CompletePresentCheckLocked(s, s.frame);
  s.timed_lists[s.frame] = 0;
  DrainSlot(s, s.frame);
}

}

bool Video::CreateHostDevice() {
  auto &s = State();
  std::lock_guard lock(s.mutex);
  if (s.host_ready)
    return true;

  plume::RenderWindow render_window{};
  if (!GetNativeRenderWindow(render_window))
    return false;

#if defined(_WIN32)
  if (_fileno(stderr) < 0) {
    std::error_code ec;
    std::filesystem::create_directories("logs", ec);
    FILE *file = nullptr;
    if (freopen_s(&file, "NUL", "w", stderr) == 0) {
      if (FILE *log = _fsopen("logs/plume_stderr.log", "w", _SH_DENYNO)) {
        _dup2(_fileno(log), _fileno(stderr));
        setvbuf(stderr, nullptr, _IONBF, 0);
        RGPU_INFO("plume's error messages go to logs/plume_stderr.log");
      }
    }
  }
#endif

  banjo::renut_gpu::BeforeDeviceCreated();
  s.render_interface = CreateRenderInterface();
  if (!s.render_interface) {
    RGPU_ERROR("{} render interface creation failed", BackendName(ActiveBackend()));
    return false;
  }
  s.device = s.render_interface->createDevice();
  if (!s.device) {
    RGPU_ERROR("{} device creation failed", BackendName(ActiveBackend()));
    return false;
  }
  banjo::renut_gpu::OnDeviceCreated(s.device.get());
  s.backend_description =
      std::string(BackendName(ActiveBackend())) + " on " + s.device->getDescription().name;
  RGPU_INFO("Renderer: {}", s.backend_description);

  s.queue = s.device->createCommandQueue(plume::RenderCommandListType::DIRECT);
  if (!s.queue) {
    RGPU_ERROR("Command queue creation failed");
    return false;
  }
  for (uint32_t i = 0; i < kFramesInFlight; ++i) {
    s.command_lists[i] = s.queue->createCommandList();
    s.fences[i] = s.device->createCommandFence();
    s.acquire_semaphores[i] = s.device->createCommandSemaphore();
    if (!s.command_lists[i] || !s.fences[i] || !s.acquire_semaphores[i]) {
      RGPU_ERROR("Frame {} command objects creation failed", i);
      return false;
    }
    if (!s.uploads[i].Init(s.device.get(), i == 0 ? "upload ring 0" : "upload ring 1", UsesVulkanBindings(),
                           banjo::renut_gpu::UploadCached()))
      return false;
    if (REXCVAR_GET(dmc_upload_ring_reclaim))
      s.uploads[i].SetReclaimCallback([] { ReclaimUploadMemoryLocked(); });
    s.uploads[i].SetFailInject(uint32_t(std::max(REXCVAR_GET(dmc_upload_ring_fail_inject), 0)));
    if (s.device->getCapabilities().queryPools)
      s.timestamps[i] = s.device->createQueryPool(2 * VideoState::kTimedLists);
  }

  static const bool double_buffer = REXCVAR_GET(pacman_renut_double_buffer);
  const uint32_t images = double_buffer ? 2u : kFramesInFlight + 1;
#if defined(PLUME_DEKO3D)
  const plume::RenderFormat swap_format =
      IsDeko3D() && SsasrPresentComputeOn() ? plume::RenderFormat::R8G8B8A8_UNORM : kSwapChainFormat;
#else
  const plume::RenderFormat swap_format = kSwapChainFormat;
#endif
  plume::RenderSwapChainDesc swap_desc(render_window, swap_format, images, false, kFramesInFlight);
  RGPU_INFO("Swapchain: {} images{}", images, double_buffer ? " (pacman_renut_double_buffer)" : "");
  s.swap_chain = s.queue->createSwapChain(swap_desc);
  if (s.swap_chain && IsVulkan())
    s.swap_chain->resize();
  if (!s.swap_chain) {
    RGPU_ERROR("Swapchain creation failed");
    return false;
  }
  if (s.swap_chain->isEmpty() || !detail::BuildSwapChainTargets(s)) {
    if (s.swap_chain->getWidth() && s.swap_chain->getHeight()) {
      RGPU_ERROR("Swapchain creation failed");
      return false;
    }
    RGPU_INFO("Swapchain: the window has no size yet (minimized); presenting starts when it has one");
  }

  if (!BuildUtilityLayout(s) || !BuildSamplers(s) || !BuildNullTexture(s) ||
      !BuildPresentPipeline(s) || !BuildDepthResolvePipelines(s) || !BuildDrawLayout(s)) {
    return false;
  }
  BuildRectangleListShader(s);
  BuildStreamConvertPipeline(s);
  BuildFetchCopyPipeline(s);
  BuildTargetReadbackPipeline(s);
  s.texture_mip_ps =
      CreateHostShader(s.device.get(), RENUT_HOST_SHADER(texture_mip_ps), "texture_mip_ps");
  StartPipelinePrebuild();

  s.host_ready = true;
  return true;
}

bool Video::HostReady() {
  auto &s = State();
  std::lock_guard lock(s.mutex);
  return s.host_ready;
}

void Video::BeginShutdown() {
  auto &s = State();
  s.shutting_down.store(true, std::memory_order_release);
  StopPipelinePrebuild();
  render_thread::Stop();
  std::lock_guard lock(s.mutex);
  if (s.queue)
    detail::WaitAllSubmitted(s);
  banjo::renut_gpu::BeforeDeviceDestroyed();
}

plume::RenderDevice *Video::Device() {
  return State().device.get();
}

void Video::SetGuestDevice(uint32_t device_va) {
  auto &s = State();
  std::lock_guard lock(s.mutex);
  s.guest_device.store(device_va, std::memory_order_release);
  s.guest_ready = device_va != 0;
}

uint32_t Video::GuestDevice() {
  return State().guest_device.load(std::memory_order_acquire);
}

REXCVAR_DEFINE_BOOL(renut_deko3d_window_resize_skip, true, "Renut",
                    "deko3d: a window size notification does not rebuild the swap chain (its size is the renderer's "
                    "own and a change of it rebuilds it). false: every notification rebuilds it, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

void Video::RequestResize() {
  static const bool skip = REXCVAR_GET(renut_deko3d_window_resize_skip);
  if (skip && IsDeko3D()) {
    static std::atomic<uint32_t> logs{0};
    if (logs.fetch_add(1, std::memory_order_relaxed) < 4)
      RGPU_INFO("[renut] window size notification: no swap chain rebuild on deko3d (port 718)");
    return;
  }
  State().resize_requested.store(true, std::memory_order_release);
}

void Video::SetOverlayHook(OverlayHook hook) {
  auto &s = State();
  std::lock_guard lock(s.mutex);
  s.overlay_hook = std::move(hook);
}

bool Video::EnsureCommandListLocked() {
  auto &s = State();
  if (s.list_open)
    return true;
  if (!s.host_ready || s.shutting_down.load(std::memory_order_acquire))
    return false;

  s.command_list = banjo::renut_gpu::record::Wrap(detail::SlotList(s, s.frame));
  s.command_list->begin();
  s.list_open = true;
  s.list_draws = 0;
  ++s.list_generation;
  detail::BeginListTiming(s);

  if (!s.null_texture_initialized)
    s.null_texture_initialized = InitializeNullTextures(s);
  if (!s.rcp_table_requested)
    RequestRcpTableLocked(s);
  return true;
}

void Video::NoteDrawLocked() {
  ++State().list_draws;
  ++State().frame_draws;
}

void Video::NotePresentingSwap(uint64_t swap) {
  detail::g_presenting_swap = swap;
}

std::string Video::LatencyTrimReport() {
  return detail::LatencyTrimReport();
}

uint64_t QueueBackgroundReads(std::function<void()> &&work) {
  if (!detail::UseRingCleaner())
    return 0;
  return detail::RingCleaner::Instance().EnqueueWork(std::move(work));
}
void WaitBackgroundReads() {
  if (detail::UseRingCleaner())
    detail::RingCleaner::Instance().WaitWork();
}

void Video::KickLocked() {
  auto &s = State();
  if (!s.list_open || !IsDeko3D())
    return;
  const uint32_t cur = s.frame;
#if defined(PLUME_DEKO3D)
  detail::NoteGpuDoneSeenLocked((cur + kFramesInFlight - 1) % kFramesInFlight, false);
#endif
  uint64_t ticket = 0;
  if (detail::UseRingCleaner()) {
    std::vector<UploadRing::Range> ranges;
    s.uploads[cur].HandOff(ranges);
    ticket = detail::RingCleaner::Instance().Enqueue(std::move(ranges));
  }
  if (s.pending_list) {
    if (detail::UseRingCleaner())
      detail::RingCleaner::Instance().Wait(s.pending_ticket);
    else
      s.uploads[cur].Publish();
    render_thread::KickCopiesWait(UINT64_MAX);
    const plume::RenderCommandList *lists[] = {s.pending_list};
    plume::RenderCommandFence *fence = nullptr;
#if defined(PLUME_DEKO3D)
    detail::LatencyTrim &t = detail::g_trim;
    if (banjo::renut_gpu::LatencyTrimOn() && t.kick_submits[cur] < VideoState::kKickLists) {
      std::unique_ptr<plume::RenderCommandFence> &f = t.kick_fences[cur][t.kick_submits[cur]];
      if (!f)
        f = s.device->createCommandFence();
      fence = f.get();
    }
#endif
    s.queue->executeCommandLists(lists, 1, nullptr, 0, nullptr, 0, fence);
    banjo::renut_gpu::NoteWorkloadSubmit();
#if defined(PLUME_DEKO3D)
    if (fence) {
      t.last_kick[cur] = plume::Deko3DCopyFence(fence);
      ++t.kick_submits[cur];
    }
    detail::FirstGpuWorkLocked(cur);
    detail::NoteGpuDoneSeenLocked((cur + kFramesInFlight - 1) % kFramesInFlight, false);
#endif
    s.pending_list = nullptr;
    banjo::renut_gpu::CountKickSubmit(0);
  }
  const bool eager = banjo::renut_gpu::EagerKicksOn();
  const bool progressive = !eager && banjo::renut_gpu::ProgressiveSubmitOn();
  if (!banjo::renut_gpu::KickSubmitOn() || banjo::renut_gpu::g_ab_off_plain == 179 ||
      s.list_draws < (eager ? detail::kEagerKickDraws : progressive ? detail::PieceDraws(s) : detail::kKickSubmitDraws) ||
      s.kick_lists_used[cur] >= (eager || progressive ? VideoState::kKickLists : detail::kKickListsAFrame))
    return;
  std::unique_ptr<plume::RenderCommandList> &next = s.kick_lists[cur][s.kick_lists_used[cur]];
  if (!next) {
    next = s.queue->createCommandList();
    if (!next)
      return;
  }
  detail::EndListTiming(s, false);
#if defined(PLUME_DEKO3D)
  if (eager && !s.pending_list && detail::StageKickSubmitOn(s)) {
    plume::RenderCommandList *current = detail::SlotList(s, cur);
    detail::StageKickArgs args{s.queue.get(), current, ticket, render_thread::KickCopiesLastTicket()};
    detail::g_last_kick_call = banjo::renut_gpu::record::StageCall(&detail::StageKickCall, &args, sizeof(args));
    banjo::renut_gpu::record::Hand();
    ++s.kick_lists_used[cur];
    s.slot_list[cur] = next.get();
    s.command_list = banjo::renut_gpu::record::Wrap(next.get());
    s.command_list->begin();
    s.list_draws = 0;
    ++s.list_generation;
    detail::BeginListTiming(s);
    banjo::renut_gpu::NoteWorkloadSubmit();
    detail::FirstGpuWorkLocked(cur);
    banjo::renut_gpu::CountKickSubmit(0);
    return;
  }
#endif
  banjo::renut_gpu::record::Drain();
  plume::RenderCommandList *current = detail::SlotList(s, cur);
  current->end();
  s.pending_list = current;
  s.pending_ticket = detail::UseRingCleaner() ? ticket : 0;
  ++s.kick_lists_used[cur];
  s.slot_list[cur] = next.get();
  s.command_list = banjo::renut_gpu::record::Wrap(next.get());
  s.command_list->begin();
  s.list_draws = 0;
  ++s.list_generation;
  detail::BeginListTiming(s);
#if defined(PLUME_DEKO3D)
  if (((banjo::renut_gpu::LatencyTrimOn() && !detail::g_trim.sent[cur]) || eager) && s.pending_list) {
    if (detail::UseRingCleaner())
      detail::RingCleaner::Instance().Wait(s.pending_ticket);
    else
      s.uploads[cur].Publish();
    render_thread::KickCopiesWait(UINT64_MAX);
    detail::LatencyTrim &t = detail::g_trim;
    plume::RenderCommandFence *fence = nullptr;
    if (t.kick_submits[cur] < VideoState::kKickLists) {
      std::unique_ptr<plume::RenderCommandFence> &f = t.kick_fences[cur][t.kick_submits[cur]];
      if (!f)
        f = s.device->createCommandFence();
      fence = f.get();
    }
    const plume::RenderCommandList *lists[] = {s.pending_list};
    s.queue->executeCommandLists(lists, 1, nullptr, 0, nullptr, 0, fence);
    banjo::renut_gpu::NoteWorkloadSubmit();
    if (fence) {
      t.last_kick[cur] = plume::Deko3DCopyFence(fence);
      ++t.kick_submits[cur];
    }
    detail::FirstGpuWorkLocked(cur);
    s.pending_list = nullptr;
    banjo::renut_gpu::CountKickSubmit(0);
  }
#endif
}

namespace {
void NoteTextureSlotDims(VideoState &s, uint32_t slot, plume::RenderTexture *texture, plume::RenderTextureView *view) {
  if (slot >= s.texture_slot_dims.size())
    return;
  std::array<uint32_t, 3> dims{};
#if defined(PLUME_DEKO3D)
  plume::Deko3DViewQuerySize(texture, view, dims.data());
#else
  (void)texture;
  (void)view;
#endif
  if (s.texture_slot_dims[slot] != dims) {
    s.texture_slot_dims[slot] = dims;
    if (slot < s.texture_slot_dims_ok.size())
      s.texture_slot_dims_ok[slot] = uint8_t(dims[0] && dims[1] && dims[0] <= 16384 && dims[1] <= 16384);
    ++g_texture_slot_dims_epoch;
  }
}
}

const uint32_t *Video::TextureSlotDimsLocked(uint32_t slot) {
  static const uint32_t kNone[3] = {};
  auto &s = State();
  return slot < s.texture_slot_dims.size() ? s.texture_slot_dims[slot].data() : kNone;
}

uint64_t g_texture_slot_dims_epoch = 0;
const uint8_t *Video::TextureSlotDimsOkLocked(uint32_t &count) {
  auto &s = State();
  count = uint32_t(s.texture_slot_dims_ok.size());
  return s.texture_slot_dims_ok.data();
}

uint32_t Video::AllocateTextureSlotLocked() {
  auto &s = State();
  for (uint32_t i = kFirstDynamicTextureSlot; i < kTextureDescriptorCount; ++i) {
    if (!s.texture_slot_used[i]) {
      s.texture_slot_used[i] = true;
      ++s.texture_slots_in_use;
      return i;
    }
  }
  RGPU_ERROR("Bindless texture table full ({} slots)", kTextureDescriptorCount);
  return kInvalidDescriptor;
}

void Video::SetTextureSlotLocked(uint32_t slot, plume::RenderTexture *texture,
                                 plume::RenderTextureView *view) {
  if (slot >= kTextureDescriptorCount)
    return;
  if (S4SlotTableOn()) [[unlikely]]
    g_s4_slot_textures[slot] = texture;
  State().texture_set->setTexture(slot, texture, plume::RenderTextureLayout::SHADER_READ, view);
  NoteTextureSlotDims(State(), slot, texture, view);
}

uint32_t Video::TextureSlotsInUseLocked() {
  return State().texture_slots_in_use;
}

void Video::FreeTextureSlotLocked(uint32_t slot) {
  auto &s = State();
  if (slot >= kFirstDynamicTextureSlot && slot < kTextureDescriptorCount)
    s.retired_texture_slots[s.frame].push_back(slot);
}

void Video::RetireLocked(std::unique_ptr<plume::RenderTexture> texture) {
  if (texture) {
    auto &s = State();
    s.retired_textures[s.frame].push_back(std::move(texture));
  }
}

namespace {
bool SamePoolDesc(const plume::RenderTextureDesc &a, const plume::RenderTextureDesc &b) {
  return a.dimension == b.dimension && a.width == b.width && a.height == b.height && a.depth == b.depth &&
         a.mipLevels == b.mipLevels && a.arraySize == b.arraySize && a.format == b.format &&
         a.multisampling.sampleCount == b.multisampling.sampleCount && !a.multisampling.sampleLocationsEnabled &&
         !b.multisampling.sampleLocationsEnabled && a.textureArrangement == b.textureArrangement &&
         a.optimizedClearValue == nullptr && b.optimizedClearValue == nullptr && a.flags == b.flags &&
         a.committed == b.committed;
}
uint64_t PoolBytes(const plume::RenderTextureDesc &d) {
  const uint64_t texels = uint64_t(d.width) * d.height * std::max(d.depth, 1u) * std::max(d.arraySize, 1u) *
                          std::max<uint64_t>(uint64_t(d.multisampling.sampleCount), 1);
  return texels * 8 * (d.mipLevels > 1 ? 4 : 3) / 3;
}
}

void Video::RetirePooledLocked(std::unique_ptr<plume::RenderTexture> texture, const plume::RenderTextureDesc &desc) {
  if (!texture)
    return;
  auto &s = State();
  s.retired_pool[s.frame].push_back({desc, std::move(texture), PoolBytes(desc)});
}

std::unique_ptr<plume::RenderTexture> Video::TakePooledLocked(const plume::RenderTextureDesc &desc) {
  auto &s = State();
  for (size_t i = s.texture_pool.size(); i-- > 0;) {
    if (SamePoolDesc(s.texture_pool[i].desc, desc)) {
      std::unique_ptr<plume::RenderTexture> t = std::move(s.texture_pool[i].texture);
      s.texture_pool_bytes -= s.texture_pool[i].bytes;
      s.texture_pool.erase(s.texture_pool.begin() + ptrdiff_t(i));
      s.texture_pool_hits.fetch_add(1, std::memory_order_relaxed);
      s.texture_pool_kept.store(s.texture_pool.size(), std::memory_order_relaxed);
      s.texture_pool_kept_bytes.store(s.texture_pool_bytes, std::memory_order_relaxed);
      return t;
    }
  }
  s.texture_pool_misses.fetch_add(1, std::memory_order_relaxed);
  return nullptr;
}

size_t Video::DropTexturePoolLocked() {
  auto &s = State();
  const size_t n = s.texture_pool.size();
  if (!n)
    return 0;
  s.texture_pool.clear();
  s.texture_pool_bytes = 0;
  s.texture_pool_dropped.fetch_add(n, std::memory_order_relaxed);
  s.texture_pool_kept.store(0, std::memory_order_relaxed);
  s.texture_pool_kept_bytes.store(0, std::memory_order_relaxed);
  return n;
}

std::string Video::TexturePoolReportLocked() {
  auto &s = State();
  const uint64_t hits = s.texture_pool_hits.exchange(0, std::memory_order_relaxed);
  const uint64_t misses = s.texture_pool_misses.exchange(0, std::memory_order_relaxed);
  const uint64_t dropped = s.texture_pool_dropped.exchange(0, std::memory_order_relaxed);
  if (!hits && !misses)
    return {};
  return fmt::format("texture pool (blur_renut_texture_pool): {} images reused, {} made new, {} dropped; {} kept "
                     "({:.1f} MB)",
                     hits, misses, dropped, s.texture_pool_kept.load(std::memory_order_relaxed),
                     double(s.texture_pool_kept_bytes.load(std::memory_order_relaxed)) / (1024.0 * 1024.0));
}

void Video::RetireLocked(std::unique_ptr<plume::RenderTextureView> view) {
  if (view) {
    auto &s = State();
    s.retired_views[s.frame].push_back(std::move(view));
  }
}

void Video::RetireLocked(std::unique_ptr<plume::RenderBuffer> buffer) {
  if (buffer) {
    auto &s = State();
    s.retired_buffers[s.frame].push_back(std::move(buffer));
  }
}

void Video::RetireLocked(std::unique_ptr<plume::RenderFramebuffer> framebuffer) {
  if (framebuffer) {
    auto &s = State();
    s.retired_framebuffers[s.frame].push_back(std::move(framebuffer));
  }
}

REXCVAR_DEFINE_BOOL(renut_retire_replaced_framebuffers, true, "Renut",
                    "Renut's renderer: a framebuffer of the interface scaling, FXAA and SMAA passes that is made again goes "
                    "once the GPU is done with the frame, not at once: at once the render thread waits for the command "
                    "stage to play all it holds (PGR3: 232 waits a 10 s, 12 with this). The same picture. false: at once")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
void Video::DropFramebufferLocked(std::unique_ptr<plume::RenderFramebuffer> &framebuffer) {
  static const bool retire = REXCVAR_GET(renut_retire_replaced_framebuffers);
  if (retire)
    RetireLocked(std::move(framebuffer));
  framebuffer.reset();
}

void Video::RetireLocked(std::unique_ptr<plume::RenderDescriptorSet> set) {
  if (set) {
    auto &s = State();
    s.retired_sets[s.frame].push_back(std::move(set));
  }
}

bool Video::UploadRGBA8Locked(plume::RenderTexture *texture, uint32_t width, uint32_t height,
                              const uint8_t *rgba) {
  auto &s = State();
  if (!s.list_open || !texture || !rgba || width == 0 || height == 0)
    return false;

  const uint32_t row_bytes = width * 4;
  const uint32_t row_pitch = (row_bytes + 255u) & ~255u;
  UploadAllocation staging = s.uploads[s.frame].Allocate(uint64_t(row_pitch) * height, 512);
  if (!staging)
    return false;
  auto *dst = static_cast<uint8_t *>(staging.cpu);
  for (uint32_t y = 0; y < height; ++y)
    std::memcpy(dst + size_t(y) * row_pitch, rgba + size_t(y) * row_bytes, row_bytes);

  s.command_list->barriers(plume::RenderBarrierStage::COPY,
                           plume::RenderTextureBarrier(texture, plume::RenderTextureLayout::COPY_DEST));
  s.command_list->copyTextureRegion(
      plume::RenderTextureCopyLocation::Subresource(texture, 0),
      plume::RenderTextureCopyLocation::PlacedFootprint(staging.ref.ref,
                                                        plume::RenderFormat::R8G8B8A8_UNORM, width,
                                                        height, 1, row_pitch / 4,
                                                        staging.ref.offset));
  s.command_list->barriers(plume::RenderBarrierStage::GRAPHICS,
                           plume::RenderTextureBarrier(texture, plume::RenderTextureLayout::SHADER_READ));
  return true;
}

}
