#include <rex/frame_latency.h>
#include "renut_engine/gpu/stage_census.h"
#include "renut_engine/gpu/host_batch.h"
#include "renut_engine/display_sync.h"
#include "renut_engine/gpu/render/pipeline.h"
#include "renut_engine/gpu/render/draw.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <rex/hook.h>
#include <rex/system/thread_state.h>

#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/banjo_renut_checks.h"
#include "renut_engine/gpu/banjo_renut_select.h"
#if defined(__SWITCH__)
#include "renut_engine/gpu/banjo_renut_deko3d.h"
#endif
#include <rex/kernel/xboxkrnl/video.h>
#include <rex/ppc.h>
#include <rex/system/xvideo.h>
#include <rex/types.h>

#include "renut_engine/perf/frame_stats.h"
#include "renut_engine/gpu/guest/callbacks.h"
#include "renut_engine/gpu/guest/command_buffers.h"
#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/d3d/d3d_native.h"
#include "renut_engine/gpu/render/draw.h"
#include "renut_engine/gpu/guest/guest_memory.h"
#include "renut_engine/gpu/guest/guest_records.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/backend/memory_report.h"
#include "renut_engine/gpu/backend/queued.h"
#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/render/surfaces.h"
#include "renut_engine/gpu/render/textures.h"
#include "renut_engine/gpu/backend/video.h"

#include <rex/cvar.h>

extern "C" uint32_t RexSetGuestThreadCoreLayout(int main_core, uint32_t others_mask, int others_preferred);
void renutFrameLimit();
void renutSetPresentationInterval(uint32_t interval);
extern std::atomic<uint64_t> g_banjo_game_frames;

REXCVAR_DEFINE_BOOL(banjo_renut_scaler_crop, false, "Banjo/Enhancements",
                    "The scaler's source rect (Swap's D3DVIDEO_SCALER_PARAMETERS, or the device's own copy) picks the "
                    "part of the front buffer scanned out: a game that renders below 720p into a corner of it was shown "
                    "whole. The device's copy is at its XDK's offset (0x3584 here, the base's SetScalerParameters). "
                    "false: the whole front buffer, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(banjo_renut_bookkeeping_after_present, true, "Banjo/Enhancements",
                    "The render thread's frame bookkeeping (texture and stream-cache frames, the resolution latch, the "
                    "memory report, the idle pipelines and spare buffers) after the frame's present, while the GPU "
                    "draws it (fnxf_xiii: 15-37 ms spikes in it held the submit back and the frame missed its refresh). "
                    "false: before the present, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(banjo_renut_core_layout, false, "Banjo/Enhancements",
                    "Renut's renderer on the Switch: at the first Swap the guest main thread (N&B's drawing thread, the "
                    "one that calls Direct3D) is pinned to core 0 and every other guest thread gets cores 1-2 "
                    "preferring 2 (the render thread is on core 1 at a higher priority), so no game thread time-slices "
                    "with it (Horizon slices a core's threads of one priority in 10 ms). sa2-nx: render thread 12.5 -> "
                    "11.5 ms and game thread 17.6 -> 17.3 ms with its other items. OFF by default since package 36q: in "
                    "Ryujinx it hung the first Swap in 4 of 12 runs (RexSetGuestThreadCoreLayout re-masking running threads "
                    "under the object table's lock); configs/banjo_renut_core_layout_on.toml to try it on the console")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

using namespace renut::gpu;

REX_IMPORT(__imp__sub_823931F0, GuestGetCurrentThreadId, u32());
REX_IMPORT(__imp__RtlInitializeCriticalSection, RtlInitializeCriticalSection, void(u32));
REX_IMPORT(__imp__KeQueryPerformanceFrequency, KeQueryPerformanceFrequency, u32());
REX_IMPORT(__imp__KeGetCurrentProcessType, KeGetCurrentProcessType, u32());
REX_IMPORT(__imp__VdGetCurrentDisplayGamma, VdGetCurrentDisplayGamma, void(u32, u32));

REXCVAR_DEFINE_INT32(renut_ring_sink_mb, 4, "Renut",
                     "The guest ring sink's size in MiB (where the game's inline packet writers write): 1 to 16. A port "
                     "short of guest physical memory can take 1, as Theft4-NX did. 4: as before")
    .range(1, 16)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {

bool g_gamma_piecewise = false;

std::atomic<u32> g_ring_sink_size{0};
u32 RingSinkSize() {
  u32 size = g_ring_sink_size.load(std::memory_order_relaxed);
  if (!size) [[unlikely]] {
    size = u32(std::clamp(int(REXCVAR_GET(renut_ring_sink_mb)), 1, 16)) << 20;
    g_ring_sink_size.store(size, std::memory_order_relaxed);
  }
  return size;
}
constexpr u32 kRingSinkGuaranteeMargin = 256u << 10;
static_assert(kRingSinkGuaranteeMargin < (1u << 20), "port 441: the margin fits the smallest sink");
constexpr u32 kRingDataSize = 1u << 20;

constexpr u32 kDeviceOffsetFlags = 10940;
constexpr u8 kDeviceFlagNoHardware = 0x80;
constexpr u32 kDeviceOffsetFlags2 = 10941;
constexpr u8 kDeviceFlagImmediateFences = 0x02;
constexpr u32 kDeviceOffsetFenceCompletion = 10896;
constexpr u32 kDeviceOffsetInKickOff = 13216;
constexpr u32 kDeviceOffsetSideBuffer = 16712;
constexpr u32 kSideBufferSize = 0x12C0;
constexpr u32 kDeviceOffsetsMinusOne[] = {21540, 21544, 14920};
constexpr u32 kDeviceTypeNoHardware = 2;
constexpr u32 kDeviceOffsetGlobalQword = 10880;
constexpr u32 kGlobalQwordVa = 0x826EB7B0;
constexpr u32 kDeviceOffsetCriticalSection0 = 14928;
constexpr u32 kDeviceOffsetCriticalSection1 = 14956;
constexpr u32 kDeviceOffsetPerfFrequency = 21568;
constexpr u32 kDeviceOffsetTitleMinusOne = 21680;
constexpr u32 kVdGlobalDeviceImportSlot = 0x8200060C;
constexpr u32 kDeviceOffsetGammaRamp = 0x3A8C;
constexpr u32 kDeviceOffsetScalerParameters = 0x358C;
constexpr u32 kDeviceOffsetGammaUpdateFlags = 0x4134;
static_assert(kDeviceOffsetFlags == native::off::Flags);
static_assert(kDeviceOffsetFlags2 == native::off::Flags1);
static_assert(kDeviceOffsetFenceCompletion == native::off::FenceCompletion);
static_assert(kDeviceOffsetSideBuffer == native::off::SideBuffer);

constexpr u32 kE_OUTOFMEMORY = 0x8007000Eu;

u32 g_ring_sink = 0;
u32 g_ring_data = 0;
std::atomic<u32> g_ring_data_offset{0};

std::mutex g_free_devices_mutex;
std::vector<u32> g_free_devices;

void WriteU32(u8 *device_bytes, u32 offset, u32 value) {
  *reinterpret_cast<be_u32 *>(device_bytes + offset) = value;
}

u32 LoadGuestU32(u32 va) {
  const auto *p = GuestPtr<const be_u32>(va);
  return p ? u32(*p) : 0;
}

std::atomic<u32> g_queued_fence{0};

void KickFence(u8 *bytes) {
  const u32 fence = *reinterpret_cast<const be_u32 *>(bytes + d3d::kDeviceOffsetFenceTag);
  const u32 completion = *reinterpret_cast<const be_u32 *>(bytes + kDeviceOffsetFenceCompletion);
  WriteU32(bytes, d3d::kDeviceOffsetFenceTag, fence + 2);
  g_queued_fence.store(fence, std::memory_order_release);
  render_thread::QueueFenceCompletion(completion, fence, LastCallback());
}

bool FencePending(const u8 *bytes, u32 fence) {
  const u32 tag = *reinterpret_cast<const be_u32 *>(bytes + d3d::kDeviceOffsetFenceTag);
  const u32 completion = *reinterpret_cast<const be_u32 *>(bytes + kDeviceOffsetFenceCompletion);
  const auto *word = GuestPtr<const be_u32>(completion);
  return word && tag - fence < tag - u32(*word);
}

void XenonGpuInitialize(native::Device d) {
  d.SetQ(0x2E28, 0x00000000FFFFFFFFull);
  for (u32 i = 0; i < 26; ++i)
    d.SetW(native::off::TextureFetch + i * 24, d.W(native::off::TextureFetch + i * 24) & ~3u);
  for (u32 i = 0; i < 18; ++i) {
    const u32 offset = native::off::VertexFetch + i * 8;
    d.SetW(offset, (d.W(offset) & ~3u) | 1);
  }
  d.SetW(0x28BC, 0x20002000);
  d.SetW(0x29D4, 0xFF000);
  d.SetW(0x2A14, 0x10);
  d.SetW(native::off::ClipControl, d.W(native::off::ClipControl) | 0x80000);
  d.SetW(0x2984, 0xE);
  d.SetW(0x2A10, 0xE);
  d.SetW(0x296C, 8);
  d.SetW(0x29D8, 0xFF100);
  d.SetW(0x2954, 4);
  d.SetW(native::off::ModeControl, d.W(native::off::ModeControl) | 0x10000);
  d.SetW(0x28CC, 0xFFFFFF);
  d.SetW(0x29C0, 4);
  d.SetW(0x2A48, 2);
  for (u32 word = 0; word < 5; ++word)
    d.SetPending(word, ~u64(0));
  d.SetW(0x2AA4, 0xE);
}

void InitializeApiState(native::Device d) {
  const u32 present_interval = d.W(0x350C);
  const u32 behavior_flags2 = d.W(0x5708);
  native::InitializeStateTables(d);
  d.SetW(kDeviceOwnDeclarationBegin, 5);
  d.SetW(kDeviceOwnDeclarationBegin + 4, 1);
  native::SetScreenExtentQueryMode(d, 2);
  d.SetW(0x3088, 2);
  d.SetW(0x2FD0, 0x2A23B9);
  d.SetH(0x2FCC, 0);
  d.SetH(0x2FCE, 0);
  d.SetB(0x2FD4, 0);
  d.SetB(0x2FD5, 0);
  d.SetB(0x2FD6, 0);
  d.SetW(0x2FDC, ~0u);
  d.SetW(0x2FE0, 0);
  d.SetW(0x2FD8, 0x00FF0000);
  d.SetW(0x2FB0, 1);
  d.SetW(0x2FB4, 0);
  d.SetW(0x2FC8, 0);
  d.SetW(d3d::kDeviceOffsetVertexDeclaration, d.va + kDeviceOwnDeclarationBegin);
  d.Dirty(2, 0x80000);
  d.SetW(0x350C, present_interval);
  const u32 flags2 = d.W(0x5708);
  d.SetW(0x5708, (behavior_flags2 & 1) ? (flags2 | 1) : (flags2 & ~1u));
  d.SetW(native::off::PredicationSet, 0);
  native::UpdateTilePredicated(d);
  d.SetW(native::off::Predication, ~0u);
  d.SetW(native::off::RunPredicationState, 0);
  d.SetW(native::off::TilePredication, 0);
  d.SetW(native::off::RunPredication, 0);
  if (!(d.B(native::off::Flags) & native::kFlagsNoHardware))
    native::SetShaderGPRAllocation(d, 0, 0, 0);
}

void SetScalerParameters(native::Device d, const be_u32 *scaler) {
  u32 copy[14] = {};
  for (u32 i = 0; i < 6; ++i)
    copy[i] = scaler[i];
  copy[6] = copy[10] = scaler[6] ? 3 : 0;
  for (u32 i = 0; i < 14; ++i)
    d.SetW(kDeviceOffsetScalerParameters + i * 4, copy[i]);
  d.SetB(native::off::Flags2, d.B(native::off::Flags2) | 0x10);
}

void SetGammaRamp(native::Device d, const u16 *ramp);
void SetPWLGamma(native::Device d, const u16 *pwl);

bool InitializePresentationParameters(native::Device d, u32 parameters_va) {
  const auto *p = GuestPtr<const be_u32>(parameters_va);
  if (!p)
    return false;
  const u32 width = p[0];
  const u32 height = p[1];
  const u32 back_format = p[2];
  const u32 multisample = p[4];
  const u32 depth_format = p[10];
  u32 front_format = p[16];
  if (front_format == 0 || front_format == 0x28280186u)
    front_format = 0x28280106u;
  else if (front_format == 0x18280186u)
    front_format = 0x18280106u;
  else if (front_format == 0x282801B6u)
    front_format = 0x28280136u;
  else if (front_format == 0x182801B6u)
    front_format = 0x18280136u;

  rex::system::X_VIDEO_MODE mode{};
  rex::kernel::xboxkrnl::VdQueryVideoMode(&mode);
  d.SetW(0x5414, u32(mode.display_width));
  d.SetW(0x541C, u32(mode.display_width));
  d.SetW(0x5420, u32(i64(float(mode.refresh_rate) + 0.5f)));
  d.SetW(0x5418, u32(mode.display_height));

  if (!p[15])
    RGPU_ERROR("InitializePresentationParameters: an automatic front buffer is not supported");
  if (!p[14]) {
    const u32 surface = native::CreateSurface(width, height, back_format, multisample, 0);
    if (!surface)
      return false;
    d.SetW(native::off::AutoBackBuffer, surface);
    native::SetRenderTarget(d, 0, surface);
  }
  if (p[9]) {
    const u32 surface = native::CreateSurface(width, height, depth_format, multisample, 0);
    if (!surface)
      return false;
    d.SetW(native::off::AutoDepthStencil, surface);
    native::SetDepthStencilSurface(d, surface);
  }
  for (u32 i = 0; i < 0x7C / 4; ++i)
    d.SetW(0x34D8 + i * 4, p[i]);
  if ((front_format & 0x3FFC0000u) != 0x24900000u)
    d.SetW(0x3518, (front_format & 0x3F) | 0x28280100u);
  SetScalerParameters(d, p + 0x60 / 4);
  u32 gamma_format = front_format & 0x3F;
  if (gamma_format == 0x32)
    gamma_format = 6;
  else if (gamma_format == 7)
    gamma_format = 0x36;
  u16 ramp[768];
  if (gamma_format == 7 || gamma_format == 0x36) {
    for (u32 k = 0; k < 128; ++k) {
      const u16 base = u16((0xFFFFu * k) / 0x7F);
      const u16 delta = u16((0xFFFFu * (k + 1)) / 0x7F - base);
      for (u32 c = 0; c < 3; ++c) {
        ramp[c * 256 + k * 2] = base;
        ramp[c * 256 + k * 2 + 1] = delta;
      }
    }
    SetPWLGamma(d, ramp);
  } else {
    for (u32 i = 0; i < 256; ++i) {
      const u16 value = u16((((0x3FFu * i) / 0xFF) & 0x3FF) << 6);
      ramp[i] = ramp[256 + i] = ramp[512 + i] = value;
    }
    SetGammaRamp(d, ramp);
  }
  d.SetW(kDeviceOffsetGammaUpdateFlags, ~0u);
  return true;
}

bool InitializeTitleDevice(native::Device d, u32 present_parameters) {
  RtlInitializeCriticalSection(d.va + kDeviceOffsetCriticalSection0);
  RtlInitializeCriticalSection(d.va + kDeviceOffsetCriticalSection1);
  d.SetW(16696, 0);

  if (const u32 global = LoadGuestU32(kVdGlobalDeviceImportSlot))
    *GuestPtr<be_u32>(global) = d.va;

  const float frequency = float(KeQueryPerformanceFrequency());
  const float period = frequency > 0.0f ? 1.0f / frequency : 0.0f;
  d.SetF(kDeviceOffsetPerfFrequency, frequency);
  d.SetF(kDeviceOffsetPerfFrequency + 4, period);
  for (u32 i = 0; i < 41; ++i)
    d.SetW(kDeviceOffsetTitleMinusOne + i * 4, 0xFFFFFFFFu);

  if (present_parameters)
    renutSetPresentationInterval(LoadGuestU32(present_parameters + 52));
  return !present_parameters || InitializePresentationParameters(d, present_parameters);
}

void UninitializeDevice(native::Device d) {
  if (d.W(native::off::Ring))
    native::UnsetAll(d);
}

u32 Direct3D_CreateDevice_hook(u32 , u32 device_type, u32 ,
                               u32 behavior_flags, u32 present_parameters,
                               mapped_u32 out_device) {
#if defined(__SWITCH__)
  banjo::renut_gpu::deko3d::PrepareListedVariants();
#endif
  if (out_device)
    *out_device = 0u;

  if (!records::Init())
    return kE_OUTOFMEMORY;

  static_assert(d3d::kDeviceAllocSize % d3d::kDeviceAlignment == 0);
  constexpr u32 kFenceOffset = d3d::kDeviceAllocSize + ((kSideBufferSize + 0x7F) & ~0x7Fu);
  constexpr u32 kBlockSize = kFenceOffset + 0x80;
  u32 block_va = 0;
  {
    std::lock_guard lock(g_free_devices_mutex);
    if (!g_free_devices.empty()) {
      block_va = g_free_devices.back();
      g_free_devices.pop_back();
    }
  }
  if (!block_va)
    block_va = records::AllocPhysicalBlock(kBlockSize);
  const u32 device_va = block_va;
  const u32 side_buffer_va = block_va ? device_va + d3d::kDeviceAllocSize : 0;
  const u32 fence_va = block_va ? device_va + kFenceOffset : 0;
  if (!g_ring_sink)
    g_ring_sink = records::AllocPhysicalBlock(RingSinkSize());
  if (!g_ring_data)
    g_ring_data = records::AllocPhysicalBlock(kRingDataSize);
  if (!device_va || !g_ring_sink || !g_ring_data) {
    RGPU_ERROR("Direct3D_CreateDevice: guest allocation failed");
    return kE_OUTOFMEMORY;
  }
  std::memset(GuestPtr<u8>(device_va), 0, kBlockSize);
  std::memset(GuestPtr<u8>(g_ring_sink), 0, RingSinkSize());

  const native::Device d = native::DeviceAt(device_va);
  auto *device = GuestPtr<d3d::Device>(device_va);
  auto *bytes = d.bytes;
  const bool title_device = device_type != kDeviceTypeNoHardware;
  device->m_ReferenceCount = 1u;
  WriteU32(bytes, kDeviceOffsetGlobalQword, LoadGuestU32(kGlobalQwordVa));
  WriteU32(bytes, kDeviceOffsetGlobalQword + 4, LoadGuestU32(kGlobalQwordVa + 4));
  WriteU32(bytes, d3d::kDeviceOffsetCreationThreadId, GuestGetCurrentThreadId());
  WriteU32(bytes, d3d::kDeviceOffsetIsTitleProcess, 0);
  WriteU32(bytes, kDeviceOffsetSideBuffer, side_buffer_va);
  WriteU32(bytes, kDeviceOffsetFenceCompletion, fence_va);
  if (title_device) {
    if (!(behavior_flags & 0x100) && !(behavior_flags & 0x3F000000))
      behavior_flags |= 0xC000000;
    WriteU32(bytes, d3d::kDeviceOffsetBehaviorFlags, behavior_flags);
    WriteU32(bytes, kDeviceOffsetsMinusOne[0], 0xFFFFFFFFu);
    WriteU32(bytes, kDeviceOffsetsMinusOne[1], 0xFFFFFFFFu);
  } else {
    for (u32 offset : kDeviceOffsetsMinusOne)
      WriteU32(bytes, offset, 0xFFFFFFFFu);
  }
  bytes[kDeviceOffsetFlags] |= kDeviceFlagNoHardware;
  bytes[kDeviceOffsetFlags2] |= kDeviceFlagImmediateFences;
  native::RewindRing(d);

  XenonGpuInitialize(d);
  if (title_device && !InitializeTitleDevice(d, present_parameters)) {
    RGPU_ERROR("Direct3D_CreateDevice: InitializePresentationParameters failed");
    return kE_OUTOFMEMORY;
  }
  InitializeApiState(d);
  if (title_device)
    native::ResetAllState(d);
  native::RewindRing(d);
  if (title_device)
    bytes[kDeviceOffsetFlags2] &= u8(~kDeviceFlagImmediateFences);
  else
    native::TrackDeviceTouches(device_va);

  if (out_device)
    *out_device = device_va;
  if (title_device)
    Video::SetGuestDevice(device_va);
  RGPU_INFO("Guest D3D device (type {}) created at {:#010x}", device_type, device_va);
  return 0;
}

u32 D3DDevice_Release_hook(u32 device_va) {
  auto *device = GuestPtr<d3d::Device>(device_va);
  if (!device)
    return 0;
  const u32 count = device->m_ReferenceCount;
  if (count != 1) {
    device->m_ReferenceCount = count - 1;
    return count - 1;
  }
  FlushDeferredVertices(device_va);
  UninitializeDevice(native::DeviceAt(device_va));
  device->m_ReferenceCount = 0u;
  RGPU_INFO("Guest D3D device at {:#010x} released", device_va);
  if (device_va != Video::GuestDevice()) {
    std::lock_guard lock(g_free_devices_mutex);
    g_free_devices.push_back(device_va);
  }
  return 0;
}

void KickDevice(d3d::Device *device, u32 device_va) {
  FlushDeferredVertices(device_va);
  banjo::renut_gpu::checks::QueueKickFlush();
  KickFence(reinterpret_cast<u8 *>(device));
  native::DeviceAt(device_va).Touch(d3d::kDeviceOffsetFenceTag);
}

u32 KickOff_hook(u32 device_va) {
  auto *device = GuestPtr<d3d::Device>(device_va);
  if (!device)
    return 0;
  if (!IsRecordingCommandBuffer(device_va)) {
    RunReadyCallbacks();
    KickDevice(device, device_va);
  }
  native::RewindRing(native::DeviceAt(device_va));
  return device->m_pRing;
}

void KickOffSegment_hook(u32 device_va) {
  auto *device = GuestPtr<d3d::Device>(device_va);
  if (!device)
    return;
  if (!IsRecordingCommandBuffer(device_va))
    KickDevice(device, device_va);
  native::RewindRing(native::DeviceAt(device_va));
}

u32 BeginRingBig_hook(u32 device_va, u32 count) {
  const native::Device d = native::DeviceAt(device_va);
  if (!d)
    return 0;
  if (d.W(native::off::Ring) + count * 4 > d.W(native::off::RingLimit))
    native::RewindRing(d);
  return d.W(native::off::Ring);
}

u32 BeginRingManual_hook(u32 device_va) {
  const native::Device d = native::DeviceAt(device_va);
  return d ? d.W(native::off::Ring) : 0;
}

u32 RingData(u32 bytes, u32 alignment) {
  if (!g_ring_data || bytes > kRingDataSize / 2)
    return 0;
  if (alignment < 4 || (alignment & (alignment - 1)))
    alignment = 4;
  u32 offset = g_ring_data_offset.fetch_add(bytes + alignment, std::memory_order_relaxed);
  offset %= kRingDataSize / 2;
  offset = (offset + alignment - 1) & ~(alignment - 1);
  return g_ring_data + offset;
}

u32 RingBufferDeviceAllocate_hook(u32 , u32 , mapped_u32 size, u32 alignment) {
  return size ? RingData(u32(*size), alignment) : 0;
}

u32 AllocateInlineData_hook(u32 , u32 dwords, u32 alignment) {
  return RingData(dwords * 4, alignment);
}

u32 D3DDevice_SetRingBufferParameters_hook(u32 , u32 ) {
  return 0;
}

REXCVAR_DEFINE_BOOL(renut_fence_wait_snapshot, true, "Renut",
                    "Port 563 (fnv-nx): a fence wait (BlockOnFence) counts the render thread's progress from before it "
                    "checks the fence, so a fence completed between the check and the wait ends the wait at once "
                    "instead of after its 2 ms. false: counted as the wait starts (as before)");
REXCVAR_DEFINE_BOOL(sasrt_diag_fence_callers, false, "SASRT/Diagnostics",
                    "Every 10 s: the fence waits (CDevice::BlockOnFence) that waited, by blocker type and guest caller "
                    "(return address and two callers above), with their count, time and how many fences were queued "
                    "after the waited one")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
struct FenceCallerStat {
  uint64_t n = 0;
  double ms = 0.0, worst = 0.0;
  int64_t behind = 0;
};
std::mutex g_fence_callers_mutex;
std::unordered_map<uint64_t, FenceCallerStat> g_fence_callers;
std::unordered_map<uint64_t, std::array<u32, 4>> g_fence_caller_names;
std::chrono::steady_clock::time_point g_fence_callers_next{};
void NoteFenceCaller(u32 type, u32 fence, double ms) {
  static const bool on = REXCVAR_GET(sasrt_diag_fence_callers);
  if (!on)
    return;
  u32 lr = 0, c1 = 0, c2 = 0;
  if (auto *ts = rex::runtime::ThreadState::Get()) {
    const PPCContext &c = *ts->context();
    lr = u32(c.lr);
    u32 sp = c.r1.u32;
    for (int i = 0; i < 2 && sp; ++i) {
      const auto *back = GuestPtr<const be_u32>(sp);
      if (!back)
        break;
      const u32 b = *back;
      if (!b || b <= sp || b - sp > (1u << 20))
        break;
      const auto *saved = GuestPtr<const be_u32>(b - 8);
      (i == 0 ? c1 : c2) = saved ? u32(*saved) : 0;
      sp = b;
    }
  }
  const uint64_t key = (uint64_t(type & 0xFF) << 56) ^ (uint64_t(lr) << 24) ^ (uint64_t(c1) * 0x9E3779B1u) ^ c2;
  const int64_t behind = int64_t(int32_t(g_queued_fence.load(std::memory_order_relaxed) - fence));
  std::lock_guard lock(g_fence_callers_mutex);
  FenceCallerStat &s = g_fence_callers[key];
  ++s.n;
  s.ms += ms;
  s.worst = std::max(s.worst, ms);
  s.behind = std::max<int64_t>(s.behind, behind);
  g_fence_caller_names[key] = {type, lr, c1, c2};
  const auto now = std::chrono::steady_clock::now();
  if (now < g_fence_callers_next)
    return;
  g_fence_callers_next = now + std::chrono::seconds(10);
  std::vector<std::pair<uint64_t, FenceCallerStat>> v(g_fence_callers.begin(), g_fence_callers.end());
  std::sort(v.begin(), v.end(), [](const auto &a, const auto &b) { return a.second.ms > b.second.ms; });
  std::string out;
  for (size_t i = 0; i < v.size() && i < 8; ++i) {
    const auto &nm = g_fence_caller_names[v[i].first];
    out += fmt::format("{}type {} lr {:08X} < {:08X} < {:08X}: {} waits {:.1f} ms (worst {:.1f}), up to {} fences behind",
                       i ? "; " : "", nm[0], nm[1], nm[2], nm[3], v[i].second.n, v[i].second.ms, v[i].second.worst,
                       v[i].second.behind);
  }
  RGPU_INFO("[sasrt] fence waits by caller, 10 s (sasrt_diag_fence_callers): {}", out.empty() ? "none" : out);
  g_fence_callers.clear();
  g_fence_caller_names.clear();
}

u32 BlockOnFence_hook(u32 device_va, u32 fence, u32 type, u32 ) {
  banjo::renut_gpu::CountFenceQuery();
  auto *bytes = GuestPtr<u8>(device_va);
  if (!bytes || !FencePending(bytes, fence))
    return 0;
  if (bytes[kDeviceOffsetFlags2] & kDeviceFlagImmediateFences)
    return 0;
  const bool covered =
      int32_t(fence - g_queued_fence.load(std::memory_order_acquire)) <= 0;
  if (!covered) {
    if (*reinterpret_cast<const be_u32 *>(bytes + kDeviceOffsetInKickOff))
      return 0;
    KickOff_hook(device_va);
  }
  const auto waiting = std::chrono::steady_clock::now();
  const bool hb_census = ::renut::gpu::host_batch::CensusOn();
  const uint64_t hb_t0 = hb_census ? ::renut::gpu::host_batch::Ticks() : 0;
  static const bool snapshot = REXCVAR_GET(renut_fence_wait_snapshot);
  for (;;) {
    const uint64_t progress = snapshot ? render_thread::FenceProgress() : 0;
    RunReadyCallbacks();
    if (!FencePending(bytes, fence))
      break;
    const bool running = snapshot ? render_thread::WaitForFenceProgress(progress, std::chrono::milliseconds(2))
                                  : render_thread::WaitForFenceProgress(std::chrono::milliseconds(2));
    if (!running)
      break;
  }
  if (hb_census) {
    ::renut::gpu::host_batch::Add(::renut::gpu::host_batch::kFenceWaits);
    ::renut::gpu::host_batch::Add(::renut::gpu::host_batch::kFenceWaitTicks, ::renut::gpu::host_batch::Ticks() - hb_t0);
    if (!covered)
      ::renut::gpu::host_batch::Add(::renut::gpu::host_batch::kFenceWaitsKicked);
  }
  const double waited_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - waiting).count();
  renut::frame_stats::OnGameThreadWait(waited_ms);
  NoteFenceCaller(type, fence, waited_ms);
  return 0;
}

u32 IsFencePending_hook(u32 fence) {
  banjo::renut_gpu::CountFenceQuery();
  RunReadyCallbacks();
  if (!fence)
    return 0;
  const u32 device_va = native::GlobalDevice();
  auto *bytes = GuestPtr<u8>(device_va);
  if (!bytes)
    return 0;
  if (fence == *reinterpret_cast<const be_u32 *>(bytes + d3d::kDeviceOffsetFenceTag))
    KickOff_hook(device_va);
  return FencePending(bytes, fence) ? 1 : 0;
}

u32 CBlocker_Check_hook(u32 ) {
  return 0;
}

constexpr u32 kBufferFence = 0x08;
constexpr u32 kBufferInheritTags = 0x18;
constexpr u32 kBufferSetTags = 0x40;
constexpr u32 kBufferFlags = 0x6C;
constexpr u32 kBufferFixedMemory = 0x98;
constexpr u32 kBufferAllocatorSize = 0xA8;

void ConfigureForOnePassZPass(native::Device d, bool flag, u32 tile_count, u32 width) {
  u8 flags3 = d.B(native::off::Flags3) | 0x20;
  if (flag)
    flags3 |= 0x10;
  d.SetB(native::off::Flags3, flags3);
  const u32 msaa = d.H(native::off::SurfaceInfo) & 3;
  u32 tile_height = 8, tile_width = 32, unit = 80;
  if (msaa == 0) {
    tile_height = 16;
  } else if (msaa != 1) {
    tile_width = 16;
    unit = 40;
  }
  const u32 pitch = (tile_width + width - 1) & ~(tile_width - 1);
  const u32 tiles_per_row = pitch / tile_width;
  for (u32 i = 0; i < tile_count; ++i) {
    const u32 x = d.W(native::off::TileOrigins + i * 8);
    const u32 y = d.W(native::off::TileOrigins + i * 8 + 4);
    d.SetW(0x3330 + i * 4, (y / tile_height) * tiles_per_row + x / tile_width);
  }
  d.SetW(0x336C, pitch);
  d.SetW(native::off::SurfaceInfo, native::Insert(d.W(native::off::SurfaceInfo), pitch, 18, 14));
  d.Dirty(2, 0x100);
  d.SetW(0x3370, ((unit + width - 1) / unit) * unit);
  u64 predicated = d.Q(native::off::PredicatedPending2);
  if ((d.B(native::off::Flags3) & 0x20) || (d.W(0x2E44) & 0xE0000) != 0x40000)
    predicated |= 0x100;
  else
    predicated &= ~u64(0x100);
  d.SetQ(native::off::PredicatedPending2, predicated);
}

u32 D3DDevice_BeginCommandBuffer_hook(u32 device_va, u32 command_buffer, u32 flags,
                                      u32 inherit_tags, u32 tiling_rects, u32 tile_count) {
  FlushDeferredVertices(device_va);
  native::Device d = native::DeviceAt(device_va);
  auto *buffer = GuestPtr<be_u32>(command_buffer);
  if (!d || !buffer)
    return 0;
  auto bw = [buffer](u32 offset) -> be_u32 & { return buffer[offset / 4]; };
  bw(kBufferFlags) = native::Insert(bw(kBufferFlags), 2, 0, 4);
  if (const u32 fence = bw(kBufferFence)) {
    ::renut::gpu::census::Scope fence_scope(::renut::gpu::census::kBeginCbFence);
    native::BlockOnFence(native::GlobalDevice(), fence);
    bw(kBufferFence) = 0u;
  }
  d.SetW(native::off::CommandBuffer, command_buffer);
  bw(kBufferFlags) = u32(bw(kBufferFlags)) & ~0x70u;
  for (u32 offset : {0x7Cu, 0x80u, 0x84u, 0x70u, 0x90u, 0x74u, 0x78u})
    bw(offset) = 0u;
  d.SetW(0x3A40, 8);
  d.SetB(native::off::Flags1, d.B(native::off::Flags1) & 0xDF);
  d.SetW(0x3A34, 0);
  d.SetW(0x3A30, bw(kBufferAllocatorSize));
  for (u32 offset = 0x34C0; offset <= 0x34D4; offset += 4)
    d.SetW(offset, 0);
  native::RewindRing(d);

  auto *tags = GuestPtr<const be_u64>(inherit_tags);
  auto *own = reinterpret_cast<be_u64 *>(reinterpret_cast<u8 *>(buffer) + kBufferInheritTags);
  auto *own_copy = reinterpret_cast<be_u64 *>(reinterpret_cast<u8 *>(buffer) + kBufferSetTags);
  for (u32 i = 0; i < 5; ++i) {
    own[i] = tags ? u64(tags[i]) : 0;
    own_copy[i] = u64(own[i]);
  }
  u32 buffer_flags = bw(kBufferFlags);
  buffer_flags &= ~0x80u;
  buffer_flags &= ~0x8000u;
  buffer_flags |= (((flags << 3) & 0x100) | ((flags >> 4) & 1)) << 7;
  if (flags & 8) {
    d.SetW(native::off::CommandBufferTagMask, ~0u);
    buffer_flags |= 0x400;
  } else {
    d.SetW(native::off::CommandBufferTagMask, 0x400000);
    buffer_flags &= ~0x400u;
  }
  bw(0x78) = 0u;
  buffer_flags &= ~0x21800u;
  bw(kBufferFlags) = buffer_flags;
  d.SetQ(native::off::PredicatedPending2, 0);
  d.SetB(native::off::Flags3, d.B(native::off::Flags3) & 0xCF);
  d.SetB(native::off::Flags, d.B(native::off::Flags) & 0x87);

  if (flags & 3) {
    if (flags & 2) {
      bw(kBufferFlags) = u32(bw(kBufferFlags)) | 0x800;
      d.SetB(native::off::Flags, d.B(native::off::Flags) | 8);
    } else {
      bw(kBufferFlags) = u32(bw(kBufferFlags)) | 0x1000;
    }
    d.SetW(native::off::TileCount, tile_count);
    d.SetB(native::off::Flags, d.B(native::off::Flags) | 0x30);
    u32 extent_x = 0, extent_y = 0;
    const auto *rects = GuestPtr<const be_u32>(tiling_rects);
    for (u32 i = 0; rects && i < tile_count; ++i) {
      const u32 x1 = rects[i * 4], y1 = rects[i * 4 + 1];
      const u32 x2 = rects[i * 4 + 2], y2 = rects[i * 4 + 3];
      if (extent_x <= x2)
        extent_x = x2;
      if (extent_y <= y2)
        extent_y = y2;
      d.SetW(native::off::TileRects + i * 16, x1);
      d.SetW(native::off::TileRects + i * 16 + 4, y1);
      d.SetW(native::off::TileRects + i * 16 + 8, x2);
      d.SetW(native::off::TileRects + i * 16 + 12, y2);
      d.SetW(native::off::TileOrigins + i * 8, x1 & ~31u);
      d.SetW(native::off::TileOrigins + i * 8 + 4, y1 & ~31u);
    }
    d.SetW(native::off::TilingExtent, extent_x);
    d.SetW(native::off::TilingExtent + 4, extent_y);
    d.SetW(0x337C, 0);
    d.SetW(0x31A8, 2);
    if (flags & 0x40) {
      ConfigureForOnePassZPass(d, (flags >> 7) & 1, tile_count, extent_x);
      bw(kBufferFlags) = u32(bw(kBufferFlags)) | 0x20000;
    }
  }
  if (flags & 4) {
    d.SetB(native::off::Flags, d.B(native::off::Flags) | 0x40);
    d.SetW(0x3198, native::Extract(d.W(native::off::DepthControl), 4, 3));
    if (d.B(native::off::Flags3) & 0x20) {
      u64 predicated = d.Q(native::off::PredicatedPending2) | (u64(1) << 37);
      if (d.W(0x3370) != (d.W(native::off::SurfaceInfo) & 0x3FFF))
        predicated |= u64(1) << 57;
      d.SetQ(native::off::PredicatedPending2, predicated);
    }
  }
  d.SetW(native::off::PredicationSet, 0);
  native::UpdateTilePredicated(d);
  d.SetW(native::off::Predication, ~0u);
  d.SetW(native::off::RunPredicationState, 0);
  d.SetW(native::off::TilePredication, 0);
  d.SetW(native::off::RunPredication, 0);
  std::memset(d.bytes + native::off::TextureFetch, 0, 0x300);
  d.TouchRange(native::off::TextureFetch, 0x300);
  for (u32 i = 0; i < 5; ++i)
    d.SetPending(i, ~u64(own[i]));
  static uint32_t begin_logged = 0;
  if (begin_logged < 8) {
    ++begin_logged;
    RGPU_INFO("BeginCommandBuffer {:08X} on device {:08X} (global {:08X}): flags {:X}, inherit tags {:016X} {:016X} {:016X} "
              "{:016X} {:016X}, RT0 {:08X}, depth {:08X}",
              command_buffer, device_va, native::GlobalDevice(), flags, u64(own[0]), u64(own[1]), u64(own[2]), u64(own[3]),
              u64(own[4]), d.W(d3d::kDeviceOffsetRenderTargets), d.W(d3d::kDeviceOffsetDepthStencil));
  }

  BeginRecording(device_va, command_buffer);
  return 0;
}

u32 D3DDevice_EndCommandBuffer_hook(u32 device_va) {
  FlushDeferredVertices(device_va);
  native::Device d = native::DeviceAt(device_va);
  if (!d)
    return 0;
  auto *buffer = GuestPtr<be_u32>(d.W(native::off::CommandBuffer));
  if (buffer && (u32(buffer[kBufferFlags / 4]) & 0x8000)) {
    d.TouchTags();
    for (u32 i = 0; i < 5; ++i)
      d.SetPending(i, 0);
  }
  native::UnsetAll(d);
  if (buffer) {
    if (u32(buffer[kBufferFlags / 4]) & 0x1000)
      buffer[0x78 / 4] = 0u;
  }
  d.SetW(native::off::CommandBuffer, 0);
  if (buffer) {
    const u32 end = d.W(native::off::Ring) + 4;
    buffer[0x88 / 4] = end;
    buffer[0x8C / 4] = d.W(native::off::RingLimit);
    buffer[0x90 / 4] = native::GpuAddress(end) - 0x40000000u;
  }
  const bool out_of_memory = (d.B(native::off::Flags1) & 0x20) != 0;
  if (buffer)
    buffer[kBufferFlags / 4] = native::Insert(buffer[kBufferFlags / 4], out_of_memory ? 7 : 1, 0, 4);
  native::RewindRing(d);
  d.SetB(native::off::Flags1, d.B(native::off::Flags1) | 0x20);
  return out_of_memory ? kE_OUTOFMEMORY : 0;
}

void D3DDevice_RunCommandBuffer_hook(u32 device_va, u32 command_buffer,
                                     u32 ) {
  if (!command_buffer)
    return;
  if (IsRecordingCommandBuffer(device_va)) {
    RecordRun(device_va, command_buffer);
  } else {
    RunReadyCallbacks();
    QueueRunCommandBuffer(device_va, command_buffer);
  }
}

void D3DDevice_Swap_hook(u32 device_va, u32 front_buffer, u32 parameters) {
  static bool core_layout_done = false;
  if (!core_layout_done) {
    core_layout_done = true;
#if REX_PLATFORM_SWITCH
    if (REXCVAR_GET(banjo_renut_core_layout)) {
      const uint32_t moved = RexSetGuestThreadCoreLayout(0, 0x6, 2);
      RGPU_INFO("[renut] banjo_renut_core_layout: the guest main thread on core 0, the other guest threads on cores "
                "1-2 ({} threads set)", moved);
    }
#endif
  }
  renut::frame_stats::OnGameFrame();
  native::HeaderSeqFrame();
  g_banjo_game_frames.fetch_add(1, std::memory_order_relaxed);
  rex::latency::NoteGuestSwap();
  const uint64_t swap_ordinal = rex::latency::SwapCount();
  FlushDeferredVertices(device_va);
  SnapshotDeltasNewFrame();

  auto *device = GuestPtr<u8>(device_va);
  if (device) {
    auto word = [device](u32 offset) -> be_u32 & {
      return *reinterpret_cast<be_u32 *>(device + offset);
    };
    word(d3d::kDeviceOffsetSwapCount) = u32(word(d3d::kDeviceOffsetSwapCount)) + 1;
    const u32 fence_tag = word(d3d::kDeviceOffsetFenceTag);
    word(d3d::kDeviceOffsetSwapFenceTag) = fence_tag;
    word(d3d::kDeviceOffsetPresentFenceTag) = fence_tag;
    native::DeviceAt(device_va).Touch(d3d::kDeviceOffsetSwapFenceTag);
    device[d3d::kDeviceOffsetSwapFlags] &= u8(~d3d::kSwapFlagPending);
    banjo::renut_gpu::checks::QueueKickFlush();
    KickFence(device);
    Video::NoteGameGamma(device + kDeviceOffsetGammaRamp, g_gamma_piecewise);
  }

  static const bool after = REXCVAR_GET(banjo_renut_bookkeeping_after_present);
  static const bool crop = REXCVAR_GET(banjo_renut_scaler_crop);
  std::array<i32, 4> scaler{};
  if (crop) {
    const be_u32 *p = parameters ? GuestPtr<const be_u32>(parameters)
                                 : (device_va ? GuestPtr<const be_u32>(device_va + kDeviceOffsetScalerParameters)
                                              : nullptr);
    if (p)
      for (int i = 0; i < 4; ++i)
        scaler[i] = i32(u32(p[i]));
  }
  render_thread::QueueFrame([front_buffer, swap_ordinal, scaler] {
    PresentImage image;
    {
      std::lock_guard lock(State().mutex);
      image = crop ? FrontBufferImageLocked(front_buffer, scaler.data()) : FrontBufferImageLocked(front_buffer);
      if (image.texture)
        State().last_front_buffer = front_buffer;
      if (!after) {
        AdvanceTextureFrameLocked();
        AdvanceStreamCacheFrameLocked();
        LatchResolutionScaleLocked();
      }
    }
    if (!after) {
      MaybeReportMemory();
      ReleaseIdlePrebuiltPipelines();
      ReleaseSpareBuffersWhenHeapShort();
    }
    Video::NotePresentingSwap(swap_ordinal);
    banjo::display_sync::HoldPresentForCadence(swap_ordinal);
    Video::Present(image.texture ? &image : nullptr);
    if (after) {
      rex::latency::NotePresented(swap_ordinal);
      banjo::display_sync::NotePresented(swap_ordinal);
      {
        std::lock_guard lock(State().mutex);
        ::renut::gpu::SyncPipelineListLocked();
        AdvanceTextureFrameLocked();
        AdvanceStreamCacheFrameLocked();
        LatchResolutionScaleLocked();
      }
      MaybeReportMemory();
      ReleaseIdlePrebuiltPipelines();
      ReleaseSpareBuffersWhenHeapShort();
      return;
    }
    {
      std::lock_guard lock(State().mutex);
      ::renut::gpu::SyncPipelineListLocked();
    }
    rex::latency::NotePresented(swap_ordinal);
    banjo::display_sync::NotePresented(swap_ordinal);
  });
  RunReadyCallbacks();

  if (device) {
    native::RewindRing(native::DeviceAt(device_va));
    native::ResetAllState(native::DeviceAt(device_va));
  }
  renutFrameLimit();
}

void D3DDevice_InsertCallback_hook(u32 device, u32 , u32 callback, u32 context) {
  if (!callback)
    return;
  FlushDeferredVertices(device);
  RunReadyCallbacks();
  InsertCallback(callback, context);
}

constexpr u32 kDeviceOffsetReferenceCount = 0x3C;
constexpr u32 kDeviceOffsetOwnerThread = 0x2A88;
constexpr u32 kDeviceCapsVa = 0;
constexpr u32 kDeviceCapsSize = 0x130;
constexpr u32 kFusionVa = 0;

u32 D3DDevice_AddRef_hook(u32 device_va) {
  native::Device d = native::DeviceAt(device_va);
  if (!d)
    return 0;
  const u32 count = d.W(kDeviceOffsetReferenceCount) + 1;
  d.SetW(kDeviceOffsetReferenceCount, count);
  return count;
}

void D3DDevice_AcquireThreadOwnership_hook(u32 device_va) {
  native::Device d = native::DeviceAt(device_va);
  if (d)
    d.SetW(kDeviceOffsetOwnerThread, GuestGetCurrentThreadId());
}

void D3DDevice_ReleaseThreadOwnership_hook(u32 device_va) {
  native::Device d = native::DeviceAt(device_va);
  std::atomic_thread_fence(std::memory_order_seq_cst);
  if (d)
    d.SetW(kDeviceOffsetOwnerThread, 0);
}

void D3DDevice_GetDeviceCaps_hook(u32 , u32 caps_va) {
  auto *caps = GuestPtr<u8>(caps_va);
  const auto *source = GuestPtr<const u8>(kDeviceCapsVa);
  if (caps && source)
    std::memcpy(caps, source, kDeviceCapsSize);
}

void D3DDevice_GetDisplayMode_hook(u32 device_va, u32 , mapped_u32 mode) {
  const native::Device d = native::DeviceAt(device_va);
  if (!d || !mode)
    return;
  mode[0] = d.W(0x34D8);
  mode[1] = d.W(0x34DC);
  mode[2] = d.W(0x5420);
  mode[3] = d.W(0x34E0);
}

void D3DDevice_BlockOnFence_hook(u32 fence) {
  if (fence)
    native::BlockOnFence(native::GlobalDevice(), fence);
}

void D3D_SynchronizeToPresentationInterval_hook(u32 device_va, u32 ) {
  native::Device d = native::DeviceAt(device_va);
  if (!d)
    return;
  native::SetPredication(d, 0);
  d.SetB(native::off::Flags1, d.B(native::off::Flags1) | d3d::kSwapFlagPending);
}

void D3DResource_GetDevice_hook(u32 , mapped_u32 out_device) {
  const u32 device = native::GlobalDevice();
  if (device)
    D3DDevice_AddRef_hook(device);
  if (out_device)
    *out_device = device;
}

u32 D3D_IsFusion_hook() {
  return kFusionVa && LoadGuestU32(kFusionVa) != 0 ? 1 : 0;
}

float Fmsubs(float a, float b, float c) {
  return std::fmaf(a, b, -c);
}

float Bits(u32 bits) {
  return std::bit_cast<float>(bits);
}

float GammaSRGB(float v, bool inverse) {
  if (inverse) {
    return v > 0.04045 ? float(std::pow(double((v + Bits(0x3D6147AE)) * Bits(0x3F72A76F)), 2.4000000953674316))
                       : v * Bits(0x3D9E8391);
  }
  return v > 0.0031308 ? Fmsubs(float(std::pow(double(v), 0.4166666567325592)), Bits(0x3F870A3D),
                                Bits(0x3D6147AE))
                       : v * Bits(0x414EB852);
}

std::array<u16, 1024> GammaTable(bool inverse) {
  static const u32 scratch = [] {
    void *host = records::AllocRaw(8);
    return host ? REX_KERNEL_MEMORY()->HostToGuestVirtual(host) : 0u;
  }();
  u32 type = 0;
  float gamma = 0.0f;
  if (scratch) {
    VdGetCurrentDisplayGamma(scratch, scratch + 4);
    type = LoadGuestU32(scratch);
    gamma = std::bit_cast<float>(LoadGuestU32(scratch + 4));
  }
  std::array<u16, 1024> table{};
  for (u32 i = 0; i < 1024; ++i) {
    float v = float(i) * Bits(0x3A802008);
    if (!inverse) {
      v = v > 0.04045 ? float(std::pow(double((v + Bits(0x3D6147AE)) * Bits(0x3F72A76F)), 2.4000000953674316))
                      : v * Bits(0x3D9E8391);
    }
    float out;
    if (type == 1) {
      out = GammaSRGB(v, inverse);
    } else if (type == 3) {
      out = float(std::pow(double(v), double(inverse ? gamma : 1.0f / gamma)));
    } else if (inverse) {
      out = v < 0.0812 ? v * Bits(0x3E638E39)
                       : float(std::pow(double((v + Bits(0x3DCAC083)) * Bits(0x3F68F065)), 2.222222328186035));
    } else {
      out = v < 0.018 ? v * 4.5f
                      : Fmsubs(float(std::pow(double(v), 0.44999998807907104)), Bits(0x3F8CAC08),
                               Bits(0x3DCAC083));
    }
    if (inverse) {
      out = out > 0.0031308 ? Fmsubs(float(std::pow(double(out), 0.4166666567325592)), Bits(0x3F870A3D),
                                     Bits(0x3D6147AE))
                            : out * Bits(0x414EB852);
    }
    const i32 value = native::TruncateToI32(std::fma(double(out), 1023.0, 0.5));
    table[i] = u16(std::clamp(value, 0, 0x3FF));
  }
  return table;
}

void StoreGamma(native::Device d, const be_u16 (&corrected)[768]) {
  if (std::memcmp(corrected, d.bytes + kDeviceOffsetGammaRamp, sizeof(corrected)) == 0)
    return;
  if (KeGetCurrentProcessType() != 2) {
    const u32 pending = d.W(0x56EC);
    if (pending && !(d.W(0x56F0) & 0x80000000u)) {
      if (auto *dest = GuestPtr<u8>(pending))
        std::memcpy(dest, d.bytes + kDeviceOffsetGammaRamp, sizeof(corrected));
    }
    d.SetW(0x56F0, d.W(0x56F0) | 0x80000000u);
  }
  std::memcpy(d.bytes + kDeviceOffsetGammaRamp, corrected, sizeof(corrected));
  d.SetW(kDeviceOffsetGammaUpdateFlags, d.W(kDeviceOffsetGammaUpdateFlags) | 2);
}

void SetGammaRamp(native::Device d, const u16 *ramp) {
  g_gamma_piecewise = false;
  const std::array<u16, 1024> table = GammaTable(false);
  be_u16 corrected[768];
  for (u32 i = 0; i < 768; ++i)
    corrected[i] = u16((table[ramp[i] >> 6] & 0x3FF) << 6);
  StoreGamma(d, corrected);
}

void SetPWLGamma(native::Device d, const u16 *pwl) {
  g_gamma_piecewise = true;
  const std::array<u16, 1024> table = GammaTable(false);
  be_u16 corrected[768];
  for (u32 c = 0; c < 3; ++c) {
    for (u32 i = 0; i < 128; ++i) {
      const u32 at = c * 256 + i * 2;
      const u32 base = pwl[at] >> 6;
      const u32 end = std::min(base + (pwl[at + 1] >> 6), 0x3FFu);
      corrected[at] = u16((table[base] & 0x3FF) << 6);
      corrected[at + 1] = u16(((table[end] - table[base]) & 0x3FF) << 6);
    }
  }
  StoreGamma(d, corrected);
}

void ReadRamp(u32 ramp_va, u16 (&ramp)[768]) {
  const auto *guest = GuestPtr<const be_u16>(ramp_va);
  for (u32 i = 0; i < 768; ++i)
    ramp[i] = guest ? u16(guest[i]) : 0;
}

void D3DDevice_SetGammaRamp_hook(u32 device_va, u32 ramp_va) {
  native::Device d = native::DeviceAt(device_va);
  if (!d || !ramp_va)
    return;
  u16 ramp[768];
  ReadRamp(ramp_va, ramp);
  SetGammaRamp(d, ramp);
}

void D3DDevice_SetGammaRamp_hook(u32 device_va, u32 ramp_va);
void D3DDevice_SetPWLGamma_hook(u32 device_va, u32 pwl_va);
[[maybe_unused]] void D3DDevice_SetGammaRamp_flags_hook(u32 device_va, u32 , u32 ramp_va) {
  D3DDevice_SetGammaRamp_hook(device_va, ramp_va);
}
[[maybe_unused]] void D3DDevice_SetPWLGamma_flags_hook(u32 device_va, u32 , u32 pwl_va) {
  D3DDevice_SetPWLGamma_hook(device_va, pwl_va);
}

void D3DDevice_SetPWLGamma_hook(u32 device_va, u32 pwl_va) {
  native::Device d = native::DeviceAt(device_va);
  if (!d || !pwl_va)
    return;
  u16 pwl[768];
  ReadRamp(pwl_va, pwl);
  SetPWLGamma(d, pwl);
}

void D3D_XenonGpu_Initialize_hook(u32 device) {
  XenonGpuInitialize(native::DeviceAt(device));
}
void D3D_InitializeApiState_hook(u32 device) {
  InitializeApiState(native::DeviceAt(device));
}
u32 D3D_InitializePresentationParameters_hook(u32 device, u32 parameters) {
  if (parameters)
    renutSetPresentationInterval(LoadGuestU32(parameters + 52));
  return InitializePresentationParameters(native::DeviceAt(device), parameters) ? 1 : 0;
}
void D3D_CDevice_Uninitialize_hook(u32 device) {
  UninitializeDevice(native::DeviceAt(device));
}

}

namespace renut::gpu::native {

void RewindRing(Device device) {
  if (!device || !g_ring_sink)
    return;
  device.SetW(off::Ring, g_ring_sink);
  device.SetW(off::RingLimit, g_ring_sink + RingSinkSize());
  device.SetW(off::RingGuarantee, g_ring_sink + RingSinkSize() - kRingSinkGuaranteeMargin);
}

u32 KickOff(u32 device_va) {
  return KickOff_hook(device_va);
}

void BlockOnFence(u32 device_va, u32 fence) {
  BlockOnFence_hook(device_va, fence, 0, 0);
}

u32 GlobalDevice() {
  const u32 global = LoadGuestU32(kVdGlobalDeviceImportSlot);
  return global ? LoadGuestU32(global) : 0;
}

void Swap(u32 device_va, u32 front_buffer, u32 parameters) {
  D3DDevice_Swap_hook(device_va, front_buffer, parameters);
}

void SetFence(u32 device_va) {
  auto *bytes = GuestPtr<u8>(device_va);
  if (!bytes)
    return;
  if (bytes[kDeviceOffsetFlags2] & kDeviceFlagImmediateFences) {
    Device d = DeviceAt(device_va);
    const u32 fence = d.W(off::FenceTag);
    if (!d.W(off::FenceNoWrite)) {
      if (auto *completion = GuestPtr<be_u32>(d.W(off::FenceCompletion))) {
        completion[0] = fence;
        completion[1] = (d.W(off::FenceRingBits) & 3) | d.W(off::Ring);
      }
    }
    d.SetW(off::FenceTag, fence + 2);
    return;
  }
  if (!IsRecordingCommandBuffer(device_va))
    KickDevice(GuestPtr<d3d::Device>(device_va), device_va);
}

}

BANJO_RENUT_HOOK(sub_821E7038, D3DDevice_InsertCallback_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_824D01C8, D3DDevice_AddRef_hook);
BANJO_RENUT_HOOK(sub_821E7820, D3DDevice_AcquireThreadOwnership_hook);
BANJO_RENUT_HOOK(sub_821E7860, D3DDevice_ReleaseThreadOwnership_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_824E6410, D3DDevice_GetDeviceCaps_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_82641498, D3DDevice_GetDisplayMode_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_8225D1D0, D3DDevice_BlockOnFence_hook);
BANJO_RENUT_HOOK(sub_821F0958, D3D_SynchronizeToPresentationInterval_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_8263D4B8, D3DResource_GetDevice_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_82BC8078, D3D_IsFusion_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_824DE218, D3DDevice_SetGammaRamp_flags_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_824DE2F8, D3DDevice_SetPWLGamma_flags_hook);
BANJO_RENUT_HOOK(sub_821E7680, Direct3D_CreateDevice_hook);
BANJO_RENUT_HOOK(sub_821E77C8, D3DDevice_Release_hook);
BANJO_RENUT_HOOK(sub_821F2158, D3D_XenonGpu_Initialize_hook);
BANJO_RENUT_HOOK(sub_821F0040, D3D_InitializeApiState_hook);
BANJO_RENUT_HOOK(sub_821F1890, D3D_InitializePresentationParameters_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_824E1B50, D3D_CDevice_Uninitialize_hook);
BANJO_RENUT_HOOK(sub_821E6B88, KickOff_hook);
BANJO_RENUT_HOOK(sub_821E6928, KickOffSegment_hook);
BANJO_RENUT_HOOK(sub_821E5A68, BeginRingBig_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_8255A200, BeginRingManual_hook);
BANJO_RENUT_HOOK(sub_821E5D90, RingBufferDeviceAllocate_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_821FC318, AllocateInlineData_hook);
BANJO_RENUT_HOOK(sub_821E7090, D3DDevice_SetRingBufferParameters_hook);
BANJO_RENUT_HOOK(sub_821F0E90, D3DDevice_Swap_hook);
BANJO_RENUT_UNHOOKED_HOOK_SHARED(sub_82640818, D3DDevice_BeginCommandBuffer_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_82640DE8, D3DDevice_EndCommandBuffer_hook);
BANJO_RENUT_UNHOOKED_HOOK_SHARED(sub_821F1A78, D3DDevice_RunCommandBuffer_hook);
BANJO_RENUT_HOOK(sub_821E6C88, BlockOnFence_hook);
BANJO_RENUT_HOOK(sub_821E75A8, CBlocker_Check_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_824E03D0, IsFencePending_hook);
