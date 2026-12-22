#include "renut_engine/gpu/ssasr_host50.h"
#include <rex/latched_switch.h>
#include <cstring>

#include <rex/hook.h>

#include "renut_engine/gpu/banjo_renut_select.h"
#include <rex/types.h>

#include "renut_engine/gpu/d3d/d3d_native.h"
#include "renut_engine/gpu/guest/guest_memory.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/render/surfaces.h"
#include "renut_engine/gpu/backend/queued.h"
#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/banjo_renut_record.h"
#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/guest/command_buffers.h"
#include <atomic>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <plume_render_interface.h>
#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>
#endif
#include <algorithm>
#include <bit>
#include <chrono>

#include <rex/cvar.h>
#include "renut_engine/gpu/occlusion_count_rule.h"

REXCVAR_DEFINE_INT32(katamari_diag_viewport_log_s, 0, "Katamari/Debug",
                     "Diagnostic: this many seconds after the first SetViewport, log the next "
                     "katamari_diag_viewport_log_count SetViewport / SetScissorRect calls with their arguments and the "
                     "device's viewport and window scissor after each ([vplog]; 0 = off)");
REXCVAR_DEFINE_INT32(katamari_diag_viewport_log_count, 400, "Katamari/Debug",
                     "Diagnostic: how many calls katamari_diag_viewport_log_s logs");
REXCVAR_DEFINE_BOOL(dmc_end_vertices_flush, true, "Banjo/Enhancements",
                    "dmc_devil-nx: the end of a Begin*Vertices draw (EndIndexedVertices, or XDK 21119's called "
                    "EndVertices, where a port binds the same body) queues the device's deferred draw at once, with "
                    "its vertices and indices as the game has written them, as an ordinary draw is queued at its call "
                    "(on the 360 the inline data is complete in the ring at End). Exact: the device's next hook "
                    "copied the same bytes. "
                    "Inert until a port binds the hook. false: the ring pointer restored only, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

using namespace renut::gpu;

namespace {

bool ViewportLogOn(bool wanted = true) {
  static const int32_t at = REXCVAR_GET(katamari_diag_viewport_log_s);
  if (at <= 0) [[likely]]
    return false;
  static const auto start = std::chrono::steady_clock::now();
  static int32_t left = REXCVAR_GET(katamari_diag_viewport_log_count);
  const auto since = std::chrono::steady_clock::now() - start;
  if (!wanted || left <= 0 || since < std::chrono::seconds(at) || since > std::chrono::seconds(at + 15))
    return false;
  --left;
  return true;
}

void ViewportLogAfter(const char *what, u32 device) {
  const native::Device d = native::DeviceAt(device);
  if (!d)
    return;
  const auto f = [&](u32 o) { return std::bit_cast<float>(d.W(o)); };
  const u32 tl = d.W(native::off::WindowScissorTL), br = d.W(native::off::WindowScissorBR);
  RGPU_INFO("[vplog]   after {}: viewport {} {} {} {} | scissor rect {} {} {} {} test {} | window {},{} - {},{} | "
            "vport x {} + {} y {} + {}",
            what, f(0x3160), f(0x3164), f(0x3168), f(0x316C), i32(d.W(0x317C)), i32(d.W(0x3180)), i32(d.W(0x3184)),
            i32(d.W(0x3188)), d.W(0x2E48), tl & 0x7FFF, (tl >> 16) & 0x7FFF, br & 0x7FFF, (br >> 16) & 0x7FFF,
            f(0x2908), f(0x290C), f(0x2910), f(0x2914));
}

template <u32 State>
void SetRenderStateHook(u32 device, u32 value) {
  const native::SetterHot &h = native::g_setter_hot;
  if (h.on ? h.fixed_states : ::ssasr::host50::On(11)) {
    native::SetRenderStateFixed<State>(native::DeviceAt(device), value);
    return;
  }
  native::SetRenderState(native::DeviceAt(device), State, value);
}

template <u32 State>
void SetSamplerStateHook(u32 device, u32 sampler, u32 value) {
  const native::SetterHot &h = native::g_setter_hot;
  if (h.on ? h.fixed_samplers : ::ssasr::host50::On(10)) {
    native::SetSamplerStateFixed<State>(native::DeviceAt(device), sampler, value);
    return;
  }
  native::SetSamplerState(native::DeviceAt(device), sampler, State, value);
}

template <u32 State>
u32 GetRenderStateHook(u32 device) {
  return native::GetRenderState(native::DeviceAt(device), State);
}

template <u32 State>
u32 GetSamplerStateHook(u32 device, u32 sampler) {
  return native::GetSamplerState(native::DeviceAt(device), sampler, State);
}

u32 AddRefResource(u32 resource) {
  return native::AddRefResource(resource);
}

u32 D3DDevice_GetRenderTarget_hook(u32 device, u32 index) {
  const native::Device d = native::DeviceAt(device);
  const u32 surface = d && index < 4 ? d.W(native::off::RenderTargets + index * 4) : 0;
  if (surface)
    AddRefResource(surface);
  return surface;
}

u32 D3DDevice_GetDepthStencilSurface_hook(u32 device) {
  const native::Device d = native::DeviceAt(device);
  const u32 surface = d ? d.W(native::off::DepthStencil) : 0;
  if (surface)
    AddRefResource(surface);
  return surface;
}

u32 D3DDevice_GetStreamSource_hook(u32 device, u32 stream, mapped_u32 offset, mapped_u32 stride) {
  const native::Device d = native::DeviceAt(device);
  if (!d || stream >= 16)
    return 0;
  const u32 buffer = d.W(native::off::StreamSources + stream * 4);
  u32 bytes = 0;
  if (buffer) {
    const u32 fetch = d.W(native::off::TextureFetch + (95 - stream) * 8);
    bytes = fetch - native::GpuAddress(GuestPtr<const be_u32>(buffer)[6]);
    AddRefResource(buffer);
  }
  if (offset)
    *offset = bytes;
  if (stride)
    *stride = u32(d.B(native::off::StreamStrides + stream)) << 2;
  return buffer;
}

void D3DDevice_GetViewport_hook(u32 device, mapped_u32 viewport) {
  const native::Device d = native::DeviceAt(device);
  if (!d || !viewport)
    return;
  for (u32 i = 0; i < 4; ++i)
    viewport[i] = u32(native::TruncateToI64(d.F(d3d::kDeviceOffsetViewport + i * 4)));
  viewport[4] = d.W(d3d::kDeviceOffsetViewport + 16);
  viewport[5] = d.W(d3d::kDeviceOffsetViewport + 20);
}

void D3DDevice_SetClipPlane_hook(u32 device, u32 index, mapped_u32 plane) {
  native::Device d = native::DeviceAt(device);
  if (!d || !plane || index >= 6)
    return;
  for (u32 i = 0; i < 4; ++i)
    d.SetW(0x2820 + index * 16 + i * 4, plane[i]);
  d.Dirty(4, u64(1) << (54 - index));
}

void D3DDevice_SetVertexFetchConstant_hook(u32 device, u32 reg, u32 vertex_buffer, u32 offset) {
  native::Device d = native::DeviceAt(device);
  const auto *vb = vertex_buffer ? GuestPtr<const be_u32>(vertex_buffer) : nullptr;
  if (!d || !vb || reg > 0x5F)
    return;
  const u32 slot = (0x5F - reg) / 3;
  const u32 part = (0x5F - reg) - slot * 3;
  const u32 constant = native::off::TextureFetch + slot * 24;
  const u32 type = d.W(constant) & 3;
  if (type == 0 || type == 2)
    std::memset(d.bytes + constant, 0, 24);
  d.TouchRange(constant, 24);
  d.SetW(constant, native::Insert(d.W(constant), 1, 0, 2));
  d.Dirty(3, u64(1) << (31 - slot));
  d.SetW(constant + part * 8, native::GpuAddress(u32(vb[6]) + offset));
  d.SetW(constant + part * 8 + 4, native::Insert(u32(vb[7]) - offset, 1, 28, 2));
}

void SetShaderConstantsB(u32 device, u32 base, u32 start, mapped_u32 data, u32 count) {
  native::Device d = native::DeviceAt(device);
  if (!d || !data)
    return;
  for (u32 i = 0; i < count;) {
    const u32 first = start & 31;
    const u32 n = std::min<u32>(32 - first, count - i);
    u32 mask = 0, bits = 0;
    for (u32 k = 0; k < n; ++k) {
      mask |= 1u << (first + k);
      bits |= (u32(data[i + k]) & 1) << (first + k);
    }
    const u32 word = base + (start >> 5) * 4;
    d.SetW(word, (d.W(word) & ~mask) | bits);
    i += n;
    start += n;
  }
  d.Dirty(4, u64(1) << 56);
}

void SetShaderConstantsI(u32 device, u32 base, u32 start, mapped_u32 data, u32 count) {
  native::Device d = native::DeviceAt(device);
  if (!d || !data)
    return;
  for (u32 i = 0; i < count; ++i) {
    const u32 x = u32(data[i * 4]) & 0xFF, y = u32(data[i * 4 + 1]) & 0xFF;
    const u32 z = u32(data[i * 4 + 2]) & 0xFF;
    d.SetW(base + (start + i) * 4, (z << 16) | (y << 8) | x);
  }
  d.Dirty(4, u64(1) << 56);
}

void D3DDevice_SetVertexShaderConstantB_hook(u32 device, u32 start, mapped_u32 data, u32 count) {
  SetShaderConstantsB(device, 0x2780, start, data, count);
}
void D3DDevice_SetPixelShaderConstantB_hook(u32 device, u32 start, mapped_u32 data, u32 count) {
  SetShaderConstantsB(device, 0x2790, start, data, count);
}
void D3DDevice_SetVertexShaderConstantI_hook(u32 device, u32 start, mapped_u32 data, u32 count) {
  SetShaderConstantsI(device, 0x27A0, start, data, count);
}
void D3DDevice_SetPixelShaderConstantI_hook(u32 device, u32 start, mapped_u32 data, u32 count) {
  SetShaderConstantsI(device, 0x27E0, start, data, count);
}

void D3DDevice_EndIndexedVertices_hook(u32 device) {
  native::Device d = native::DeviceAt(device);
  if (d)
    d.SetW(native::off::Ring, d.W(d3d::kDeviceOffsetVerticesRingEnd));
  static std::atomic<int8_t> flush_latch{0};
  const bool flush = ::rex::LatchedFlag(flush_latch, [&] { return bool(REXCVAR_GET(dmc_end_vertices_flush)); });
  if (flush && d)
    FlushDeferredVertices(device);
}

void D3DDevice_SetTexture_hook(u32 device, u32 sampler, u32 texture) {
  namespace h50 = ::ssasr::host50;
  if (h50::CensusOn()) [[unlikely]] {
    const native::Device d = native::DeviceAt(device);
    const uint64_t before = d ? native::g_touch[d.slot].chunks : 0;
    if (d)
      native::g_touch[d.slot].chunks = 0;
    const uint64_t t0 = h50::Ticks();
    native::SetTexture(d, sampler, texture);
    h50::Add(h50::kTextureTicks, h50::Ticks() - t0);
    h50::Add(h50::kTextureCalls);
    if (d) {
      if (!native::g_touch[d.slot].chunks)
        h50::Add(h50::kTextureSame);
      native::g_touch[d.slot].chunks |= before;
    }
    return;
  }
  native::SetTexture(native::DeviceAt(device), sampler, texture);
}

void D3DDevice_SetStreamSource_hook(u32 device, u32 stream, u32 vertex_buffer, u32 offset,
                                    u32 stride) {
  namespace h50 = ::ssasr::host50;
  if (h50::CensusOn()) [[unlikely]] {
    const native::Device d = native::DeviceAt(device);
    const uint64_t before = d ? native::g_touch[d.slot].chunks : 0;
    if (d)
      native::g_touch[d.slot].chunks = 0;
    const uint64_t t0 = h50::Ticks();
    native::SetStreamSource(d, stream, vertex_buffer, offset, stride);
    h50::Add(h50::kStreamTicks, h50::Ticks() - t0);
    h50::Add(h50::kStreamCalls);
    if (d) {
      if (!native::g_touch[d.slot].chunks)
        h50::Add(h50::kStreamSame);
      native::g_touch[d.slot].chunks |= before;
    }
    return;
  }
  native::SetStreamSource(native::DeviceAt(device), stream, vertex_buffer, offset, stride);
}

void D3DDevice_SetIndices_hook(u32 device, u32 index_buffer) {
  native::SetIndices(native::DeviceAt(device), index_buffer);
}

void D3DDevice_SetVertexDeclaration_hook(u32 device, u32 declaration) {
  native::SetVertexDeclaration(native::DeviceAt(device), declaration);
}

void D3DDevice_SetViewport_hook(u32 device, u32 viewport) {
  static std::atomic<int8_t> vplog_latch{0};
  const bool vplog = ::rex::LatchedFlag(vplog_latch, [&] { return bool(REXCVAR_GET(katamari_diag_viewport_log_s) > 0); });
  const auto *v = vplog ? GuestPtr<const be_u32>(viewport) : nullptr;
  if (v && ViewportLogOn(u32(v[2]) <= 300 || u32(v[3]) <= 300)) [[unlikely]] {
      RGPU_INFO("[vplog] SetViewport(struct {:08X}): {} {} {} {} z {} {}", viewport, u32(v[0]), u32(v[1]), u32(v[2]),
                u32(v[3]), std::bit_cast<float>(u32(v[4])), std::bit_cast<float>(u32(v[5])));
    native::SetViewport(native::DeviceAt(device), viewport);
    ViewportLogAfter("SetViewport", device);
    return;
  }
  native::SetViewport(native::DeviceAt(device), viewport);
}

void D3D_SetViewport_hook(u32 device, float x, float y, float width, float height, float min_z,
                          float max_z) {
  static std::atomic<int8_t> vplog_latch{0};
  const bool vplog = ::rex::LatchedFlag(vplog_latch, [&] { return bool(REXCVAR_GET(katamari_diag_viewport_log_s) > 0); });
  if (vplog && ViewportLogOn(width <= 300.0f || height <= 300.0f)) [[unlikely]] {
    RGPU_INFO("[vplog] D3D::SetViewport(floats): {} {} {} {} z {} {}", x, y, width, height, min_z, max_z);
    native::SetViewport(native::DeviceAt(device), x, y, width, height, min_z, max_z);
    ViewportLogAfter("D3D::SetViewport", device);
    return;
  }
  native::SetViewport(native::DeviceAt(device), x, y, width, height, min_z, max_z);
}

void D3DDevice_SetScissorRect_hook(u32 device, mapped_u32 rect) {
  if (!rect)
    return;
  static std::atomic<int8_t> vplog_latch{0};
  const bool vplog = ::rex::LatchedFlag(vplog_latch, [&] { return bool(REXCVAR_GET(katamari_diag_viewport_log_s) > 0); });
  const bool log = vplog && ViewportLogOn(!(u32(rect[0]) == 0 && u32(rect[1]) == 0 &&
                                            ((u32(rect[2]) == 65535 && u32(rect[3]) == 65535) ||
                                             (u32(rect[2]) == 1280 && u32(rect[3]) == 720))));
  if (log) [[unlikely]]
    RGPU_INFO("[vplog] SetScissorRect: {} {} {} {}", i32(u32(rect[0])), i32(u32(rect[1])), i32(u32(rect[2])),
              i32(u32(rect[3])));
  native::SetScissorRect(native::DeviceAt(device), i32(u32(rect[0])), i32(u32(rect[1])),
                         i32(u32(rect[2])), i32(u32(rect[3])));
  if (log) [[unlikely]]
    ViewportLogAfter("SetScissorRect", device);
}

void D3D_SetSurfaceClip_hook(u32 , u32, u32, u32, u32) {}

void D3DDevice_SetRenderTarget_hook(u32 device, u32 index, u32 surface) {
  NoteSurfaceHeader(surface);
  native::SetRenderTarget(native::DeviceAt(device), index, surface);
}

void D3DDevice_SetDepthStencilSurface_hook(u32 device, u32 surface) {
  NoteSurfaceHeader(surface);
  native::SetDepthStencilSurface(native::DeviceAt(device), surface);
}

void D3D_SetSurfaceInfo_hook(u32 device, u32 surface) {
  native::SetSurfaceInfo(native::DeviceAt(device), surface);
}

void D3DDevice_SetPredication_hook(u32 device, u32 mask) {
  native::SetPredication(native::DeviceAt(device), mask);
}

void D3DDevice_SetCommandBufferPredication_hook(u32 device, u32 tile_predication,
                                                u32 run_predication) {
  native::SetCommandBufferPredication(native::DeviceAt(device), tile_predication,
                                      run_predication);
}

void D3DDevice_SetShaderGPRAllocation_hook(u32 device, u32 flags, u32 vertex_count,
                                           u32 pixel_count) {
  native::SetShaderGPRAllocation(native::DeviceAt(device), flags, vertex_count, pixel_count);
}

void D3D_CleanupGprAllocationSetup_hook(u32 device) {
  native::CleanupGprAllocationSetup(native::DeviceAt(device));
}

void D3DDevice_SetScreenExtentQueryMode_hook(u32 device, u32 mode) {
  native::SetScreenExtentQueryMode(native::DeviceAt(device), mode);
}

void D3DDevice_UnsetAll_hook(u32 device) {
  native::UnsetAll(native::DeviceAt(device));
}

void D3D_ResetAllState_hook(u32 device, u32 ) {
  native::ResetAllState(native::DeviceAt(device));
}

void D3D_InvalidateConstants_hook(u32 device) {
  native::InvalidateConstants(native::DeviceAt(device));
}

void D3DDevice_BlockUntilIdle_hook(u32 device) {
  native::InvalidateConstantsAndWait(native::DeviceAt(device));
}

}

namespace renut::gpu::native {
namespace {
constexpr u32 kQueryFakeSamples = 1000;
u32 QueryBe(const u8 *p) { return u32(p[0]) << 24 | u32(p[1]) << 16 | u32(p[2]) << 8 | u32(p[3]); }
void QueryLe(u8 *p, u32 v) {
  p[0] = u8(v);
  p[1] = u8(v >> 8);
  p[2] = u8(v >> 16);
  p[3] = u8(v >> 24);
}
}

u32 QueryBlockPhysical(u32 p) { return (p & 0x1FFFFFFFu) + ((((p >> 20) + 0x200u) & 0x1000u)); }

REXCVAR_DEFINE_BOOL(renut_occlusion_real, false, "Banjo/Renut",
                    "deko3d, with blur_renut_occlusion_queries and a port's D3DQuery_Issue and GetData hooks: occlusion "
                    "queries answered with the GPU's real count of samples passed when it is in by the time the game "
                    "asks (visible until then): primitives behind walls culled as on the 360 (Gears-NX: 23 -> 26-27 "
                    "fps). false: every query reads 1000 samples passed, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {
constexpr u32 kOcclusionPairs = 4096;
constexpr u32 kExcludePairs = 64, kExclusionsPerPair = 4;
std::unique_ptr<plume::RenderQueryPool> g_occlusion_pool;
std::atomic<const volatile uint64_t *> g_occlusion_words{nullptr};
std::atomic<bool> g_occlusion_pool_asked{false};
std::mutex g_occlusion_mutex;
struct OcclusionPair {
  u32 pair = 0;
  bool ended = false;
  u32 older[3] = {};
  u32 older_count = 0;
  uint64_t begun_ns = 0;
};
std::unordered_map<u32, OcclusionPair> g_occlusion_queries;
u32 g_occlusion_next = 0;
std::atomic<uint64_t> g_occlusion_counts[4];
std::atomic<float> g_occlusion_ratio[kOcclusionPairs];
struct OcclusionExclusions {
  u32 slot[kExclusionsPerPair] = {};
  u32 count = 0;
};
OcclusionExclusions g_occlusion_excl[kOcclusionPairs];
u32 g_occlusion_open_pair = UINT32_MAX;
u32 g_occlusion_excl_next = 0;
int32_t g_occlusion_excl_pending = -1;
}
bool g_occlusion_query_open = false;
float g_occlusion_draw_ratio = 0.0f;

bool RealOcclusionOn() {
#if defined(PLUME_DEKO3D)
  static const bool on = REXCVAR_GET(renut_occlusion_real) && IsDeko3D() && banjo::renut_gpu::OcclusionQueriesOn();
  return on;
#else
  return false;
#endif
}

namespace {
void OcclusionReportLocked(u32 index) {
#if defined(PLUME_DEKO3D)
  VideoState &s = State();
  if (s.command_list && g_occlusion_pool)
    banjo::renut_gpu::record::ReportCounter(s.command_list, g_occlusion_pool.get(), index, 2);
#else
  (void)index;
#endif
}
}

void NoteOcclusionIssue(u32 query, u32 flags) {
  if (!RealOcclusionOn())
    return;
  const u8 *q = GuestPtr<u8>(query);
  if (!q || QueryBe(q + 4) != 9 || !(flags & 3))
    return;
  const u32 device_va = QueryBe(q);
  if (IsRecordingCommandBuffer(device_va))
    return;
  const volatile uint64_t *words = g_occlusion_words.load(std::memory_order_acquire);
  if (!words) {
    if (!g_occlusion_pool_asked.exchange(true)) {
      render_thread::Queue([] {
        VideoState &s = State();
        g_occlusion_pool = s.device ? s.device->createQueryPool((kOcclusionPairs + kExcludePairs) * 2) : nullptr;
#if defined(PLUME_DEKO3D)
        if (g_occlusion_pool)
          g_occlusion_words.store(plume::Deko3DQueryPoolWords(g_occlusion_pool.get()), std::memory_order_release);
#endif
        RGPU_INFO("[renut] occlusion queries: a ring of {} report pairs {} (renut_occlusion_real)", kOcclusionPairs,
                  g_occlusion_pool ? "made" : "NOT made");
      });
    }
    return;
  }
  FlushDeferredVertices(device_va);
  u32 index;
  {
    std::lock_guard lock(g_occlusion_mutex);
    if (flags & 2) {
      const u32 pair = g_occlusion_next++ % kOcclusionPairs;
      auto *w = const_cast<uint64_t *>(words) + size_t(pair) * 4;
      w[0] = w[1] = w[2] = w[3] = 0;
      OcclusionPair next{pair, false};
      next.begun_ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   std::chrono::steady_clock::now().time_since_epoch()).count());
      if (const auto it = g_occlusion_queries.find(query); it != g_occlusion_queries.end()) {
        const OcclusionPair &was = it->second;
        if (was.ended)
          next.older[next.older_count++] = was.pair;
        for (u32 i = 0; i < was.older_count && next.older_count < 3; ++i)
          next.older[next.older_count++] = was.older[i];
      }
      g_occlusion_queries[query] = next;
      g_occlusion_excl[pair].count = 0;
      index = pair * 2;
    } else {
      const auto it = g_occlusion_queries.find(query);
      if (it == g_occlusion_queries.end() || it->second.ended)
        return;
      it->second.ended = true;
      index = it->second.pair * 2 + 1;
    }
  }
  const bool begin = (flags & 2) != 0;
  render_thread::Queue([index, begin] {
    OcclusionReportLocked(index);
    if (begin)
      g_occlusion_draw_ratio = 0.0f;
    else
      g_occlusion_ratio[index / 2].store(g_occlusion_draw_ratio, std::memory_order_release);
    g_occlusion_query_open = begin;
    g_occlusion_open_pair = begin ? index / 2 : UINT32_MAX;
  });
}

bool PairOwnSamples(u32 pair, const volatile uint64_t *words, uint64_t &own) {
  own = 0;
  OcclusionExclusions excl;
  {
    std::lock_guard lock(g_occlusion_mutex);
    excl = g_occlusion_excl[pair % kOcclusionPairs];
  }
  for (u32 i = 0; i < excl.count && i < kExclusionsPerPair; ++i) {
    const volatile uint64_t *w = words + size_t(kOcclusionPairs + excl.slot[i] % kExcludePairs) * 4;
    if (!w[1] || !w[3])
      return false;
    own += OcclusionOwnSamples(w[0], w[2]);
  }
  return true;
}

void OcclusionExcludeBeginLocked() {
  g_occlusion_excl_pending = -1;
  if (!RealOcclusionOn() || !g_occlusion_query_open || g_occlusion_open_pair >= kOcclusionPairs)
    return;
  const volatile uint64_t *words = g_occlusion_words.load(std::memory_order_acquire);
  if (!words)
    return;
  const u32 e = g_occlusion_excl_next++ % kExcludePairs;
  auto *w = const_cast<uint64_t *>(words) + size_t(kOcclusionPairs + e) * 4;
  w[0] = w[1] = w[2] = w[3] = 0;
  OcclusionReportLocked((kOcclusionPairs + e) * 2);
  g_occlusion_excl_pending = int32_t(e);
}

void OcclusionExcludeEndLocked() {
  if (g_occlusion_excl_pending < 0)
    return;
  const u32 e = u32(g_occlusion_excl_pending);
  g_occlusion_excl_pending = -1;
  OcclusionReportLocked((kOcclusionPairs + e) * 2 + 1);
  if (g_occlusion_open_pair >= kOcclusionPairs)
    return;
  std::lock_guard lock(g_occlusion_mutex);
  OcclusionExclusions &x = g_occlusion_excl[g_occlusion_open_pair];
  if (x.count < kExclusionsPerPair) {
    x.slot[x.count++] = e;
  } else {
    static std::atomic<bool> told{false};
    if (!told.exchange(true))
      RGPU_INFO("[renut] occlusion queries: more than {} renderer draws in one query: the rest counted as the game's "
                "(renut_edram_stencil)", kExclusionsPerPair);
  }
}

int OcclusionLatest(u32 query, u32 &samples) {
  if (!RealOcclusionOn())
    return kOcclusionOff;
  const volatile uint64_t *words = g_occlusion_words.load(std::memory_order_acquire);
  if (!words)
    return kOcclusionNever;
  u32 pairs[4];
  u32 count = 0;
  bool known = false;
  uint64_t begun_ns = 0;
  {
    std::lock_guard lock(g_occlusion_mutex);
    const auto it = g_occlusion_queries.find(query);
    if (it != g_occlusion_queries.end()) {
      known = true;
      begun_ns = it->second.begun_ns;
      if (it->second.ended)
        pairs[count++] = it->second.pair;
      for (u32 i = 0; i < it->second.older_count; ++i)
        pairs[count++] = it->second.older[i];
    }
  }
  bool in = false;
  for (u32 i = 0; i < count && !in; ++i) {
    const volatile uint64_t *w = words + size_t(pairs[i]) * 4;
    if (!w[1] || !w[3])
      continue;
    const uint64_t a = w[0], b = w[2];
    if (b < a)
      continue;
    uint64_t own = 0;
    if (!PairOwnSamples(pairs[i], words, own))
      continue;
    float ratio = g_occlusion_ratio[pairs[i]].load(std::memory_order_acquire);
    if (!(ratio > 0.0f))
      ratio = 1.0f;
    samples = u32(std::min(double(OcclusionGameSamples(a, b, own)) / double(ratio) + 0.5, double(0xFFFFFFFFu)));
    g_occlusion_counts[samples ? 0 : 1].fetch_add(1, std::memory_order_relaxed);
    in = true;
  }
  int answer = kOcclusionIn;
  if (!in) {
    const uint64_t now_ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now().time_since_epoch()).count());
    answer = !known ? kOcclusionNever : now_ns - begun_ns < 1'000'000'000ull ? kOcclusionPending : kOcclusionStale;
    g_occlusion_counts[answer == kOcclusionPending ? 2 : 3].fetch_add(1, std::memory_order_relaxed);
  }
  static std::atomic<uint32_t> calls{0};
  const uint32_t n = calls.fetch_add(1, std::memory_order_relaxed) + 1;
  if (n <= 4 || n % 2000 == 0)
    RGPU_INFO("[renut] occlusion queries (renut_occlusion_real, OcclusionLatest), so far: {} with the GPU's count ({} "
              "of them 0 samples), {} not in yet, {} never issued or stale; this one {:08X}: {}",
              g_occlusion_counts[0].load() + g_occlusion_counts[1].load(), g_occlusion_counts[1].load(),
              g_occlusion_counts[2].load(), g_occlusion_counts[3].load(), query,
              in ? fmt::format("{} samples", samples)
                 : std::string(answer == kOcclusionPending ? "not in yet"
                               : answer == kOcclusionNever ? "never issued" : "stale"));
  return answer;
}

u32 OcclusionSamples(u32 query, u32 fallback) {
  if (!RealOcclusionOn())
    return fallback;
  const volatile uint64_t *words = g_occlusion_words.load(std::memory_order_acquire);
  u32 pair = 0;
  bool have = false;
  {
    std::lock_guard lock(g_occlusion_mutex);
    const auto it = g_occlusion_queries.find(query);
    if (it != g_occlusion_queries.end() && it->second.ended) {
      pair = it->second.pair;
      have = true;
    }
  }
  u32 samples = fallback;
  if (!have || !words) {
    g_occlusion_counts[3].fetch_add(1, std::memory_order_relaxed);
  } else {
    const volatile uint64_t *w = words + size_t(pair) * 4;
    uint64_t own = 0;
    if (w[1] && w[3] && PairOwnSamples(pair, words, own)) {
      const uint64_t a = w[0], b = w[2];
      samples = b >= a ? u32(std::min<uint64_t>(OcclusionGameSamples(a, b, own), 0xFFFFFFFFull)) : fallback;
      g_occlusion_counts[samples ? 0 : 1].fetch_add(1, std::memory_order_relaxed);
    } else {
      g_occlusion_counts[2].fetch_add(1, std::memory_order_relaxed);
    }
  }
  static std::atomic<uint32_t> calls{0};
  if ((calls.fetch_add(1, std::memory_order_relaxed) + 1) % 5000 == 0)
    RGPU_INFO("[renut] occlusion queries (renut_occlusion_real), so far: {} answered with the GPU's count ({} of them 0 "
              "samples: culled), {} not in yet (visible), {} without a pair (visible)",
              g_occlusion_counts[0].load() + g_occlusion_counts[1].load(), g_occlusion_counts[1].load(),
              g_occlusion_counts[2].load(), g_occlusion_counts[3].load());
  return samples;
}

bool AnswerOcclusionQuery(u32 query) {
  if (!banjo::renut_gpu::OcclusionQueriesOn())
    return false;
  u8 *q = GuestPtr<u8>(query);
  if (!q || QueryBe(q + 4) != 9 || !(q[20] & 0x40))
    return false;
  const u32 blocks = std::min<u32>(QueryBe(q + 148), 30);
  const bool real = RealOcclusionOn();
  u32 samples = real ? OcclusionSamples(query, kQueryFakeSamples) : kQueryFakeSamples;
  bool answered = false;
  for (u32 i = 0; i < blocks; ++i) {
    const u32 pointer = QueryBe(q + 28 + 4 * i);
    if (!pointer)
      continue;
    u8 *block = GuestPhysicalPtr<u8>(QueryBlockPhysical(pointer));
    std::memset(block, 0, 64);
    QueryLe(block + 0, samples);
    QueryLe(block + 16, samples);
    if (real)
      samples = 0;
    answered = true;
  }
  if (answered) {
    std::memset(q + 24, 0, 4);
    static uint32_t logged = 0;
    if (logged++ < 4)
      RGPU_INFO("[renut] occlusion query {:08X}: {} block(s) answered with {} samples passed, as the reference's GPU "
                "does (blur_renut_occlusion_queries)", query, blocks, kQueryFakeSamples);
  }
  return answered;
}
}

#define RENUT_D3DQUERY_GETDATA_HOOK(subroutine)                                                                   \
  REX_IMPORT(__imp__##subroutine, renut_query_get_data_original_##subroutine, u32(u32, u32, u32, u32));          \
  static u32 renut_query_get_data_##subroutine(u32 query, u32 data, u32 size, u32 flags) {                        \
    ::renut::gpu::native::AnswerOcclusionQuery(query);                                                            \
    return renut_query_get_data_original_##subroutine(query, data, size, flags);                                  \
  }                                                                                                               \
  BANJO_RENUT_HOOK(subroutine, renut_query_get_data_##subroutine)

#define RENUT_D3DQUERY_ISSUE_HOOK(subroutine)                                                                     \
  REX_IMPORT(__imp__##subroutine, renut_query_issue_original_##subroutine, void(u32, u32));                       \
  static void renut_query_issue_##subroutine(u32 query, u32 flags) {                                              \
    renut_query_issue_original_##subroutine(query, flags);                                                        \
    ::renut::gpu::native::NoteOcclusionIssue(query, flags);                                                       \
  }                                                                                                               \
  BANJO_RENUT_HOOK(subroutine, renut_query_issue_##subroutine)

REXCVAR_DEFINE_BOOL(renut_gpu_load_shader_constants, true, "Renut",
                    "A port's D3DDevice_GpuLoadShaderConstantF4Pointer (RENUT_GPU_LOAD_SHADER_CONSTANTS_HOOK) copies "
                    "the constants into the device as SetShaderConstantF does (nier-nx). false: the game's own "
                    "function, whose ring packet Renut does not read")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
namespace renut::gpu::native {
bool GpuLoadShaderConstantsOn() {
  static const bool on = REXCVAR_GET(renut_gpu_load_shader_constants);
  return on;
}
void GpuLoadShaderConstantF4Pointer(u32 device_va, u32 pixel, u32 start, u32 count, u32 buffer_va, u32 offset) {
  auto *device = GuestPtr<d3d::Device>(device_va);
  const auto *buffer = GuestPtr<const be_u32>(buffer_va);
  if (!device || !buffer || !count || start >= 256)
    return;
  count = std::min(count, 256u - start);
  const u32 data_va = u32(buffer[6]) + offset * 16;
  const auto *data = GuestPtr<const u8>(data_va);
  if (!data)
    return;
  auto *registers = pixel ? device->m_Constants.PixelShaderF : device->m_Constants.VertexShaderF;
  std::memcpy(registers[start], data, size_t(count) * 16);
  uint64_t mask = 0;
  for (u32 group = start >> 2; group <= (start + count - 1) >> 2; ++group)
    mask |= uint64_t(1) << (63 - group);
  device->m_Pending[pixel ? 1 : 0] = uint64_t(device->m_Pending[pixel ? 1 : 0]) | mask;
  static uint32_t logged = 0;
  if (logged++ < 4)
    RGPU_INFO("[renut] GpuLoadShaderConstantF4Pointer: {} constants {}-{} from {:08X} (renut_gpu_load_shader_constants)",
              pixel ? "pixel" : "vertex", start, start + count - 1, data_va);
}
}
#define RENUT_GPU_LOAD_SHADER_CONSTANTS_HOOK(subroutine)                                                           \
  REX_IMPORT(__imp__##subroutine, renut_gpu_load_constants_original_##subroutine,                                 \
             void(u32, u32, u32, u32, u32, u32));                                                                \
  static void renut_gpu_load_constants_##subroutine(u32 device, u32 pixel, u32 start, u32 count, u32 buffer,        \
                                                    u32 offset) {                                                   \
    if (::renut::gpu::native::GpuLoadShaderConstantsOn()) {                                                         \
      ::renut::gpu::native::GpuLoadShaderConstantF4Pointer(device, pixel, start, count, buffer, offset);            \
      return;                                                                                                       \
    }                                                                                                               \
    renut_gpu_load_constants_original_##subroutine(device, pixel, start, count, buffer, offset);                    \
  }                                                                                                                 \
  BANJO_RENUT_HOOK(subroutine, renut_gpu_load_constants_##subroutine)

BANJO_RENUT_HOOK(sub_821DBE10, SetRenderStateHook<10>);
BANJO_RENUT_HOOK(sub_821DBE80, SetRenderStateHook<11>);
BANJO_RENUT_HOOK(sub_821DBE50, SetRenderStateHook<12>);
BANJO_RENUT_HOOK(sub_821DB6F0, SetRenderStateHook<13>);
BANJO_RENUT_HOOK(sub_821DB6C0, SetRenderStateHook<14>);
BANJO_RENUT_HOOK(sub_821DB758, SetRenderStateHook<15>);
BANJO_RENUT_HOOK(sub_821DBAE8, SetRenderStateHook<16>);
BANJO_RENUT_HOOK(sub_821DBC18, SetRenderStateHook<17>);
BANJO_RENUT_HOOK(sub_821DB878, SetRenderStateHook<18>);
BANJO_RENUT_HOOK(sub_821DB908, SetRenderStateHook<19>);
BANJO_RENUT_HOOK(sub_821DB7E8, SetRenderStateHook<20>);
BANJO_RENUT_HOOK(sub_821DBA08, SetRenderStateHook<21>);
BANJO_RENUT_HOOK(sub_821DBA78, SetRenderStateHook<22>);
BANJO_RENUT_HOOK(sub_821DB998, SetRenderStateHook<23>);
BANJO_RENUT_HOOK(sub_821DB720, SetRenderStateHook<24>);
BANJO_RENUT_HOOK(sub_821DBB80, SetRenderStateHook<25>);
BANJO_RENUT_HOOK(sub_821DBBE8, SetRenderStateHook<26>);
BANJO_RENUT_HOOK(sub_821DBEB8, SetRenderStateHook<27>);
BANJO_RENUT_HOOK(sub_821DBEF8, SetRenderStateHook<28>);
BANJO_RENUT_HOOK(sub_821DBF60, SetRenderStateHook<29>);
BANJO_RENUT_HOOK(sub_821DBF98, SetRenderStateHook<30>);
BANJO_RENUT_HOOK(sub_821DBFD0, SetRenderStateHook<31>);
BANJO_RENUT_HOOK(sub_821DBF30, SetRenderStateHook<32>);
BANJO_RENUT_HOOK(sub_821DC0D0, SetRenderStateHook<33>);
BANJO_RENUT_HOOK(sub_821DC0F0, SetRenderStateHook<34>);
BANJO_RENUT_HOOK(sub_821DC110, SetRenderStateHook<35>);
BANJO_RENUT_HOOK(sub_821DC030, SetRenderStateHook<36>);
BANJO_RENUT_HOOK(sub_821DC068, SetRenderStateHook<37>);
BANJO_RENUT_HOOK(sub_821DC0A0, SetRenderStateHook<38>);
BANJO_RENUT_HOOK(sub_821DC000, SetRenderStateHook<39>);
BANJO_RENUT_HOOK(sub_821DC130, SetRenderStateHook<40>);
BANJO_RENUT_HOOK(sub_821DC150, SetRenderStateHook<41>);
BANJO_RENUT_HOOK(sub_821DC170, SetRenderStateHook<42>);
BANJO_RENUT_HOOK(sub_821DC190, SetRenderStateHook<43>);
BANJO_RENUT_HOOK(sub_821DC4C8, SetRenderStateHook<44>);
BANJO_RENUT_HOOK(sub_821DC528, SetRenderStateHook<45>);
BANJO_RENUT_HOOK(sub_821DC4B8, SetRenderStateHook<46>);
BANJO_RENUT_HOOK(sub_821DC580, SetRenderStateHook<47>);
BANJO_RENUT_HOOK(sub_821DC368, SetRenderStateHook<48>);
BANJO_RENUT_HOOK(sub_821DC398, SetRenderStateHook<49>);
BANJO_RENUT_HOOK(sub_821DC1E0, SetRenderStateHook<50>);
BANJO_RENUT_HOOK(sub_821DC1F8, SetRenderStateHook<51>);
BANJO_RENUT_HOOK(sub_821DC2C0, SetRenderStateHook<52>);
BANJO_RENUT_HOOK(sub_821DC3B8, SetRenderStateHook<53>);
BANJO_RENUT_HOOK(sub_821DC3F8, SetRenderStateHook<54>);
BANJO_RENUT_HOOK(sub_821DC438, SetRenderStateHook<55>);
BANJO_RENUT_HOOK(sub_821DC478, SetRenderStateHook<56>);
BANJO_RENUT_HOOK(sub_821DCCB8, SetRenderStateHook<57>);
BANJO_RENUT_HOOK(sub_821DCC48, SetRenderStateHook<58>);
BANJO_RENUT_HOOK(sub_821DCC80, SetRenderStateHook<59>);
BANJO_RENUT_HOOK(sub_821DC5D8, SetRenderStateHook<60>);
BANJO_RENUT_HOOK(sub_821DC5F8, SetRenderStateHook<61>);
BANJO_RENUT_HOOK(sub_821DC620, SetRenderStateHook<62>);
BANJO_RENUT_HOOK(sub_821DC648, SetRenderStateHook<63>);
BANJO_RENUT_HOOK(sub_821DC670, SetRenderStateHook<64>);
BANJO_RENUT_HOOK(sub_821DC698, SetRenderStateHook<65>);
BANJO_RENUT_HOOK(sub_821DC6C0, SetRenderStateHook<66>);
BANJO_RENUT_HOOK(sub_821DC6E8, SetRenderStateHook<67>);
BANJO_RENUT_HOOK(sub_821DC708, SetRenderStateHook<68>);
BANJO_RENUT_HOOK(sub_821DC728, SetRenderStateHook<69>);
BANJO_RENUT_HOOK(sub_821DC750, SetRenderStateHook<70>);
BANJO_RENUT_HOOK(sub_821DC778, SetRenderStateHook<71>);
BANJO_RENUT_HOOK(sub_821DC7A0, SetRenderStateHook<72>);
BANJO_RENUT_HOOK(sub_821DC7C8, SetRenderStateHook<73>);
BANJO_RENUT_HOOK(sub_821DC7F0, SetRenderStateHook<74>);
BANJO_RENUT_HOOK(sub_821DC818, SetRenderStateHook<75>);
BANJO_RENUT_HOOK(sub_821DC938, SetRenderStateHook<76>);
BANJO_RENUT_HOOK(sub_821DC988, SetRenderStateHook<77>);
BANJO_RENUT_HOOK(sub_821DCA38, SetRenderStateHook<78>);
BANJO_RENUT_HOOK(sub_821DCAE8, SetRenderStateHook<79>);
BANJO_RENUT_HOOK(sub_821DCB98, SetRenderStateHook<80>);
BANJO_RENUT_HOOK(sub_821DCCF0, SetRenderStateHook<81>);
BANJO_RENUT_HOOK(sub_821DCD28, SetRenderStateHook<82>);
BANJO_RENUT_HOOK(sub_821DCD58, SetRenderStateHook<83>);
BANJO_RENUT_HOOK(sub_821DCD80, SetRenderStateHook<84>);
BANJO_RENUT_HOOK(sub_821DCDB0, SetRenderStateHook<85>);
BANJO_RENUT_HOOK(sub_821DCDE8, SetRenderStateHook<86>);
BANJO_RENUT_HOOK(sub_821DCE18, SetRenderStateHook<87>);
BANJO_RENUT_HOOK(sub_821DCE48, SetRenderStateHook<88>);
BANJO_RENUT_HOOK(sub_821DCE70, SetRenderStateHook<89>);
BANJO_RENUT_HOOK(sub_821DCF38, SetRenderStateHook<90>);
BANJO_RENUT_HOOK(sub_821DCF68, SetRenderStateHook<91>);
BANJO_RENUT_HOOK(sub_821DCF98, SetRenderStateHook<92>);
BANJO_RENUT_HOOK(sub_821DCFC8, SetRenderStateHook<93>);
BANJO_RENUT_HOOK(sub_821DCFE8, SetRenderStateHook<94>);
BANJO_RENUT_HOOK(sub_821DCFF8, SetRenderStateHook<95>);
BANJO_RENUT_HOOK(sub_821DCEA0, SetRenderStateHook<96>);
BANJO_RENUT_HOOK(sub_821DCED0, SetRenderStateHook<97>);
BANJO_RENUT_HOOK(sub_821DBD38, SetRenderStateHook<98>);
BANJO_RENUT_HOOK(sub_821DBD70, SetRenderStateHook<99>);
BANJO_RENUT_HOOK(sub_821DBDE0, SetRenderStateHook<100>);

BANJO_RENUT_HOOK(sub_821DD758, SetSamplerStateHook<0>);
BANJO_RENUT_HOOK(sub_821DD7A8, SetSamplerStateHook<1>);
BANJO_RENUT_HOOK(sub_821DD7F8, SetSamplerStateHook<2>);
BANJO_RENUT_HOOK(sub_821DD6E8, SetSamplerStateHook<3>);
BANJO_RENUT_HOOK(sub_821DD1A8, SetSamplerStateHook<4>);
BANJO_RENUT_HOOK(sub_821DD018, SetSamplerStateHook<5>);
BANJO_RENUT_HOOK(sub_821DD338, SetSamplerStateHook<6>);
BANJO_RENUT_HOOK(sub_821DD548, SetSamplerStateHook<7>);
BANJO_RENUT_HOOK(sub_821DD5E8, SetSamplerStateHook<8>);
BANJO_RENUT_HOOK(sub_821DD428, SetSamplerStateHook<9>);
BANJO_RENUT_HOOK(sub_821DD2A0, SetSamplerStateHook<10>);
BANJO_RENUT_HOOK(sub_821DD110, SetSamplerStateHook<11>);
BANJO_RENUT_HOOK(sub_821DD390, SetSamplerStateHook<12>);
BANJO_RENUT_HOOK(sub_821DD668, SetSamplerStateHook<13>);
BANJO_RENUT_HOOK(sub_821DD848, SetSamplerStateHook<14>);
BANJO_RENUT_HOOK(sub_821DD4A0, SetSamplerStateHook<15>);
BANJO_RENUT_HOOK(sub_821DD8A0, SetSamplerStateHook<16>);
BANJO_RENUT_HOOK(sub_821DD8F8, SetSamplerStateHook<17>);
BANJO_RENUT_HOOK(sub_821DD950, SetSamplerStateHook<18>);
BANJO_RENUT_HOOK(sub_821DD9A8, SetSamplerStateHook<19>);

BANJO_RENUT_HOOK(sub_821E1BA8, D3DDevice_SetTexture_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_824A3D40, D3DDevice_SetTexture_hook);
BANJO_RENUT_HOOK(sub_821DDB88, D3DDevice_SetStreamSource_hook);
BANJO_RENUT_HOOK(sub_821DDCA8, D3DDevice_SetIndices_hook);
BANJO_RENUT_HOOK(sub_821DF2B0, D3DDevice_SetVertexDeclaration_hook);
BANJO_RENUT_HOOK(sub_821DDB08, D3DDevice_SetViewport_hook);
BANJO_RENUT_HOOK(sub_821DB458, D3D_SetViewport_hook);
BANJO_RENUT_HOOK(sub_821DDA08, D3DDevice_SetScissorRect_hook);
BANJO_RENUT_HOOK(sub_821DB178, D3D_SetSurfaceClip_hook);
BANJO_RENUT_HOOK(sub_821DDD40, D3DDevice_SetRenderTarget_hook);
BANJO_RENUT_HOOK(sub_821DE0A8, D3DDevice_SetDepthStencilSurface_hook);
BANJO_RENUT_HOOK(sub_821DB0E0, D3D_SetSurfaceInfo_hook);
BANJO_RENUT_HOOK(sub_821E4FA0, D3DDevice_SetPredication_hook);
BANJO_RENUT_UNHOOKED_HOOK_SHARED(sub_826411C0, D3DDevice_SetCommandBufferPredication_hook);
BANJO_RENUT_HOOK(sub_821DF440, D3DDevice_SetShaderGPRAllocation_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_824D3FE0, D3D_CleanupGprAllocationSetup_hook);
BANJO_RENUT_HOOK(sub_821E7A00, D3DDevice_SetScreenExtentQueryMode_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_824D0488, D3DDevice_UnsetAll_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_824DE3C0, D3D_ResetAllState_hook);
BANJO_RENUT_UNHOOKED_HOOK_SHARED(sub_82634B90, D3D_InvalidateConstants_hook);
BANJO_RENUT_HOOK(sub_821E6F88, D3DDevice_BlockUntilIdle_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_82636EC8, D3DDevice_SetRenderTarget_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_82636ED0, D3DDevice_GetRenderTarget_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_82636F10, D3DDevice_GetDepthStencilSurface_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_82636E40, D3DDevice_GetStreamSource_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_82244B18, D3DDevice_GetViewport_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_826370E8, D3DDevice_SetClipPlane_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_82637138, D3DDevice_SetVertexFetchConstant_hook);
BANJO_RENUT_HOOK(sub_821DEBB8, D3DDevice_SetVertexShaderConstantB_hook);
BANJO_RENUT_HOOK(sub_821DEC18, D3DDevice_SetPixelShaderConstantB_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_826374B0, D3DDevice_SetVertexShaderConstantI_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_82637500, D3DDevice_SetPixelShaderConstantI_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_8263ED90, D3DDevice_EndIndexedVertices_hook);

BANJO_RENUT_HOOK(sub_821DBE48, GetRenderStateHook<10>);
BANJO_RENUT_HOOK(sub_821DBEA8, GetRenderStateHook<11>);
BANJO_RENUT_HOOK(sub_821DBE70, GetRenderStateHook<12>);
BANJO_RENUT_HOOK(sub_821DB710, GetRenderStateHook<13>);
BANJO_RENUT_HOOK(sub_821DB6E0, GetRenderStateHook<14>);
BANJO_RENUT_HOOK(sub_821DB7D8, GetRenderStateHook<15>);
BANJO_RENUT_HOOK(sub_821DBB70, GetRenderStateHook<16>);
BANJO_RENUT_HOOK(sub_821DBCB8, GetRenderStateHook<17>);
BANJO_RENUT_HOOK(sub_821DB8F8, GetRenderStateHook<18>);
BANJO_RENUT_HOOK(sub_821DB988, GetRenderStateHook<19>);
BANJO_RENUT_HOOK(sub_821DB868, GetRenderStateHook<20>);
BANJO_RENUT_HOOK(sub_821DBA68, GetRenderStateHook<21>);
BANJO_RENUT_HOOK(sub_821DBAD8, GetRenderStateHook<22>);
BANJO_RENUT_HOOK(sub_821DB9F8, GetRenderStateHook<23>);
BANJO_RENUT_HOOK(sub_821DB748, GetRenderStateHook<24>);
BANJO_RENUT_HOOK(sub_821DBBB8, GetRenderStateHook<25>);
BANJO_RENUT_HOOK(sub_821DBC08, GetRenderStateHook<26>);
BANJO_RENUT_HOOK(sub_821DBEF0, GetRenderStateHook<27>);
BANJO_RENUT_HOOK(sub_821DBF20, GetRenderStateHook<28>);
BANJO_RENUT_HOOK(sub_821DBF88, GetRenderStateHook<29>);
BANJO_RENUT_HOOK(sub_821DBFC0, GetRenderStateHook<30>);
BANJO_RENUT_HOOK(sub_821DBFF0, GetRenderStateHook<31>);
BANJO_RENUT_HOOK(sub_821DBF50, GetRenderStateHook<32>);
BANJO_RENUT_HOOK(sub_821DC0E8, GetRenderStateHook<33>);
BANJO_RENUT_HOOK(sub_821DC108, GetRenderStateHook<34>);
BANJO_RENUT_HOOK(sub_821DC128, GetRenderStateHook<35>);
BANJO_RENUT_HOOK(sub_821DC058, GetRenderStateHook<36>);
BANJO_RENUT_HOOK(sub_821DC090, GetRenderStateHook<37>);
BANJO_RENUT_HOOK(sub_821DC0C0, GetRenderStateHook<38>);
BANJO_RENUT_HOOK(sub_821DC020, GetRenderStateHook<39>);
BANJO_RENUT_HOOK(sub_821DC148, GetRenderStateHook<40>);
BANJO_RENUT_HOOK(sub_821DC168, GetRenderStateHook<41>);
BANJO_RENUT_HOOK(sub_821DC188, GetRenderStateHook<42>);
BANJO_RENUT_HOOK(sub_821DC1D0, GetRenderStateHook<43>);
BANJO_RENUT_HOOK(sub_821DC518, GetRenderStateHook<44>);
BANJO_RENUT_HOOK(sub_821DC570, GetRenderStateHook<45>);
BANJO_RENUT_HOOK(sub_821DC4C0, GetRenderStateHook<46>);
BANJO_RENUT_HOOK(sub_821DC5C8, GetRenderStateHook<47>);
BANJO_RENUT_HOOK(sub_821DC388, GetRenderStateHook<48>);
BANJO_RENUT_HOOK(sub_821DC3B0, GetRenderStateHook<49>);
BANJO_RENUT_HOOK(sub_821DC1F0, GetRenderStateHook<50>);
BANJO_RENUT_HOOK(sub_821DC2A0, GetRenderStateHook<51>);
BANJO_RENUT_HOOK(sub_821DC358, GetRenderStateHook<52>);
BANJO_RENUT_HOOK(sub_821DC3F0, GetRenderStateHook<53>);
BANJO_RENUT_HOOK(sub_821DC430, GetRenderStateHook<54>);
BANJO_RENUT_HOOK(sub_821DC470, GetRenderStateHook<55>);
BANJO_RENUT_HOOK(sub_821DC4B0, GetRenderStateHook<56>);
BANJO_RENUT_HOOK(sub_821DCCE0, GetRenderStateHook<57>);
BANJO_RENUT_HOOK(sub_821DCC70, GetRenderStateHook<58>);
BANJO_RENUT_HOOK(sub_821DCCA8, GetRenderStateHook<59>);
BANJO_RENUT_HOOK(sub_821DC838, GetRenderStateHook<60>);
BANJO_RENUT_HOOK(sub_821DC848, GetRenderStateHook<61>);
BANJO_RENUT_HOOK(sub_821DC858, GetRenderStateHook<62>);
BANJO_RENUT_HOOK(sub_821DC868, GetRenderStateHook<63>);
BANJO_RENUT_HOOK(sub_821DC878, GetRenderStateHook<64>);
BANJO_RENUT_HOOK(sub_821DC888, GetRenderStateHook<65>);
BANJO_RENUT_HOOK(sub_821DC898, GetRenderStateHook<66>);
BANJO_RENUT_HOOK(sub_821DC8A8, GetRenderStateHook<67>);
BANJO_RENUT_HOOK(sub_821DC8B8, GetRenderStateHook<68>);
BANJO_RENUT_HOOK(sub_821DC8C8, GetRenderStateHook<69>);
BANJO_RENUT_HOOK(sub_821DC8D8, GetRenderStateHook<70>);
BANJO_RENUT_HOOK(sub_821DC8E8, GetRenderStateHook<71>);
BANJO_RENUT_HOOK(sub_821DC8F8, GetRenderStateHook<72>);
BANJO_RENUT_HOOK(sub_821DC908, GetRenderStateHook<73>);
BANJO_RENUT_HOOK(sub_821DC918, GetRenderStateHook<74>);
BANJO_RENUT_HOOK(sub_821DC928, GetRenderStateHook<75>);
BANJO_RENUT_HOOK(sub_821DC978, GetRenderStateHook<76>);
BANJO_RENUT_HOOK(sub_821DCA30, GetRenderStateHook<77>);
BANJO_RENUT_HOOK(sub_821DCAE0, GetRenderStateHook<78>);
BANJO_RENUT_HOOK(sub_821DCB90, GetRenderStateHook<79>);
BANJO_RENUT_HOOK(sub_821DCC40, GetRenderStateHook<80>);
BANJO_RENUT_HOOK(sub_821DCD18, GetRenderStateHook<81>);
BANJO_RENUT_HOOK(sub_821DCD48, GetRenderStateHook<82>);
BANJO_RENUT_HOOK(sub_821DCD78, GetRenderStateHook<83>);
BANJO_RENUT_HOOK(sub_821DCDA0, GetRenderStateHook<84>);
BANJO_RENUT_HOOK(sub_821DCDD0, GetRenderStateHook<85>);
BANJO_RENUT_HOOK(sub_821DCE10, GetRenderStateHook<86>);
BANJO_RENUT_HOOK(sub_821DCE40, GetRenderStateHook<87>);
BANJO_RENUT_HOOK(sub_821DCE68, GetRenderStateHook<88>);
BANJO_RENUT_HOOK(sub_821DCE98, GetRenderStateHook<89>);
BANJO_RENUT_HOOK(sub_821DCF58, GetRenderStateHook<90>);
BANJO_RENUT_HOOK(sub_821DCF88, GetRenderStateHook<91>);
BANJO_RENUT_HOOK(sub_821DCFB8, GetRenderStateHook<92>);
BANJO_RENUT_HOOK(sub_821DCFE0, GetRenderStateHook<93>);
BANJO_RENUT_HOOK(sub_821DCFF0, GetRenderStateHook<94>);
BANJO_RENUT_HOOK(sub_821DD008, GetRenderStateHook<95>);
BANJO_RENUT_HOOK(sub_821DCEC0, GetRenderStateHook<96>);
BANJO_RENUT_HOOK(sub_821DCF28, GetRenderStateHook<97>);
BANJO_RENUT_HOOK(sub_821DBD60, GetRenderStateHook<98>);
BANJO_RENUT_HOOK(sub_821DBDB0, GetRenderStateHook<99>);
BANJO_RENUT_HOOK(sub_821DBE00, GetRenderStateHook<100>);

BANJO_RENUT_HOOK(sub_821DD790, GetSamplerStateHook<0>);
BANJO_RENUT_HOOK(sub_821DD7E0, GetSamplerStateHook<1>);
BANJO_RENUT_HOOK(sub_821DD830, GetSamplerStateHook<2>);
BANJO_RENUT_HOOK(sub_821DD738, GetSamplerStateHook<3>);
BANJO_RENUT_HOOK(sub_821DD268, GetSamplerStateHook<4>);
BANJO_RENUT_HOOK(sub_821DD0D8, GetSamplerStateHook<5>);
BANJO_RENUT_HOOK(sub_821DD378, GetSamplerStateHook<6>);
BANJO_RENUT_HOOK(sub_821DD5A8, GetSamplerStateHook<7>);
BANJO_RENUT_HOOK(sub_821DD658, GetSamplerStateHook<8>);
BANJO_RENUT_HOOK(sub_821DD490, GetSamplerStateHook<9>);
BANJO_RENUT_HOOK(sub_821DD328, GetSamplerStateHook<10>);
BANJO_RENUT_HOOK(sub_821DD198, GetSamplerStateHook<11>);
BANJO_RENUT_HOOK(sub_821DD418, GetSamplerStateHook<12>);
BANJO_RENUT_HOOK(sub_821DD6D8, GetSamplerStateHook<13>);
BANJO_RENUT_HOOK(sub_821DD888, GetSamplerStateHook<14>);
BANJO_RENUT_HOOK(sub_821DD500, GetSamplerStateHook<15>);
BANJO_RENUT_HOOK(sub_821DD8E0, GetSamplerStateHook<16>);
BANJO_RENUT_HOOK(sub_821DD938, GetSamplerStateHook<17>);
BANJO_RENUT_HOOK(sub_821DD990, GetSamplerStateHook<18>);
BANJO_RENUT_HOOK(sub_821DD9F0, GetSamplerStateHook<19>);
