#include "renut_engine/gpu/render/pipeline.h"
#include "renut_engine/gpu/ultimate.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <chrono>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <plume_render_interface_builders.h>
#include <rex/cvar.h>

REXCVAR_DEFINE_BOOL(sasrt_smaa_replaces_fxaa, true, "SASRT/Graphics",
                    "deko3d renderer, with banjo_renut_smaa on (NOT the game's picture: SMAA's anti-aliasing instead of "
                    "the game's FXAA): the game's FXAA pass (pixel shader 6C215354C35798B8, the 1152x544 image after the "
                    "composite, before the final 1280x720 pass) writes its centre sample only (constant 930, pass nofxaa: "
                    "the edge search compiled out), and SMAA runs on its target right after it "
                    "(banjo_renut_smaa_after_ps = 6C215354C35798B8 in sasrt_switch.toml). Read at start; the pipelines "
                    "built with it keep it (no in-run A/B: configs/sasrt_fxaa_game.toml for the game's FXAA)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
namespace banjo::renut_gpu {
bool SmaaOn();
}
bool SasrtSmaaReplacesFxaa() {
  static const bool on = REXCVAR_GET(sasrt_smaa_replaces_fxaa) && banjo::renut_gpu::SmaaOn();
  return on;
}

REXCVAR_DEFINE_BOOL(banjo_deko3d_variant_log, false, "Banjo/Renut",
                    "Write deko3d_variants.txt next to the executable: each graphics pipeline's vertex and pixel shader "
                    "and specialization constants (tools/deko3d_variant_cache.py builds the deko3d DKSH cache from it)");
#include <xxhash.h>
#include <cstdio>
#if defined(__SWITCH__)
extern "C" char *fake_heap_end;
#endif
#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/render/format.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/guest/resources.h"
#include "renut_engine/gpu/render/shader_library.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/ultimate.h"
#include "renut_engine/gpu/sasrt_gpu_round.h"
#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif
#endif

REXCVAR_DEFINE_BOOL(renut_pipeline_list_read_whole, true, "Nuts&Bolts/Graphics",
                    "The pipeline list read in one read (Gears-NX: 1.5 s off a 7.7 MB list's start on the console). "
                    "false: a byte at a time, as before; the same bytes")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(renut_pipeline_list, "pipeline_list.bin", "Nuts&Bolts/Graphics",
                      "The pipelines the renderer has built, which it builds ahead of use at the "
                      "next start (delete it to start over)");

namespace renut::gpu {

alignas(64) std::atomic<uint64_t> g_prebuild_epoch{0};
namespace {

struct CachedPipeline {
  PipelineKey key;
  std::unique_ptr<plume::RenderPipeline> pipeline;
};

std::unordered_map<uint64_t, std::vector<CachedPipeline>> g_pipelines;
PipelineKey g_last_key{};
plume::RenderPipeline *g_last_pipeline = nullptr;

struct PipelineMemo {
  PipelineKey key{};
  plume::RenderPipeline *pipeline = nullptr;
  uint64_t epoch = 0;
  uint8_t kind = 0;
};
constexpr uint32_t kPipelineMemoSets = 512;
PipelineMemo g_pipeline_memo[kPipelineMemoSets][2];

uint64_t g_pipeline_memo_tags[kPipelineMemoSets][2];

inline uint64_t PipelineMemoHash(const PipelineKey &key) {
  uint64_t w[8];
  std::memcpy(w, &key, sizeof(w));
  uint64_t h = w[0] * 0x9E3779B97F4A7C15ull ^ w[1] * 0xC2B2AE3D27D4EB4Full ^ w[2] ^ (w[3] << 17) ^ (w[4] >> 3) ^
               (w[5] << 29) ^ w[6] ^ (w[7] >> 11);
  uint32_t b;
  std::memcpy(&b, reinterpret_cast<const char *>(&key) + offsetof(PipelineKey, bool_values), sizeof(b));
  h ^= uint64_t(b) * 0xFF51AFD7ED558CCDull ^ uint64_t(key.alpha_func) << 40 ^ uint64_t(key.blend_control[0]) << 7 ^
       uint64_t(key.depth_control) << 23;
  return h;
}

inline uint32_t PipelineMemoSet(uint64_t h) { return uint32_t((h ^ (h >> 31) ^ (h >> 47)) & (kPipelineMemoSets - 1)); }
struct SpecPending {
  PipelineKey key;
  uint64_t epoch = 0;
  plume::RenderPipeline *generic = nullptr;
};
std::unordered_map<uint64_t, SpecPending> g_spec_pending;

uint64_t HashKey(const PipelineKey &key) {
  return XXH3_64bits(&key, sizeof(key));
}

plume::RenderBlendDesc BlendDesc(u32 control, u32 write_mask) {
  plume::RenderBlendDesc desc;
  const u32 color_src = control & 0x1F, color_op = (control >> 5) & 7,
            color_dst = (control >> 8) & 0x1F;
  const u32 alpha_src = (control >> 16) & 0x1F, alpha_op = (control >> 21) & 7,
            alpha_dst = (control >> 24) & 0x1F;
  desc.srcBlend = ConvertBlendFactor(color_src);
  desc.dstBlend = ConvertBlendFactor(color_dst);
  desc.blendOp = ConvertBlendOp(color_op);
  desc.srcBlendAlpha = ConvertBlendFactor(alpha_src);
  desc.dstBlendAlpha = ConvertBlendFactor(alpha_dst);
  desc.blendOpAlpha = ConvertBlendOp(alpha_op);
  const bool color_passthrough = color_src == 1 && color_dst == 0 && color_op == 0;
  const bool alpha_passthrough = alpha_src == 1 && alpha_dst == 0 && alpha_op == 0;
  desc.blendEnabled = !(color_passthrough && alpha_passthrough);
  auto alpha_only = [](plume::RenderBlend b) {
    switch (b) {
    case plume::RenderBlend::SRC_COLOR:
      return plume::RenderBlend::SRC_ALPHA;
    case plume::RenderBlend::INV_SRC_COLOR:
      return plume::RenderBlend::INV_SRC_ALPHA;
    case plume::RenderBlend::DEST_COLOR:
      return plume::RenderBlend::DEST_ALPHA;
    case plume::RenderBlend::INV_DEST_COLOR:
      return plume::RenderBlend::INV_DEST_ALPHA;
    default:
      return b;
    }
  };
  desc.srcBlendAlpha = alpha_only(desc.srcBlendAlpha);
  desc.dstBlendAlpha = alpha_only(desc.dstBlendAlpha);
  desc.renderTargetWriteMask = uint8_t(write_mask & 0xF);
  return desc;
}

}

uint32_t BlendSkipMode(const PipelineKey &key) {
  if (!key.pixel_shader || key.color_count != 1 || key.alpha_to_coverage)
    return 0;
  if (key.depth_format != plume::RenderFormat::UNKNOWN && (key.depth_control & (1u | 4u)))
    return 0;
  switch (key.color_formats[0]) {
  case plume::RenderFormat::R8G8B8A8_UNORM:
  case plume::RenderFormat::B8G8R8A8_UNORM:
  case plume::RenderFormat::R16G16B16A16_UNORM:
  case plume::RenderFormat::R10G10B10A2_UNORM:
  case plume::RenderFormat::R8G8_UNORM:
  case plume::RenderFormat::R8_UNORM:
  case plume::RenderFormat::R16G16_UNORM:
  case plume::RenderFormat::R16_UNORM:
    break;
  default:
    return 0;
  }
  const plume::RenderBlendDesc b = BlendDesc(key.blend_control[0], key.color_mask);
  if (!b.blendEnabled || (b.renderTargetWriteMask & 0xF) == 0)
    return 0;
  using B = plume::RenderBlend;
  using Op = plume::RenderBlendOperation;
  const bool rgb = (b.renderTargetWriteMask & 7) != 0, alpha = (b.renderTargetWriteMask & 8) != 0;
  if (alpha && !(b.blendOpAlpha == Op::ADD && (b.dstBlendAlpha == B::ONE || b.dstBlendAlpha == B::INV_SRC_ALPHA)))
    return 0;
  if (!rgb)
    return 1;
  if (b.blendOp != Op::ADD)
    return 0;
  const bool src_zero_at_alpha_zero =
      b.srcBlend == B::ZERO || b.srcBlend == B::SRC_ALPHA || b.srcBlend == B::SRC_ALPHA_SAT;
  const bool dst_one_at_alpha_zero = b.dstBlend == B::ONE || b.dstBlend == B::INV_SRC_ALPHA;
  if (src_zero_at_alpha_zero && dst_one_at_alpha_zero)
    return 1;
  if (dst_one_at_alpha_zero || b.dstBlend == B::INV_SRC_COLOR)
    return 2;
  return 0;
}

namespace {

uint32_t FormatChannels(plume::RenderFormat format) {
  using F = plume::RenderFormat;
  switch (format) {
  case F::R8_UNORM:
  case F::R16_UNORM:
  case F::R16_FLOAT:
  case F::R32_FLOAT:
    return 0x1;
  case F::R8G8_UNORM:
  case F::R16G16_UNORM:
  case F::R16G16_FLOAT:
  case F::R32G32_FLOAT:
    return 0x3;
  case F::R11G11B10_FLOAT:
    return 0x7;
  default:
    return 0xF;
  }
}

bool BlendReadsSourceAlpha(plume::RenderBlend b) {
  using B = plume::RenderBlend;
  return b == B::SRC_ALPHA || b == B::INV_SRC_ALPHA || b == B::SRC_ALPHA_SAT;
}

bool BlendReadsSecondSource(plume::RenderBlend b) {
  using B = plume::RenderBlend;
  return b == B::SRC1_COLOR || b == B::INV_SRC1_COLOR || b == B::SRC1_ALPHA || b == B::INV_SRC1_ALPHA;
}

}

uint32_t OutputTrimMask(const PipelineKey &key) {
  if (!key.pixel_shader)
    return 0;
  uint32_t trim = 0;
  for (uint32_t i = 0; i < d3d::kMaxRenderTargets; ++i) {
    if (i >= key.color_count) {
      trim |= 0xFu << (4 * i);
      continue;
    }
    const uint32_t write = (key.color_mask >> (4 * i)) & 0xF & FormatChannels(key.color_formats[i]);
    uint32_t t = ~write & 0xF;
    const plume::RenderBlendDesc b = BlendDesc(key.blend_control[i], key.color_mask >> (4 * i));
    if (b.blendEnabled) {
      if (BlendReadsSecondSource(b.srcBlend) || BlendReadsSecondSource(b.dstBlend) ||
          BlendReadsSecondSource(b.srcBlendAlpha) || BlendReadsSecondSource(b.dstBlendAlpha))
        t = 0;
      if ((write & 7) && (BlendReadsSourceAlpha(b.srcBlend) || BlendReadsSourceAlpha(b.dstBlend)))
        t &= 7;
    }
    if (i == 0 && key.alpha_to_coverage)
      t &= 7;
    trim |= t << (4 * i);
  }
  return trim;
}

namespace {

inline bool VertexShaderWritesNoClip(const PipelineKey &key) {
  return key.vertex_shader && !(key.reserved & 8u);
}

#if defined(PLUME_DEKO3D)
REXCVAR_DEFINE_BOOL(pgr3_gpu_raw_vertex_inputs, true, "PGR3/GPU",
                    "Vertices are fetched as raw 16-byte attributes, and the vertex shader unpacks their elements, where that "
                    "makes fewer attributes (the GPU fetches two a clock, whatever their size). Same bits")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
uint32_t RawVertexFormat(plume::RenderFormat format, uint32_t &words) {
  using F = plume::RenderFormat;
  words = 1;
  switch (format) {
  case F::R32_FLOAT: return 1;
  case F::R32G32_FLOAT: words = 2; return 2;
  case F::R32G32B32_FLOAT: words = 3; return 3;
  case F::R32G32B32A32_FLOAT: words = 4; return 4;
  case F::R16G16_FLOAT: return 5;
  case F::R16G16_UNORM: return 6;
  case F::R16G16_SNORM: return 7;
  case F::R16G16_SSCALED: return 8;
  case F::R16G16_USCALED: return 9;
  case F::R16G16B16A16_FLOAT: words = 2; return 10;
  case F::R16G16B16A16_UNORM: words = 2; return 11;
  case F::R16G16B16A16_SNORM: words = 2; return 12;
  case F::R16G16B16A16_SSCALED: words = 2; return 13;
  case F::R16G16B16A16_USCALED: words = 2; return 14;
  case F::R8G8B8A8_UNORM: return 15;
  case F::R8G8B8A8_SNORM: return 16;
  case F::R8G8B8A8_SSCALED: return 17;
  case F::R8G8B8A8_USCALED: return 18;
  case F::B8G8R8A8_UNORM: return 19;
  case F::R10G10B10A2_UNORM_VERTEX: return 20;
  case F::R10G10B10A2_SNORM_VERTEX: return 21;
  default: return 0;
  }
}
void AddRawVertexInputs(const PipelineKey &key, const PipelineInputs &inputs, const HostVertexLayout &layout,
                        plume::RenderSpecConstant *spec, uint32_t &spec_count) {
  static const bool on = REXCVAR_GET(pgr3_gpu_raw_vertex_inputs);
  const std::vector<uint32_t> *vin = on && !(key.sasrt_words[35] & 0x2000u) ? plume::Deko3DShaderRawInputs(inputs.vertex_shader)
                                                                            : nullptr;
  if (!vin)
    return;
  struct Element {
    uint32_t location, format, slot, word;
  };
  Element elements[32];
  uint32_t count = 0, parts[kMaxVertexStreams] = {};
  for (const plume::RenderInputElement &e : layout.input_elements) {
    if (e.slotIndex >= kMaxVertexStreams || e.location >= 32 || count >= 32 ||
        std::find(vin->begin(), vin->end(), uint32_t(e.location)) == vin->end())
      continue;
    uint32_t words = 0;
    const uint32_t format = RawVertexFormat(e.format, words), word = e.alignedByteOffset / 4;
    if (!format || (e.alignedByteOffset & 3u) || (word + words) * 4 > layout.streams[e.slotIndex].host_stride || word + words > 32)
      return;
    for (uint32_t w = word; w < word + words; ++w)
      parts[e.slotIndex] |= 1u << (w / 4);
    elements[count++] = {uint32_t(e.location), format, uint32_t(e.slotIndex), word};
  }
  uint32_t raw = 0, first[kMaxVertexStreams] = {};
  for (uint32_t s = 0; s < kMaxVertexStreams; ++s) {
    first[s] = raw;
    raw += uint32_t(std::popcount(parts[s]));
  }
  if (raw >= count || raw > 8 || vin->size() + raw > 32)
    return;
  for (uint32_t i = 0; i < count; ++i) {
    const Element &e = elements[i];
    const uint32_t attribute = first[e.slot] + uint32_t(std::popcount(parts[e.slot] & ((1u << (e.word / 4)) - 1u)));
    spec[spec_count++] = plume::RenderSpecConstant(1430 + e.location, 0x80000000u | e.format | (attribute * 4 + (e.word & 3u)) << 8);
  }
  for (uint32_t s = 0, n = 0; s < kMaxVertexStreams; ++s) {
    for (uint32_t m = parts[s]; m; m &= m - 1, ++n) {
      const uint32_t part = uint32_t(std::countr_zero(m));
      const uint32_t words = std::min(4u, layout.streams[s].host_stride / 4 - part * 4);
      spec[spec_count++] = plume::RenderSpecConstant(1470 + n, 0x80000000u | words << 16 | s << 8 | part);
    }
  }
}
#endif

std::unique_ptr<plume::RenderPipeline> Build(const PipelineKey &key, const PipelineInputs &inputs) {
  if (const int delay = banjo::renut_gpu::DiagBuildDelayMs())
    std::this_thread::sleep_for(std::chrono::milliseconds(delay));
  banjo::renut_gpu::NotePipelineBuilt();
  auto &s = State();
  const HostVertexLayout &layout = *inputs.layout;

  plume::RenderGraphicsPipelineDesc desc;
  desc.pipelineLayout = s.draw_layout.get();
  desc.vertexShader = inputs.vertex_shader;
  desc.pixelShader = inputs.pixel_shader;
  const bool gs_no_clip = VertexShaderWritesNoClip(key);
  if (key.rectangle_list)
    desc.geometryShader = gs_no_clip && s.rectangle_list_noclip_gs ? s.rectangle_list_noclip_gs.get()
                                                                   : s.rectangle_list_gs.get();
  if (key.point_sprite)
    desc.geometryShader = gs_no_clip && s.point_sprite_noclip_gs ? s.point_sprite_noclip_gs.get()
                                                                 : s.point_sprite_gs.get();
#if defined(PLUME_DEKO3D)
  if (key.point_sprite && s.point_sprite_lean_gs && inputs.pixel_shader &&
      (plume::Deko3DShaderInputMask(inputs.pixel_shader) & ~((1u << 23) | (1u << 26))) == 0) {
    if (desc.geometryShader == s.point_sprite_gs.get())
      desc.geometryShader = s.point_sprite_lean_gs.get();
    else if (s.point_sprite_lean_noclip_gs && desc.geometryShader == s.point_sprite_noclip_gs.get())
      desc.geometryShader = s.point_sprite_lean_noclip_gs.get();
  }
#endif
  desc.primitiveTopology = key.topology;

  const bool cull_front = !key.point_sprite && (key.mode_control & 1);
  const bool cull_back = !key.point_sprite && (key.mode_control & 2);
  desc.cullMode = cull_front && !cull_back   ? plume::RenderCullMode::FRONT
                  : cull_back && !cull_front ? plume::RenderCullMode::BACK
                  : cull_front && banjo::renut_gpu::CullBothOn() ? plume::RenderCullMode::FRONT_AND_BACK
                                             : plume::RenderCullMode::NONE;
  desc.frontFace = (key.mode_control & 4) ? plume::RenderFrontFace::CLOCKWISE
                                          : plume::RenderFrontFace::COUNTER_CLOCKWISE;
  desc.depthClipEnabled = !(key.mode_control & 8u);
  desc.dynamicDepthBiasEnabled = banjo::renut_gpu::DepthBiasOn() && s.device->getCapabilities().dynamicDepthBias;

  const u32 dc = key.depth_control;
  if (key.depth_format != plume::RenderFormat::UNKNOWN) {
    desc.depthEnabled = dc & 2;
    desc.depthWriteEnabled = dc & 4;
    if (desc.depthEnabled && !desc.depthWriteEnabled && ((dc >> 4) & 7) == 7)
      desc.depthEnabled = false;
    desc.depthFunction = ConvertCompareFunction((dc >> 4) & 7);
    desc.stencilEnabled = dc & 1;
    desc.stencilReference = key.stencil_ref_mask & 0xFF;
    desc.stencilReadMask = (key.stencil_ref_mask >> 8) & 0xFF;
    desc.stencilWriteMask = (key.stencil_ref_mask >> 16) & 0xFF;
    desc.stencilFrontFace.compareFunction = ConvertCompareFunction((dc >> 8) & 7);
    desc.stencilFrontFace.failOp = ConvertStencilOp((dc >> 11) & 7);
    desc.stencilFrontFace.passOp = ConvertStencilOp((dc >> 14) & 7);
    desc.stencilFrontFace.depthFailOp = ConvertStencilOp((dc >> 17) & 7);
    if (dc & 0x80) {
      desc.stencilBackFace.compareFunction = ConvertCompareFunction((dc >> 20) & 7);
      desc.stencilBackFace.failOp = ConvertStencilOp((dc >> 23) & 7);
      desc.stencilBackFace.passOp = ConvertStencilOp((dc >> 26) & 7);
      desc.stencilBackFace.depthFailOp = ConvertStencilOp((dc >> 29) & 7);
    } else {
      desc.stencilBackFace = desc.stencilFrontFace;
    }
    if (desc.stencilEnabled && sasrt::gpu_round::StencilNoopOn()) {
      const bool depth_can_fail =
          desc.depthEnabled && desc.depthFunction != plume::RenderComparisonFunction::ALWAYS;
      const auto noop = [&](const auto &f) {
        if (f.compareFunction != plume::RenderComparisonFunction::ALWAYS)
          return false;
        if ((desc.stencilWriteMask & 0xFF) == 0)
          return true;
        return f.passOp == plume::RenderStencilOp::KEEP &&
               (!depth_can_fail || f.depthFailOp == plume::RenderStencilOp::KEEP);
      };
      if (noop(desc.stencilFrontFace) && noop(desc.stencilBackFace)) {
        desc.stencilEnabled = false;
        sasrt::gpu_round::g_census_stencil_noop.fetch_add(1, std::memory_order_relaxed);
      }
    }
  }
  if (desc.cullMode == plume::RenderCullMode::FRONT_AND_BACK)
    sasrt::gpu_round::g_census_cull_both.fetch_add(1, std::memory_order_relaxed);
  desc.depthTargetFormat = key.depth_format;

  desc.renderTargetCount = key.color_count;
  for (uint32_t i = 0; i < key.color_count; ++i) {
    desc.renderTargetFormat[i] = key.color_formats[i];
    desc.renderTargetBlend[i] = BlendDesc(key.blend_control[i], key.color_mask >> (i * 4));
  }
  desc.multisampling = plume::RenderMultisampling(plume::RenderSampleCounts(key.samples));
  desc.alphaToCoverageEnabled = key.alpha_to_coverage != 0 &&
                                !(key.samples == uint32_t(plume::RenderSampleCount::COUNT_1) &&
                                  banjo::renut_gpu::AlphaToMaskTestOn());

  plume::RenderSpecConstant spec[400];
  uint32_t spec_count = 0;
  for (uint32_t w = 0; w < 8; ++w) {
    for (uint32_t m = key.bool_mask[w]; m; m &= m - 1) {
      const uint32_t b = uint32_t(std::countr_zero(m));
      spec[spec_count++] = plume::RenderSpecConstant(1000 + w * 32 + b, (key.bool_values[w] >> b) & 1u);
    }
  }
  if (key.blend_skip)
    spec[spec_count++] = plume::RenderSpecConstant(900, key.blend_skip);
  if (key.pixel_shader && ((key.reserved >> 4) & 0xFu))
    spec[spec_count++] = plume::RenderSpecConstant(924, (key.reserved >> 4) & 0xFu);
  if (key.pixel_shader && (key.reserved >> 8)) {
    spec[spec_count++] = plume::RenderSpecConstant(925, key.reserved >> 8);
    if (banjo::renut_gpu::TargetBiasRgbOn() && banjo::renut_gpu::DmcWideAlphaOn() && !(key.sasrt_words[7] & 0x10000u) &&
        (key.sasrt_words[7] & 0x0F000000u))
      spec[spec_count++] = plume::RenderSpecConstant(927, 1u | (((key.sasrt_words[7] >> 24) & 0xFu) << 4));
    else if (banjo::renut_gpu::TargetBiasRgbOn())
      spec[spec_count++] = plume::RenderSpecConstant(927, (key.sasrt_words[7] & 0x10000u) ? 2u : 1u);
  }
  if (key.output_trim) {
    spec[spec_count++] = plume::RenderSpecConstant(901, key.output_trim);
    if (banjo::renut_gpu::DiagTrimPoison())
      spec[spec_count++] = plume::RenderSpecConstant(902, 1);
  }
  if (key.alpha_func) {
    spec[spec_count++] = plume::RenderSpecConstant(903, key.alpha_func);
    if (key.alpha_func == 8u)
      sasrt::gpu_round::Count(sasrt::gpu_round::kAlphaSpec);
  }
  if (key.pixel_shader && !sasrt::gpu_round::On(sasrt::gpu_round::kFaceSign))
    spec[spec_count++] = plume::RenderSpecConstant(928, 0);
  if (key.pixel_shader && SasrtSmaaReplacesFxaa() &&
      static_cast<const ShaderCacheEntry *>(key.pixel_shader)->hash == 0x6C215354C35798B8ull)
    spec[spec_count++] = plume::RenderSpecConstant(930, 1);
  if (VertexShaderWritesNoClip(key)) {
    spec[spec_count++] = plume::RenderSpecConstant(929, 0);
    sasrt::gpu_round::Count(sasrt::gpu_round::kClipSpec, 1, 1);
  }
  if (key.pixel_shader && key.fetch_pad) {
    spec[spec_count++] = plume::RenderSpecConstant(926, key.fetch_pad);
    sasrt::gpu_round::Count(sasrt::gpu_round::kPlainFetches);
  }
  if (!key.per_instance_streams && banjo::renut_gpu::TessSpecOn())
    spec[spec_count++] = plume::RenderSpecConstant(904, 1);
  else if (key.tess_kind)
    spec[spec_count++] = plume::RenderSpecConstant(904, key.tess_kind);
  if (key.pixel_shader && key.fetch_pad)
    spec[spec_count++] = plume::RenderSpecConstant(926, key.fetch_pad);
  for (uint32_t k = 0; k < 4; ++k) {
    if (key.fetch_types[k])
      spec[spec_count++] = plume::RenderSpecConstant(920 + k, key.fetch_types[k]);
  }
  for (uint32_t k = 0; k < 5; ++k) {
    if (key.fetch_types_hi[k])
      spec[spec_count++] = plume::RenderSpecConstant(980 + k, key.fetch_types_hi[k]);
  }
  if (key.vertex_shader) {
    if (key.sasrt_words[0])
      spec[spec_count++] = plume::RenderSpecConstant(932, key.sasrt_words[0]);
    if (key.sasrt_words[4]) {
      spec[spec_count++] = plume::RenderSpecConstant(937, key.sasrt_words[4]);
      spec[spec_count++] = plume::RenderSpecConstant(938, key.sasrt_words[5]);
      spec[spec_count++] = plume::RenderSpecConstant(939, key.sasrt_words[6]);
    }
    if (key.sasrt_words[8]) {
      for (uint32_t k = 0; k < 4; ++k)
        spec[spec_count++] = plume::RenderSpecConstant(940 + k, key.sasrt_words[8 + k]);
    }
    if (key.sasrt_words[7] & 4u)
      spec[spec_count++] = plume::RenderSpecConstant(944, 1);
    if ((key.sasrt_words[7] >> 3) & 31u)
      spec[spec_count++] = plume::RenderSpecConstant(945, (key.sasrt_words[7] >> 3) & 31u);
  }
  if (key.pixel_shader) {
    for (uint32_t k = 1; k < 4; ++k) {
      if (key.sasrt_words[k])
        spec[spec_count++] = plume::RenderSpecConstant(933 + k, key.sasrt_words[k]);
    }
    for (uint32_t r = 0; r < 8; ++r) {
      const uint32_t field = (key.sasrt_words[12 + r / 2] >> (16 * (r & 1))) & 0xFFFFu;
      if (field & 0x8000u)
        spec[spec_count++] = plume::RenderSpecConstant(950 + r, field);
      const uint32_t e3 = (key.sasrt_words[16 + r / 4] >> (8 * (r & 3))) & 0xFFu;
      const uint32_t ec = (key.sasrt_words[18 + r / 4] >> (8 * (r & 3))) & 0xFFu;
      if (e3 & 0x80u)
        spec[spec_count++] = plume::RenderSpecConstant(958 + r, e3);
      if (ec & 0x80u)
        spec[spec_count++] = plume::RenderSpecConstant(966 + r, ec);
    }
    for (uint32_t r = 8; r < 16; ++r) {
      const uint32_t k = r - 8;
      const uint32_t field = (key.sasrt_words[20 + k / 2] >> (16 * (k & 1))) & 0xFFFFu;
      if (field & 0x8000u)
        spec[spec_count++] = plume::RenderSpecConstant(1300 + r, field);
      const uint32_t e3 = (key.sasrt_words[24 + k / 4] >> (8 * (k & 3))) & 0xFFu;
      const uint32_t ec = (key.sasrt_words[26 + k / 4] >> (8 * (k & 3))) & 0xFFu;
      if (e3 & 0x80u)
        spec[spec_count++] = plume::RenderSpecConstant(1316 + r, e3);
      if (ec & 0x80u)
        spec[spec_count++] = plume::RenderSpecConstant(1332 + r, ec);
    }
    for (uint32_t i = 0; i < 6; ++i) {
      if (key.sasrt_words[28 + i])
        spec[spec_count++] = plume::RenderSpecConstant(1350 + i, key.sasrt_words[28 + i]);
    }
    if (key.sasrt_words[34] & 1u)
      spec[spec_count++] = plume::RenderSpecConstant(1360, 1);
    if (key.sasrt_words[34] & 4u)
      spec[spec_count++] = plume::RenderSpecConstant(1378, 1);
    if (key.sasrt_words[34] >> 8)
      spec[spec_count++] = plume::RenderSpecConstant(1400, key.sasrt_words[34] >> 8);
    if (key.sasrt_words[35] >> 16)
      spec[spec_count++] = plume::RenderSpecConstant(1401, key.sasrt_words[35] >> 16);
    if ((key.sasrt_words[7] >> 11) & 0xFFFFu)
      spec[spec_count++] = plume::RenderSpecConstant(1402, (key.sasrt_words[7] >> 11) & 0xFFFFu);
    for (uint32_t b = 0; b < 6; ++b) {
      if (key.sasrt_words[35] & (4u << b))
        spec[spec_count++] = plume::RenderSpecConstant(1404 + b, 1);
    }
  }
  if (key.sasrt_words[35] & 2u)
    spec[spec_count++] = plume::RenderSpecConstant(1403, 1);
  if (key.vertex_shader) {
    if (key.sasrt_words[35] & 1u)
      spec[spec_count++] = plume::RenderSpecConstant(1377, 1);
    for (uint32_t k = 0; k < 16; ++k) {
      if (key.bound_fetch_words[k])
        spec[spec_count++] = plume::RenderSpecConstant(1361 + k, key.bound_fetch_words[k]);
    }
    for (uint32_t k = 5; k < 12; ++k) {
      if (key.fetch_types_hi[k])
        spec[spec_count++] = plume::RenderSpecConstant(1384 + k, key.fetch_types_hi[k]);
    }
  }
  if (!banjo::renut_gpu::EarlyHoistOn())
    spec[spec_count++] = plume::RenderSpecConstant(907, 0);
  if (const uint32_t txq = banjo::renut_gpu::TxqMode(); txq != 1u)
    spec[spec_count++] = plume::RenderSpecConstant(908, txq);
  bool early_listed = (key.sasrt_words[34] & 0x20u) && key.alpha_func == 8 && !key.blend_skip && !key.alpha_to_coverage;
#if defined(PLUME_DEKO3D)
  if (early_listed && banjo::renut_gpu::VsKillAndOn() && !key.rectangle_list && !key.point_sprite &&
      plume::Deko3DShaderWritesVertexKill(inputs.vertex_shader))
    early_listed = false;
#endif
  if (key.pixel_shader && banjo::renut_gpu::EarlyZOn() && (!(dc & 4u) || early_listed)) {
    const bool stencil_ops = ((dc >> 11) & 0x1FF) != 0 || ((dc & 0x80) && ((dc >> 23) & 0x1FF) != 0);
    const bool stencil_writes = (dc & 1u) && ((key.stencil_ref_mask >> 16) & 0xFF) != 0 && stencil_ops;
    if (!stencil_writes) {
      spec[spec_count++] = plume::RenderSpecConstant(909, 1);
      if (dc & 4u) {
        static std::atomic<uint32_t> logged{0};
        if (logged.fetch_add(1, std::memory_order_relaxed) < 8)
          RGPU_INFO("[renut] depth tested before PS {:016X}, which writes depth (renut_early_depth_shaders; depth "
                    "control {:08X})", static_cast<const ShaderCacheEntry *>(key.pixel_shader)->hash, dc);
      }
    }
  }
  if (key.pixel_shader && ((banjo::renut_gpu::Gpr32On() && !(key.reserved & 2u)) ||
                           (key.sasrt_words[7] & 3u)))
    spec[spec_count++] = plume::RenderSpecConstant(910, 1);
  if (key.pixel_shader && (key.sasrt_words[7] & 0x100u))
    spec[spec_count++] = plume::RenderSpecConstant(975, 0);
  if (key.pixel_shader && (key.sasrt_words[7] & 0x200u))
    spec[spec_count++] = plume::RenderSpecConstant(976, 0);
  if (key.pixel_shader && (key.sasrt_words[7] & 0x400u))
    spec[spec_count++] = plume::RenderSpecConstant(977, 1);
  if (key.pixel_shader && banjo::renut_gpu::LightBranchOn() && !(key.reserved & 1u))
    spec[spec_count++] = plume::RenderSpecConstant(911, 1);
  if (key.pixel_shader && banjo::renut_gpu::NullPsOn())
    spec[spec_count++] = plume::RenderSpecConstant(912, 1);
  if (banjo::renut_gpu::SkinOnceOn() && !(key.reserved & 4u))
    spec[spec_count++] = plume::RenderSpecConstant(913, 1);
  if (key.pixel_shader && (key.sasrt_words[7] >> 28)) {
    spec[spec_count++] = plume::RenderSpecConstant(990, key.sasrt_words[7] >> 28);
    static std::atomic<uint32_t> logged{0};
    if (logged.fetch_add(1, std::memory_order_relaxed) < 4)
      RGPU_INFO("[7e3] a pipeline with the 7e3 clamp (constant 990 = {}) for its 2_10_10_10_FLOAT targets",
                key.sasrt_words[7] >> 28);
  }
#if defined(PLUME_DEKO3D)
  if (banjo::renut_gpu::VsKillAndOn() && key.pixel_shader && !key.rectangle_list && !key.point_sprite &&
      plume::Deko3DShaderWritesVertexKill(inputs.vertex_shader))
    spec[spec_count++] = plume::RenderSpecConstant(914, 1);
#endif
#if defined(PLUME_DEKO3D)
  AddRawVertexInputs(key, inputs, layout, spec, spec_count);
#endif
  desc.specConstants = spec_count ? spec : nullptr;
  desc.specConstantsCount = spec_count;
  if (REXCVAR_GET(banjo_deko3d_variant_log)) {
    static std::mutex log_mutex;
    static std::unordered_set<std::string> logged;
    static std::ofstream log_file(banjo::renut_gpu::NextToExecutable("deko3d_variants.txt"), std::ios::app);
    const auto *vs_entry = static_cast<const ShaderCacheEntry *>(key.vertex_shader);
    const auto *ps_entry = static_cast<const ShaderCacheEntry *>(key.pixel_shader);
    std::string line = fmt::format("vs {:016X} ps {:016X}", vs_entry ? vs_entry->hash : 0, ps_entry ? ps_entry->hash : 0);
    for (uint32_t i = 0; i < spec_count; ++i)
      line += fmt::format(" {}={}", spec[i].index, spec[i].value);
    line += fmt::format(" | targets {} format0 {} blend0 {:08X} mask {:04X} depth {:08X} a2c {} gs {}", key.color_count,
                        int(key.color_formats[0]), key.blend_control[0], key.color_mask, key.depth_control,
                        key.alpha_to_coverage, key.point_sprite | key.rectangle_list);
    std::lock_guard<std::mutex> lock(log_mutex);
    if (log_file && logged.insert(line).second) {
      log_file << line << '\n';
      log_file.flush();
    }
  }

  plume::RenderInputSlot slots[kMaxVertexStreams + 1];
  uint32_t slot_count = 0;
  for (uint32_t stream = 0; stream < kMaxVertexStreams; ++stream) {
    const HostVertexStream &hs = layout.streams[stream];
    if (hs.used) {
      slots[slot_count++] = plume::RenderInputSlot(
          stream, hs.host_stride,
          key.per_instance_streams ? plume::RenderInputSlotClassification::PER_INSTANCE_DATA
                                   : plume::RenderInputSlotClassification::PER_VERTEX_DATA);
    }
  }
  slots[slot_count++] = plume::RenderInputSlot(kZeroStreamSlot, 0);
  desc.inputSlots = slots;
  desc.inputSlotsCount = slot_count;
  desc.inputElements = layout.input_elements.data();
  desc.inputElementsCount = uint32_t(layout.input_elements.size());

  auto pipeline = s.device->createGraphicsPipeline(desc);
  if (GraphicsPipelineCreated(pipeline.get())) {
    const auto *vs = static_cast<const ShaderCacheEntry *>(key.vertex_shader);
    const auto *ps = static_cast<const ShaderCacheEntry *>(key.pixel_shader);
    pipeline->setName(fmt::format("vs_{:016x} ps_{:016x}", vs ? vs->hash : 0, ps ? ps->hash : 0));
    return pipeline;
  }
  return nullptr;
}

constexpr char kListMagic[4] = {'R', 'N', 'P', 'L'};
constexpr u32 kListVersion = 9;
constexpr u32 kListV3KeySize = 184;
constexpr u32 kListV4KeySize = 192;
constexpr u32 kListV5KeySize = 216;
constexpr u32 kListV6KeySize = 264;
constexpr u32 kListV7KeySize = 296;
constexpr u32 kListV8KeySize = 320;
constexpr u32 kListV8FetchTypesHi = kListV7KeySize;
static_assert(sizeof(PipelineKey) == kListV7KeySize + 176, "version 9 adds forty-four words at the key's end");

struct ListHeader {
  char magic[4];
  u32 version;
  u32 key_size;
  u32 streams;
};

class ByteWriter {
public:
  template <typename T>
  void Put(const T &value) {
    const auto *p = reinterpret_cast<const char *>(&value);
    bytes_.insert(bytes_.end(), p, p + sizeof(T));
  }
  void PutBytes(const void *data, size_t size) {
    const auto *p = static_cast<const char *>(data);
    bytes_.insert(bytes_.end(), p, p + size);
  }
  const std::vector<char> &Bytes() const { return bytes_; }

private:
  std::vector<char> bytes_;
};

class ByteReader {
public:
  ByteReader(const char *data, size_t size) : data_(data), size_(size) {}
  template <typename T>
  bool Get(T &value) {
    if (size_ - at_ < sizeof(T))
      return false;
    std::memcpy(&value, data_ + at_, sizeof(T));
    at_ += sizeof(T);
    return true;
  }
  bool GetBytes(void *out, size_t size) {
    if (size_ - at_ < size)
      return false;
    std::memcpy(out, data_ + at_, size);
    at_ += size;
    return true;
  }

private:
  const char *data_;
  size_t size_;
  size_t at_ = 0;
};

PipelineKey StoredKey(const PipelineKey &key) {
  PipelineKey stored = key;
  const auto *vs = static_cast<const ShaderCacheEntry *>(key.vertex_shader);
  const auto *ps = static_cast<const ShaderCacheEntry *>(key.pixel_shader);
  const uint64_t vs_hash = vs ? vs->hash : 0, ps_hash = ps ? ps->hash : 0;
  static_assert(sizeof(stored.vertex_shader) == sizeof(uint64_t));
  std::memcpy(&stored.vertex_shader, &vs_hash, sizeof(vs_hash));
  std::memcpy(&stored.pixel_shader, &ps_hash, sizeof(ps_hash));
  return stored;
}

std::vector<char> EncodeRecord(const PipelineKey &key, const HostVertexLayout &layout) {
  ByteWriter w;
  w.Put(StoredKey(key));
  for (u32 s = 0; s < kMaxVertexStreams; ++s) {
    w.Put(u8(layout.streams[s].used ? 1 : 0));
    w.Put(u32(layout.streams[s].host_stride));
  }
  w.Put(u32(layout.input_elements.size()));
  for (const plume::RenderInputElement &e : layout.input_elements) {
    const std::string name = e.semanticName ? e.semanticName : "";
    w.Put(u8(name.size()));
    w.PutBytes(name.data(), name.size());
    w.Put(u32(e.semanticIndex));
    w.Put(u32(e.location));
    w.Put(u32(e.format));
    w.Put(u32(e.slotIndex));
    w.Put(u32(e.alignedByteOffset));
  }
  return w.Bytes();
}

struct JobLayout {
  HostVertexLayout layout;
  std::deque<std::string> names;
};
bool FetchSpecialised(const PipelineKey &key) {
  if (key.tess_kind)
    return true;
  for (const uint32_t w : key.fetch_types) {
    if (w)
      return true;
  }
  for (const uint32_t w : key.fetch_types_hi) {
    if (w)
      return true;
  }
  for (const uint32_t w : key.bound_fetch_words) {
    if (w)
      return true;
  }
  return false;
}

REXCVAR_DEFINE_BOOL(ssasr_gpu_round_urgent, true, "SSASR/GPU",
                    "deko3d renderer: a specialised pipeline a draw asked for (alpha function, plain fetches, 1x, "
                    "stacked 3D, fetch conversion words) compiles its missing shader variants at once on the prebuild "
                    "worker, not behind the background compile share's rests (same pixels: only when the draws get "
                    "their own variants changes). false: as before (banjo_deko3d_background_compile_share)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool RoundSpecialised(const PipelineKey &key) {
  if (key.alpha_func || key.fetch_pad)
    return true;
  for (const uint32_t w : key.sasrt_words) {
    if (w)
      return true;
  }
  return false;
}
std::atomic<uint64_t> g_round_urgent_builds{0};

struct Job {
  PipelineKey key{};
  uint64_t hash = 0;
  std::shared_ptr<const JobLayout> layout;
  enum class Stage { Pending, Building, Done } stage = Stage::Pending;
  std::unique_ptr<plume::RenderPipeline> pipeline;
  int64_t done_ms = 0;
  bool released = false;
  u32 shaders_missing = 0;
  bool for_draw = false;
};

std::shared_ptr<const JobLayout> JobLayoutFor(const std::string &bytes, std::unique_ptr<JobLayout> fresh) {
  static std::mutex mutex;
  static std::unordered_map<std::string, std::shared_ptr<const JobLayout>> layouts;
  std::lock_guard lock(mutex);
  auto [it, made] = layouts.try_emplace(bytes);
  if (made)
    it->second = std::move(fresh);
  return it->second;
}

bool DecodeRecord(const char *data, size_t size, Job &job) {
  ByteReader r(data, size);
  PipelineKey stored;
  if (!r.Get(stored))
    return false;
  uint64_t vs_hash, ps_hash;
  std::memcpy(&vs_hash, &stored.vertex_shader, sizeof(vs_hash));
  std::memcpy(&ps_hash, &stored.pixel_shader, sizeof(ps_hash));
  const ShaderCacheEntry *vs = FindShaderEntry(vs_hash);
  const ShaderCacheEntry *ps = ps_hash ? FindShaderEntry(ps_hash) : nullptr;
  if (!vs || (ps_hash && !ps))
    return false;
  job.key = stored;
  job.key.vertex_shader = vs;
  job.key.pixel_shader = ps;
  if (!banjo::renut_gpu::BlendSkipOn())
    job.key.blend_skip = 0;
  if (!banjo::renut_gpu::OutputTrimOn())
    job.key.output_trim = 0;
  if (!banjo::renut_gpu::AlphaSpecOn() && !sasrt::gpu_round::On(sasrt::gpu_round::kAlphaSpec))
    job.key.alpha_func = 0;
  if (!banjo::renut_gpu::PlainFetchesOn())
    job.key.fetch_pad = 0;
  if (!banjo::renut_gpu::FetchSpecOn()) {
    std::memset(job.key.fetch_types, 0, sizeof(job.key.fetch_types));
    std::memset(job.key.fetch_types_hi, 0, sizeof(job.key.fetch_types_hi));
    job.key.tess_kind = 0;
  }
  {
    uint32_t *w = job.key.sasrt_words;
    if (!sasrt::gpu_round::On(sasrt::gpu_round::kVsScreenSpec))
      w[0] &= ~3u;
    if (!sasrt::gpu_round::On(sasrt::gpu_round::kVsRemapSpec))
      w[0] &= ~12u;
    if (!sasrt::gpu_round::On(sasrt::gpu_round::kStackSpec))
      w[1] = 0;
    if (!sasrt::gpu_round::On(sasrt::gpu_round::kStackFilterSpec))
      w[2] = w[3] = 0;
    if (!sasrt::gpu_round::On(sasrt::gpu_round::kFetchEndianSpec))
      w[4] = w[5] = w[6] = 0;
    if (!sasrt::gpu_round::On(sasrt::gpu_round::kGprCap))
      w[7] &= ~1u;
    if (!sasrt::gpu_round::On(sasrt::gpu_round::kGprCapFilter))
      w[7] &= ~2u;
    if (!sasrt::gpu_round::On(sasrt::gpu_round::kExportFmtSpec))
      w[8] = w[9] = w[10] = w[11] = 0;
    if (!sasrt::gpu_round::On(sasrt::gpu_round::kFetchConvSpec))
      w[12] = w[13] = w[14] = w[15] = 0;
    if (!sasrt::gpu_round::On(sasrt::gpu_round::kFetchExpSpec))
      w[16] = w[17] = w[18] = w[19] = 0;
  }
  if (!banjo::renut_gpu::BoolSpecOn()) {
    std::memset(job.key.bool_mask, 0, sizeof(job.key.bool_mask));
    std::memset(job.key.bool_values, 0, sizeof(job.key.bool_values));
  }
  job.key.reserved &= ~7u;
  job.hash = HashKey(job.key);
  auto fresh = std::make_unique<JobLayout>();
  std::string bytes;
  const auto put = [&bytes](const void *p, size_t n) { bytes.append(static_cast<const char *>(p), n); };
  for (u32 s = 0; s < kMaxVertexStreams; ++s) {
    u8 used;
    u32 stride;
    if (!r.Get(used) || !r.Get(stride))
      return false;
    fresh->layout.streams[s].used = used != 0;
    fresh->layout.streams[s].host_stride = stride;
    put(&used, sizeof(used));
    put(&stride, sizeof(stride));
  }
  u32 count;
  if (!r.Get(count) || count > 64)
    return false;
  put(&count, sizeof(count));
  for (u32 i = 0; i < count; ++i) {
    u8 length;
    std::string name;
    u32 index, location, format, slot, offset;
    if (!r.Get(length))
      return false;
    name.resize(length);
    if (!r.GetBytes(name.data(), length) || !r.Get(index) || !r.Get(location) || !r.Get(format) ||
        !r.Get(slot) || !r.Get(offset)) {
      return false;
    }
    put(&length, sizeof(length));
    put(name.data(), length);
    for (const u32 v : {index, location, format, slot, offset})
      put(&v, sizeof(v));
    fresh->names.push_back(std::move(name));
    fresh->layout.input_elements.emplace_back(fresh->names.back().c_str(), index, location,
                                              plume::RenderFormat(format), slot, offset);
  }
  job.layout = JobLayoutFor(bytes, std::move(fresh));
  return true;
}

void PipelineListWriterMain();
struct PipelineList {
  std::FILE *out = nullptr;
  std::atomic<bool> failed{false};
  std::unordered_set<uint64_t> listed;
  static constexpr auto kListSync = std::chrono::seconds(1);
  std::mutex pending_mutex;
  std::vector<char> pending;
  bool writer_started = false;

  void Append(const PipelineKey &key, uint64_t hash, const HostVertexLayout &layout) {
    if (failed.load(std::memory_order_relaxed) || !listed.insert(hash).second)
      return;
    const std::vector<char> record = EncodeRecord(key, layout);
    const u32 size = u32(record.size());
    {
      std::lock_guard lock(pending_mutex);
      const size_t at = pending.size();
      pending.resize(at + sizeof(size) + record.size());
      std::memcpy(pending.data() + at, &size, sizeof(size));
      std::memcpy(pending.data() + at + sizeof(size), record.data(), record.size());
    }
    if (!writer_started) {
      writer_started = true;
      banjo::renut_gpu::StartLongLivedThread(PipelineListWriterMain, 128 * 1024);
    }
  }

  void WriterLoop() {
    banjo::renut_gpu::OnBackgroundThreadStart("pipeline list writer");
    std::vector<char> batch;
    for (;;) {
      std::this_thread::sleep_for(kListSync);
      {
        std::lock_guard lock(pending_mutex);
        batch.swap(pending);
      }
      if (batch.empty())
        continue;
      if (!out) {
        const std::filesystem::path path = banjo::renut_gpu::NextToShaders(REXCVAR_GET(renut_pipeline_list));
        std::error_code ec;
        const bool fresh = !std::filesystem::exists(path, ec) || std::filesystem::file_size(path, ec) == 0;
        out = std::fopen(path.string().c_str(), "ab");
        if (!out) {
          failed.store(true, std::memory_order_relaxed);
          RGPU_WARN("Pipeline list {} cannot be written; pipelines are not built ahead next time",
                    path.string());
          return;
        }
        if (fresh) {
          ListHeader header{};
          std::memcpy(header.magic, kListMagic, 4);
          header.version = kListVersion;
          header.key_size = sizeof(PipelineKey);
          header.streams = kMaxVertexStreams;
          std::fwrite(&header, sizeof(header), 1, out);
        }
      }
      std::fwrite(batch.data(), 1, batch.size(), out);
      std::fflush(out);
#if defined(_WIN32)
      _commit(_fileno(out));
#else
      fsync(fileno(out));
#endif
      batch.clear();
    }
  }
};
PipelineList g_list;
void PipelineListWriterMain() { g_list.WriterLoop(); }

}

void SyncPipelineListLocked() {}

namespace {

std::vector<std::unique_ptr<Job>> LoadList() {
  std::vector<std::unique_ptr<Job>> jobs;
  const std::filesystem::path path = banjo::renut_gpu::NextToShaders(REXCVAR_GET(renut_pipeline_list));
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return jobs;
  std::vector<char> bytes;
  if (REXCVAR_GET(renut_pipeline_list_read_whole)) {
    in.seekg(0, std::ios::end);
    const std::streamoff length = in.tellg();
    in.seekg(0, std::ios::beg);
    if (length > 0) {
      bytes.resize(size_t(length));
      if (!in.read(bytes.data(), std::streamsize(bytes.size())))
        bytes.resize(size_t(std::max<std::streamsize>(in.gcount(), 0)));
    }
  } else {
    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  in.close();
  ListHeader header{};
  if (bytes.size() >= sizeof(header))
    std::memcpy(&header, bytes.data(), sizeof(header));
  const bool header_ok = bytes.size() >= sizeof(header) && std::memcmp(header.magic, kListMagic, 4) == 0 &&
                         header.streams == kMaxVertexStreams;
  const bool valid = header_ok && header.version == kListVersion && header.key_size == sizeof(PipelineKey);
  const u32 old_key_size = !header_ok                                                        ? 0
                           : header.version == 3 && header.key_size == kListV3KeySize ? kListV3KeySize
                           : header.version == 4 && header.key_size == kListV4KeySize ? kListV4KeySize
                           : header.version == 5 && header.key_size == kListV5KeySize ? kListV5KeySize
                           : header.version == 6 && header.key_size == kListV6KeySize ? kListV6KeySize
                           : header.version == 7 && header.key_size == kListV7KeySize ? kListV7KeySize
                           : header.version == 8 && header.key_size == kListV8KeySize ? kListV8KeySize
                           : header.version == 8 && header.key_size == sizeof(PipelineKey) ? u32(sizeof(PipelineKey))
                                                                                     : 0;
  const bool v3 = old_key_size != 0;
  const bool v8_419 = header_ok && header.version == 8 && header.key_size == kListV8KeySize;
  if (!valid && !v3) {
    std::error_code ec;
    std::filesystem::remove(path, ec);
    return jobs;
  }
  std::unordered_set<uint64_t> seen;
  std::vector<char> converted;
  if (v3) {
    ListHeader h4 = header;
    h4.version = kListVersion;
    h4.key_size = sizeof(PipelineKey);
    converted.resize(sizeof(h4));
    std::memcpy(converted.data(), &h4, sizeof(h4));
  }
  size_t at = sizeof(header);
  std::vector<char> record;
  while (bytes.size() - at >= sizeof(u32)) {
    u32 size;
    std::memcpy(&size, bytes.data() + at, sizeof(size));
    at += sizeof(size);
    if (bytes.size() - at < size)
      break;
    const char *data = bytes.data() + at;
    u32 data_size = size;
    if (v3) {
      if (size < old_key_size)
        break;
      record.assign(data, data + old_key_size);
      record.resize(sizeof(PipelineKey), 0);
      if (v8_419) {
        std::memcpy(record.data() + offsetof(PipelineKey, fetch_types_hi), data + kListV8FetchTypesHi, 5 * sizeof(u32));
        std::memset(record.data() + kListV8FetchTypesHi, 0, kListV8KeySize - kListV8FetchTypesHi);
      }
      record.insert(record.end(), data + old_key_size, data + size);
      data = record.data();
      data_size = u32(record.size());
      const size_t o = converted.size();
      converted.resize(o + sizeof(u32) + data_size);
      std::memcpy(converted.data() + o, &data_size, sizeof(u32));
      std::memcpy(converted.data() + o + sizeof(u32), data, data_size);
    }
    auto job = std::make_unique<Job>();
    if (DecodeRecord(data, data_size, *job) && seen.insert(job->hash).second)
      jobs.push_back(std::move(job));
    at += size;
  }
  if (v3) {
    std::ofstream rewrite(path, std::ios::binary | std::ios::trunc);
    if (rewrite)
      rewrite.write(converted.data(), std::streamsize(converted.size()));
    RGPU_INFO("Pipeline list {}: version {}, {} pipelines kept as version {} (the new key fields generic)",
              path.string(), header.version, jobs.size(), kListVersion);
  }
  g_list.listed = std::move(seen);
  return jobs;
}

struct Prebuild {
  std::mutex mutex;
  std::condition_variable work;
  std::condition_variable done;
  std::vector<std::unique_ptr<Job>> jobs;
  std::unordered_map<uint64_t, std::vector<Job *>> by_hash;
  std::deque<Job *> queue;
  std::unordered_set<const ShaderCacheEntry *> loaded;
  std::unordered_map<const ShaderCacheEntry *, std::vector<Job *>> waiting;
  u32 workers = 0;
  u32 building = 0;
  bool stop = false;
  bool started = false;
  std::unordered_map<const ShaderCacheEntry *, std::unique_ptr<plume::RenderShader>> shaders;
};
Prebuild g_prebuild;

plume::RenderShader *PrebuildShader(const ShaderCacheEntry *entry) {
  if (!entry)
    return nullptr;
  auto &slot = g_prebuild.shaders[entry];
  if (!slot)
    slot = CreateCachedShader(State().device.get(), *entry);
  return slot.get();
}

void PrebuildWorker() {
#if defined(_WIN32)
  SetThreadDescription(GetCurrentThread(), L"renut pipeline prebuild");
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
  banjo::renut_gpu::OnPrebuildWorkerStart();
#if defined(PLUME_DEKO3D)
  plume::Deko3DSetBackgroundThread(true);
#endif
  std::unique_lock lock(g_prebuild.mutex);
  for (;;) {
    g_prebuild.work.wait(lock, [] { return g_prebuild.stop || !g_prebuild.queue.empty(); });
    if (g_prebuild.stop)
      break;
    Job &job = *g_prebuild.queue.front();
    g_prebuild.queue.pop_front();
    if (job.stage != Job::Stage::Pending)
      continue;
    job.stage = Job::Stage::Building;
    ++g_prebuild.building;
    PipelineInputs inputs;
    inputs.vertex_shader = PrebuildShader(static_cast<const ShaderCacheEntry *>(job.key.vertex_shader));
    inputs.pixel_shader = PrebuildShader(static_cast<const ShaderCacheEntry *>(job.key.pixel_shader));
    inputs.layout = &job.layout->layout;
    const bool shaders = inputs.vertex_shader && (!job.key.pixel_shader || inputs.pixel_shader);
    const bool for_draw = job.for_draw;
    const bool fetch_urgent = FetchSpecialised(job.key);
    static const bool round_urgent_on = REXCVAR_GET(ssasr_gpu_round_urgent);
    const bool round_urgent = !fetch_urgent && round_urgent_on && job.for_draw && RoundSpecialised(job.key);
    const bool urgent = fetch_urgent || round_urgent;
    if (round_urgent)
      g_round_urgent_builds.fetch_add(1, std::memory_order_relaxed);
    const auto build_start = std::chrono::steady_clock::now();
    lock.unlock();
#if defined(PLUME_DEKO3D)
    plume::Deko3DSetDrawVariants(for_draw);
    plume::Deko3DSetUrgentVariants(urgent);
#endif
    std::unique_ptr<plume::RenderPipeline> pipeline = shaders ? Build(job.key, inputs) : nullptr;
#if defined(PLUME_DEKO3D)
    plume::Deko3DSetDrawVariants(false);
    plume::Deko3DSetUrgentVariants(false);
#endif
    if (fetch_urgent) {
      const auto *vs_entry = static_cast<const ShaderCacheEntry *>(job.key.vertex_shader);
      const auto &t = job.key.fetch_types;
      RGPU_INFO("fetch spec (banjo_gpu_fetch_spec): VS {:016X}'s pipeline with patch kind {} and fetch types "
                "{:X} {:X} {:X} {:X} (+1) {} in {} ms{}",
                vs_entry ? vs_entry->hash : 0, job.key.tess_kind, t[0], t[1], t[2], t[3],
                pipeline ? "built" : "FAILED",
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - build_start)
                    .count(),
                for_draw ? ", for a draw" : ", from the list");
    }
    lock.lock();
    job.pipeline = std::move(pipeline);
    job.stage = Job::Stage::Done;
    job.done_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now().time_since_epoch())
                      .count();
    g_prebuild_epoch.fetch_add(1, std::memory_order_release);
    if (--g_prebuild.building == 0 && g_prebuild.queue.empty())
      g_prebuild.shaders.clear();
    g_prebuild.done.notify_all();
  }
  if (--g_prebuild.workers == 0)
    g_prebuild.shaders.clear();
  g_prebuild.done.notify_all();
}

void QueueOrWait(Job &job) {
  for (const void *shader : {job.key.vertex_shader, job.key.pixel_shader}) {
    const auto *entry = static_cast<const ShaderCacheEntry *>(shader);
    if (entry && !g_prebuild.loaded.contains(entry)) {
      ++job.shaders_missing;
      g_prebuild.waiting[entry].push_back(&job);
    }
  }
  if (job.shaders_missing == 0) {
    if (job.for_draw)
      g_prebuild.queue.push_front(&job);
    else
      g_prebuild.queue.push_back(&job);
  }
}

void StartWorkersLocked() {
  if (g_prebuild.workers != 0 || g_prebuild.stop || g_prebuild.started)
    return;
  g_prebuild.started = true;
  const u32 cores = std::max(1u, std::thread::hardware_concurrency());
  const u32 workers = banjo::renut_gpu::PrebuildWorkers(std::clamp(cores / 2, 1u, 4u));
  g_prebuild.workers = workers;
  for (u32 i = 0; i < workers; ++i)
    banjo::renut_gpu::StartLongLivedThread(PrebuildWorker, 512 * 1024);
}

enum class SpecState { Ready, Pending, Failed };
SpecState SpecialisedPipeline(const PipelineKey &key, uint64_t hash, const HostVertexLayout &layout,
                              std::unique_ptr<plume::RenderPipeline> &out) {
  std::lock_guard lock(g_prebuild.mutex);
  if (g_prebuild.stop)
    return SpecState::Failed;
  auto &jobs = g_prebuild.by_hash[hash];
  for (Job *j : jobs) {
    if (std::memcmp(&j->key, &key, sizeof(key)) != 0)
      continue;
    if (j->stage != Job::Stage::Done) {
      const bool first_ask = !j->for_draw;
      j->for_draw = true;
      if (j->released) {
        j->released = false;
        g_prebuild.queue.push_front(j);
        StartWorkersLocked();
        g_prebuild.work.notify_one();
      } else if (first_ask && j->stage == Job::Stage::Pending && j->shaders_missing == 0) {
        std::erase(g_prebuild.queue, j);
        g_prebuild.queue.push_front(j);
        g_prebuild.work.notify_one();
      }
      return SpecState::Pending;
    }
    if (!j->pipeline)
      return SpecState::Failed;
    out = std::move(j->pipeline);
    return SpecState::Ready;
  }
  auto job = std::make_unique<Job>();
  const std::vector<char> record = EncodeRecord(key, layout);
  if (!DecodeRecord(record.data(), record.size(), *job))
    return SpecState::Failed;
  job->key = key;
  job->hash = hash;
  Job *j = job.get();
  j->for_draw = true;
  g_prebuild.jobs.push_back(std::move(job));
  jobs.push_back(j);
  QueueOrWait(*j);
  StartWorkersLocked();
  g_prebuild.work.notify_one();
  return SpecState::Pending;
}

REXCVAR_DEFINE_BOOL(asura_renut_generic_keeps_clamps, false, "Banjo/Renut",
                    "From asura-nx: the generic pipeline a draw takes while its variant builds keeps the 7e3 and 16-bit "
                    "fixed-point clamps (more generic variants in the DKSH cache; a clamped generic the prebuild has not "
                    "made makes the draw wait for its compile). Off by default (port 390): the plain generic, as before. "
                    "Read at start")
    .lifecycle(::rex::cvar::Lifecycle::kInitOnly);
inline uint32_t AsuraGenericKeptWord7() {
  static const uint32_t keep = REXCVAR_GET(asura_renut_generic_keeps_clamps)
                                   ? (0xF0010000u | (banjo::renut_gpu::DmcWideAlphaOn() ? 0x0F000000u : 0u))
                                   : 0u;
  return keep;
}

bool Specialised(const PipelineKey &key) {
  if (key.alpha_func || key.tess_kind || key.fetch_pad)
    return true;
  const uint32_t kept7 = AsuraGenericKeptWord7();
  for (uint32_t i = 0; i < 20; ++i) {
    const uint32_t w = (i == 7) ? (key.sasrt_words[7] & ~kept7) : key.sasrt_words[i];
    if (w)
      return true;
  }
  for (const uint32_t w : key.fetch_types) {
    if (w)
      return true;
  }
  for (const uint32_t w : key.bound_fetch_words) {
    if (w)
      return true;
  }
  for (const uint32_t w : key.fetch_types_hi) {
    if (w)
      return true;
  }
  for (const uint32_t w : key.bool_mask) {
    if (w)
      return true;
  }
  return false;
}

std::unordered_set<uint64_t> g_spec_failed;

REXCVAR_DEFINE_BOOL(renut_fetch_spec_hi_fallback, true, "Renut",
                    "While a pipeline specialised for fetches 4-8 (renut_fetch_spec_slots) builds, its draws take the "
                    "four-slot pipeline of the same key when that one is built already (as before port 419), not the "
                    "plain generic one; never builds one for it. false: the plain generic one")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
uint64_t g_fetch_hi_fallback_draws = 0;

plume::RenderPipeline *BuiltPipelineNoQueue(const PipelineKey &key, uint64_t hash) {
  if (auto it = g_pipelines.find(hash); it != g_pipelines.end()) {
    for (auto &cached : it->second) {
      if (std::memcmp(&cached.key, &key, sizeof(key)) == 0)
        return cached.pipeline.get();
    }
  }
  std::unique_ptr<plume::RenderPipeline> done;
  {
    std::lock_guard lock(g_prebuild.mutex);
    auto it = g_prebuild.by_hash.find(hash);
    if (it == g_prebuild.by_hash.end())
      return nullptr;
    for (Job *j : it->second) {
      if (std::memcmp(&j->key, &key, sizeof(key)) != 0)
        continue;
      if (j->stage == Job::Stage::Done && j->pipeline)
        done = std::move(j->pipeline);
      break;
    }
  }
  if (!done)
    return nullptr;
  auto &bucket = g_pipelines[hash];
  bucket.push_back({key, std::move(done)});
  return bucket.back().pipeline.get();
}

plume::RenderPipeline *TakePrebuilt(const PipelineKey &key, uint64_t hash,
                                    std::unique_ptr<plume::RenderPipeline> &out, bool &claimed) {
  claimed = false;
  std::unique_lock lock(g_prebuild.mutex);
  auto it = g_prebuild.by_hash.find(hash);
  if (it == g_prebuild.by_hash.end())
    return nullptr;
  Job *job = nullptr;
  for (Job *j : it->second) {
    if (std::memcmp(&j->key, &key, sizeof(key)) == 0)
      job = j;
  }
  if (!job)
    return nullptr;
  if (job->stage == Job::Stage::Pending) {
    job->stage = Job::Stage::Done;
    job->released = false;
    claimed = true;
    return nullptr;
  }
#if defined(PLUME_DEKO3D)
  const bool hurry = job->stage != Job::Stage::Done;
  if (hurry)
    plume::Deko3DHurryCompiles(true);
#endif
  g_prebuild.done.wait(lock, [job] { return job->stage == Job::Stage::Done; });
#if defined(PLUME_DEKO3D)
  if (hurry)
    plume::Deko3DHurryCompiles(false);
#endif
  out = std::move(job->pipeline);
  return out.get();
}

}

bool BuildDrawLayout(VideoState &s) {
  plume::RenderDescriptorSetBuilder textures;
  textures.begin();
  textures.addTexture(0, kTextureDescriptorCount);
  textures.end(true, kTextureDescriptorCount);

  plume::RenderDescriptorSetBuilder samplers;
  samplers.begin();
  samplers.addSampler(0, kSamplerDescriptorCount);
  samplers.end(true, kSamplerDescriptorCount);

  plume::RenderPipelineLayoutBuilder layout;
  layout.begin(false, true);
  layout.addDescriptorSet(textures);
  layout.addDescriptorSet(textures);
  layout.addDescriptorSet(textures);
  layout.addDescriptorSet(samplers);
  layout.addDescriptorSet(textures);
  plume::RenderDescriptorSetBuilder constants;
  constants.begin();
  constants.addConstantBufferDynamic(0);
  constants.end();
  if (UsesVulkanBindings()) {
    layout.addDescriptorSet(constants);
    layout.addDescriptorSet(constants);
    layout.addDescriptorSet(constants);
    layout.addPushConstant(0, 4, sizeof(DrawPushConstants),
                           plume::RenderShaderStageFlag::VERTEX | plume::RenderShaderStageFlag::GEOMETRY |
                               plume::RenderShaderStageFlag::PIXEL);
  } else {
    layout.addRootDescriptor(0, 4, plume::RenderRootDescriptorType::CONSTANT_BUFFER);
    layout.addRootDescriptor(1, 4, plume::RenderRootDescriptorType::CONSTANT_BUFFER);
    layout.addRootDescriptor(2, 4, plume::RenderRootDescriptorType::CONSTANT_BUFFER);
    layout.addRootDescriptor(0, 5, plume::RenderRootDescriptorType::SHADER_RESOURCE);
    layout.addRootDescriptor(0, 6, plume::RenderRootDescriptorType::UNORDERED_ACCESS);
  }
  layout.end();
  s.draw_layout = layout.create(s.device.get());
  if (!s.draw_layout) {
    RGPU_ERROR("Draw pipeline layout creation failed");
    return false;
  }
  return true;
}

static plume::RenderPipeline *GetPipelineSlow(const PipelineKey &key, const PipelineInputs &inputs, uint8_t &kind,
                                              uint64_t &memo_epoch);

static_assert(sizeof(PipelineKey) % 8 == 0, "PipelineKey compared in words");
inline bool KeyEqual(const PipelineKey &a, const PipelineKey &b) {
  const auto *x = reinterpret_cast<const uint8_t *>(&a);
  const auto *y = reinterpret_cast<const uint8_t *>(&b);
  constexpr size_t kSize = sizeof(PipelineKey);
#if defined(__aarch64__)
  uint8x16_t acc = vdupq_n_u8(0);
  size_t i = 0;
  for (; i + 16 <= kSize; i += 16)
    acc = vorrq_u8(acc, veorq_u8(vld1q_u8(x + i), vld1q_u8(y + i)));
  uint64_t rest = 0;
  for (; i < kSize; i += 8) {
    uint64_t u, v;
    std::memcpy(&u, x + i, 8);
    std::memcpy(&v, y + i, 8);
    rest |= u ^ v;
  }
  const uint64x2_t o = vreinterpretq_u64_u8(acc);
  return (vgetq_lane_u64(o, 0) | vgetq_lane_u64(o, 1) | rest) == 0;
#else
  return std::memcmp(x, y, kSize) == 0;
#endif
}


uint64_t g_pipeline_lookups = 0;
uint64_t PipelineLookupsLocked() { return g_pipeline_lookups; }

bool g_last_lookup_provisional = false;
bool LastPipelineProvisionalLocked() { return g_last_lookup_provisional; }

plume::RenderPipeline *GetPipelineLocked(const PipelineKey &key, const PipelineInputs &inputs) {
  ++g_pipeline_lookups;
  g_last_lookup_provisional = false;
  if (g_last_pipeline && KeyEqual(g_last_key, key))
    return g_last_pipeline;
  const bool memo_on = banjo::renut_gpu::PipelineMemoOn();
  const uint64_t key_hash = PipelineMemoHash(key);
  const uint32_t set = PipelineMemoSet(key_hash);
  PipelineMemo *ways = g_pipeline_memo[set];
  uint64_t *tags = g_pipeline_memo_tags[set];
  if (memo_on) {
    for (uint32_t w = 0; w < 2; ++w) {
      if (tags[w] != key_hash)
        continue;
      PipelineMemo &m = ways[w];
      if (m.pipeline && KeyEqual(m.key, key) &&
          (m.kind != 1 || m.epoch == g_prebuild_epoch.load(std::memory_order_acquire))) {
        if (m.kind)
          banjo::renut_gpu::CountBoolSpec(banjo::renut_gpu::BoolSpecEvent::kGeneric);
        g_last_lookup_provisional = m.kind == 1;
        plume::RenderPipeline *hit = m.pipeline;
        if (w) {
          std::swap(ways[0], ways[1]);
          std::swap(tags[0], tags[1]);
        }
        return hit;
      }
    }
  }
  uint8_t kind = 0;
  uint64_t memo_epoch = 0;
  plume::RenderPipeline *result = GetPipelineSlow(key, inputs, kind, memo_epoch);
  g_last_lookup_provisional = kind == 1;
  if (memo_on && result) {
    ways = g_pipeline_memo[set];
    ways[1] = ways[0];
    tags[1] = tags[0];
    tags[0] = key_hash;
    ways[0].key = key;
    ways[0].pipeline = result;
    ways[0].kind = kind;
    ways[0].epoch = memo_epoch;
  }
  return result;
}

static plume::RenderPipeline *GetPipelineSlow(const PipelineKey &key, const PipelineInputs &inputs, uint8_t &kind,
                                              uint64_t &memo_epoch) {
  const uint64_t hash = HashKey(key);
  auto &bucket = g_pipelines[hash];
  for (auto &cached : bucket) {
    if (KeyEqual(cached.key, key)) {
      if (cached.pipeline) {
        g_last_key = key;
        g_last_pipeline = cached.pipeline.get();
      }
      return cached.pipeline.get();
    }
  }
  if (Specialised(key)) {
    const uint64_t epoch = g_prebuild_epoch.load(std::memory_order_acquire);
    if (auto pend = g_spec_pending.find(hash); pend != g_spec_pending.end() && pend->second.epoch == epoch &&
                                               pend->second.generic &&
                                               std::memcmp(&pend->second.key, &key, sizeof(key)) == 0) {
      banjo::renut_gpu::CountBoolSpec(banjo::renut_gpu::BoolSpecEvent::kGeneric);
      kind = 1;
      memo_epoch = epoch;
      return pend->second.generic;
    }
    std::unique_ptr<plume::RenderPipeline> ready;
    const SpecState state = g_spec_failed.contains(hash) ? SpecState::Failed
                                                         : SpecialisedPipeline(key, hash, *inputs.layout, ready);
    if (state != SpecState::Pending)
      g_spec_pending.erase(hash);
    if (state == SpecState::Ready && ready) {
      g_list.Append(key, hash, *inputs.layout);
      bucket.push_back({key, std::move(ready)});
      g_last_key = key;
      g_last_pipeline = bucket.back().pipeline.get();
      banjo::renut_gpu::CountBoolSpec(banjo::renut_gpu::BoolSpecEvent::kBuilt);
      return g_last_pipeline;
    }
    if (state == SpecState::Failed)
      g_spec_failed.insert(hash);
    static const bool hi_fallback = REXCVAR_GET(renut_fetch_spec_hi_fallback);
    if (hi_fallback) {
      PipelineKey four = key;
      std::memset(four.fetch_types_hi, 0, sizeof(four.fetch_types_hi));
      if (std::memcmp(&four, &key, sizeof(key)) != 0) {
        if (plume::RenderPipeline *built = BuiltPipelineNoQueue(four, HashKey(four))) {
          banjo::renut_gpu::CountBoolSpec(banjo::renut_gpu::BoolSpecEvent::kGeneric);
          const uint64_t n = ++g_fetch_hi_fallback_draws;
          if ((n & (n - 1)) == 0 || (n & 0xFFFFu) == 0)
            RGPU_INFO("[renut] renut_fetch_spec_hi_fallback: {} lookups took the four-slot pipeline while their "
                      "nine-slot one builds (or failed)", n);
          if (state == SpecState::Pending) {
            SpecPending &p = g_spec_pending[hash];
            p.key = key;
            p.epoch = epoch;
            p.generic = built;
            kind = 1;
            memo_epoch = epoch;
          } else {
            kind = 2;
          }
          return built;
        }
      }
    }
    banjo::renut_gpu::CountBoolSpec(banjo::renut_gpu::BoolSpecEvent::kGeneric);
    PipelineKey generic = key;
    std::memset(generic.bool_mask, 0, sizeof(generic.bool_mask));
    std::memset(generic.bool_values, 0, sizeof(generic.bool_values));
    generic.alpha_func = 0;
    std::memset(generic.fetch_types, 0, sizeof(generic.fetch_types));
    std::memset(generic.fetch_types_hi, 0, sizeof(generic.fetch_types_hi));
    generic.tess_kind = 0;
    generic.fetch_pad = 0;
    std::memset(generic.sasrt_words, 0, sizeof(generic.sasrt_words));
    if (const uint32_t kept7 = AsuraGenericKeptWord7())
      generic.sasrt_words[7] = key.sasrt_words[7] & kept7;
    std::memset(generic.bound_fetch_words, 0, sizeof(generic.bound_fetch_words));
    plume::RenderPipeline *pipeline = GetPipelineLocked(generic, inputs);
    if (state == SpecState::Pending) {
      SpecPending &p = g_spec_pending[hash];
      p.key = key;
      p.epoch = epoch;
      p.generic = pipeline;
      kind = 1;
      memo_epoch = epoch;
    } else {
      kind = 2;
    }
    return pipeline;
  }
  std::unique_ptr<plume::RenderPipeline> pipeline;
  bool claimed = false;
  if (!TakePrebuilt(key, hash, pipeline, claimed)) {
    pipeline = Build(key, inputs);
    if (pipeline && !claimed)
      g_list.Append(key, hash, *inputs.layout);
  }
  if (!pipeline) {
    static uint32_t logged = 0;
    if (!ReportDeviceLost(State().device.get()) && logged++ < 32) {
      const auto *vs = static_cast<const ShaderCacheEntry *>(key.vertex_shader);
      const auto *ps = static_cast<const ShaderCacheEntry *>(key.pixel_shader);
      RGPU_ERROR("Pipeline creation failed (key {:016X}): VS {:016X} (spec constants {:X}), "
                 "PS {:016X} (spec constants {:X}), {} targets [{} {} {} {}], depth format {}, "
                 "{} samples, {} input elements, topology {}",
                 hash, vs ? vs->hash : 0, vs ? vs->specConstantsMask : 0, ps ? ps->hash : 0,
                 ps ? ps->specConstantsMask : 0, key.color_count, u32(key.color_formats[0]),
                 u32(key.color_formats[1]), u32(key.color_formats[2]), u32(key.color_formats[3]),
                 u32(key.depth_format), key.samples, inputs.layout->input_elements.size(),
                 u32(key.topology));
    }
  }
  bucket.push_back({key, std::move(pipeline)});
  plume::RenderPipeline *result = bucket.back().pipeline.get();
  if (result) {
    g_last_key = key;
    g_last_pipeline = result;
  }
  return result;
}

void StartPipelinePrebuild() {
  std::vector<std::unique_ptr<Job>> jobs = LoadList();
  if (jobs.empty())
    return;
  std::lock_guard lock(g_prebuild.mutex);
  g_prebuild.jobs = std::move(jobs);
  for (const auto &job : g_prebuild.jobs) {
    g_prebuild.by_hash[job->hash].push_back(job.get());
    QueueOrWait(*job);
  }
  StartWorkersLocked();
}

void StopPipelinePrebuild() {
  std::unique_lock lock(g_prebuild.mutex);
  g_prebuild.stop = true;
  g_prebuild.work.notify_all();
#if defined(PLUME_DEKO3D)
  plume::Deko3DHurryCompiles(true);
#endif
  g_prebuild.done.wait(lock, [] { return g_prebuild.workers == 0; });
#if defined(PLUME_DEKO3D)
  plume::Deko3DHurryCompiles(false);
#endif
}

void PipelineShaderLoaded(const ShaderCacheEntry *entry) {
  if (!entry)
    return;
  std::lock_guard lock(g_prebuild.mutex);
  if (!g_prebuild.loaded.insert(entry).second)
    return;
  auto it = g_prebuild.waiting.find(entry);
  if (it == g_prebuild.waiting.end())
    return;
  bool queued = false;
  for (Job *job : it->second) {
    if (--job->shaders_missing == 0 && job->stage == Job::Stage::Pending) {
      if (job->for_draw)
        g_prebuild.queue.push_front(job);
      else
        g_prebuild.queue.push_back(job);
      queued = true;
    }
  }
  g_prebuild.waiting.erase(it);
  if (queued)
    g_prebuild.work.notify_all();
}

std::atomic<uint64_t> g_prebuilt_released{0};
void ReleaseIdlePrebuiltPipelines() {
  static int64_t next_ms = 0;
  const uint32_t limit_s = banjo::renut_gpu::PrebuildReleaseSeconds();
  if (!limit_s)
    return;
  const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now().time_since_epoch())
                          .count();
  if (now < next_ms)
    return;
  const bool low = banjo::renut_gpu::MemoryLow();
  next_ms = now + (low ? 5000 : 20000);
#if defined(__SWITCH__)
  {
    const char *top = static_cast<const char *>(sbrk(0));
    const uint64_t room = (top && fake_heap_end > top) ? uint64_t(fake_heap_end - top) : 0;
    if (room >= (uint64_t(256) << 20) && !low)
      return;
  }
#else
  return;
#endif
  std::vector<std::unique_ptr<plume::RenderPipeline>> gone;
  {
    std::lock_guard lock(g_prebuild.mutex);
    for (const auto &job : g_prebuild.jobs) {
      if (job->stage != Job::Stage::Done || !job->pipeline || now - job->done_ms < int64_t(limit_s) * 1000)
        continue;
      gone.push_back(std::move(job->pipeline));
      job->stage = Job::Stage::Pending;
      job->released = true;
    }
  }
  g_prebuilt_released.fetch_add(gone.size(), std::memory_order_relaxed);
}

PipelineCounts PipelineCountsLocked() {
  PipelineCounts counts;
  counts.released = size_t(g_prebuilt_released.load(std::memory_order_relaxed));
  for (const auto &[hash, bucket] : g_pipelines) {
    for (const CachedPipeline &cached : bucket)
      counts.built += cached.pipeline ? 1 : 0;
  }
  std::lock_guard lock(g_prebuild.mutex);
  counts.listed = g_prebuild.jobs.size();
  for (const auto &job : g_prebuild.jobs) {
    counts.prebuilt_unused += job->pipeline ? 1 : 0;
    counts.waiting += job->stage == Job::Stage::Pending && job->shaders_missing ? 1 : 0;
  }
  return counts;
}

uint64_t SsasrRoundUrgentBuilds() { return g_round_urgent_builds.load(std::memory_order_relaxed); }

}
