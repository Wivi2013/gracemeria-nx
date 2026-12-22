#pragma once

#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

#include <rex/types.h>

#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/guest/guest_memory.h"

namespace renut::gpu::native {

constexpr u32 kTouchFetchBegin = 0x480, kTouchFetchEnd = 0x780, kTouchTailBegin = 0x2780;
constexpr u32 kTouchLines = (d3d::kDeviceSnapshotSize + 63) / 64;
static_assert(kTouchFetchBegin % 64 == 0 && kTouchFetchEnd % 64 == 0 && kTouchTailBegin % 64 == 0);
struct TouchTable {
  uint64_t bit[kTouchLines];
};
constexpr TouchTable MakeTouchTable() {
  TouchTable t{};
  for (u32 line = 0; line < kTouchLines; ++line) {
    const u32 at = line * 64;
    if (at >= kTouchFetchBegin && at < kTouchFetchEnd)
      t.bit[line] = uint64_t(1) << ((at - kTouchFetchBegin) / 64);
    else if (at >= kTouchTailBegin)
      t.bit[line] = uint64_t(1) << ((kTouchFetchEnd - kTouchFetchBegin) / 64 + (at - kTouchTailBegin) / 64);
  }
  return t;
}
inline constexpr TouchTable kTouchTable = MakeTouchTable();
static_assert((kTouchFetchEnd - kTouchFetchBegin) / 64 + (kTouchLines * 64 - kTouchTailBegin) / 64 <= 64);
constexpr uint64_t TouchBit(u32 offset) {
  return offset < kTouchLines * 64 ? kTouchTable.bit[offset >> 6] : 0;
}
constexpr uint64_t TouchBits(u32 offset, u32 size) {
  uint64_t bits = 0;
  for (u32 line = offset >> 6; size && line < kTouchLines && line * 64 < offset + size; ++line)
    bits |= kTouchTable.bit[line];
  return bits;
}

constexpr uint64_t kStateTagChunks = TouchBits(0x2780, 0x300) | TouchBits(0x2DF4, 0x108);
struct FetchTagTable {
  uint64_t chunks[32];
};
constexpr FetchTagTable MakeFetchTagTable() {
  FetchTagTable t{};
  for (u32 n = 0; n < 32; ++n) {
    t.chunks[n] = TouchBits(kTouchFetchBegin + n * 24, 24);
    if (n < d3d::kTextureFetchSlots)
      t.chunks[n] |= TouchBits(d3d::kDeviceOffsetTextures + n * 4, 4);
    t.chunks[n] |= TouchBits(d3d::kDeviceOffsetStreamSources, d3d::kDeviceOffsetTextures - d3d::kDeviceOffsetStreamSources);
  }
  return t;
}
inline constexpr FetchTagTable kFetchTagChunks = MakeFetchTagTable();
static_assert(kTouchFetchBegin + 32 * 24 == kTouchFetchEnd);
inline bool g_tags_narrow = false;
inline uint64_t g_narrow_tags = 0;
inline uint64_t g_narrow_chunks[64] = {};
inline uint64_t TagChunks(uint64_t states, uint64_t fetch, uint64_t misc) {
  uint64_t chunks;
  if (g_tags_narrow && (states & ~g_narrow_tags) == 0 && (misc | (fetch >> 32)) == 0) {
    chunks = 0;
    for (uint64_t bits = states; bits; bits &= bits - 1)
      chunks |= g_narrow_chunks[std::countr_zero(bits)];
  } else {
    chunks = (states | misc | (fetch >> 32)) ? kStateTagChunks : 0;
  }
  for (uint32_t bits = uint32_t(fetch); bits; bits &= bits - 1)
    chunks |= kFetchTagChunks.chunks[31 - std::countr_zero(bits)];
  return chunks;
}

inline bool g_touch_compare = true;
inline bool g_tags_apart = true;

constexpr u32 kTouchSlots = 16, kTouchSinks = 16;
struct alignas(64) TouchSlot {
  uint64_t chunks = 0;
};
inline TouchSlot g_touch[kTouchSlots + kTouchSinks];
inline std::atomic<u32> g_touch_va[kTouchSlots] = {};
constexpr u32 kTouchMapBits = 6;
inline std::atomic<uint64_t> g_touch_map[1u << kTouchMapBits] = {};
constexpr u32 TouchMapIndex(u32 va) {
  return (va * 0x9E3779B1u) >> (32 - kTouchMapBits);
}
[[gnu::noinline, gnu::cold]] u32 TouchSlotSlow(u32 va);
[[gnu::always_inline]] inline u32 TouchSlotOf(u32 va) {
  const uint64_t e = g_touch_map[TouchMapIndex(va)].load(std::memory_order_relaxed);
  if (u32(e >> 32) == va && e)
    return u32(e);
  return TouchSlotSlow(va);
}
void TrackDeviceTouches(u32 va);
inline bool TakeTouches(u32 va, uint64_t *chunks) {
  const u32 slot = TouchSlotOf(va);
  if (slot - 1 >= kTouchSlots - 1)
    return false;
  *chunks = g_touch[slot].chunks;
  g_touch[slot].chunks = 0;
  return true;
}

inline u32 g_chain_tags_apart_slot = ~0u;
inline u32 g_chain_prefetch_slot = ~0u;
inline const u8 *g_chain_shadow = nullptr;

struct SetterLogEntry {
  u16 offset = 0;
  u8 size = 0;
  u8 pad = 0;
  u32 pad2 = 0;
  u64 bytes = 0;
};
constexpr u32 kSetterLogEntries = 256;
struct SetterLog {
  u32 count = 0;
  bool overflow = false;
  SetterLogEntry entry[kSetterLogEntries];
};
inline u32 g_log_slot = ~0u;
inline uint64_t g_log_raw = 0;

struct alignas(64) SetterHot {
  bool on = false;
  bool fixed_states = false;
  bool fixed_samplers = false;
  bool touch_compare = true;
  bool tags_apart = true;
  u32 chain_tags_apart_slot = ~0u;
  u32 chain_prefetch_slot = ~0u;
  u32 log_slot = ~0u;
  const u8 *chain_shadow = nullptr;
  bool dev_on = false;
  u32 dev_va = 0, dev_slot = 0;
  u8 *dev_bytes = nullptr;
};
inline SetterHot g_setter_hot;
inline void SyncSetterHot() {
  SetterHot &h = g_setter_hot;
  h.touch_compare = g_touch_compare;
  h.tags_apart = g_tags_apart;
  h.chain_tags_apart_slot = g_chain_tags_apart_slot;
  h.chain_prefetch_slot = g_chain_prefetch_slot;
  h.log_slot = g_log_slot;
  h.chain_shadow = g_chain_shadow;
}
void RefreshSetterHot();
template <class T>
[[gnu::always_inline]] inline T SetterField(const T &hot, const T &global) {
  const T *p = g_setter_hot.on ? &hot : &global;
  asm("" : "+r"(p));
  return *p;
}
inline void MarkStateTagsWide(u32 device_va) {
  if (!g_tags_narrow) return;
  const u32 slot = TouchSlotOf(device_va);
  g_touch[slot].chunks |= kStateTagChunks;
  if (slot == g_log_slot) g_log_raw |= kStateTagChunks;
}
inline SetterLog g_setter_log;
[[gnu::always_inline]] inline void LogSetterWrite(u32 offset, u32 size, const void *guest_bytes) {
  SetterLog &l = g_setter_log;
  if (l.count < kSetterLogEntries) [[likely]] {
    SetterLogEntry &e = l.entry[l.count++];
    e.offset = u16(offset);
    e.size = u8(size);
    u64 b = 0;
    std::memcpy(&b, guest_bytes, size);
    e.bytes = b;
  } else {
    l.overflow = true;
  }
}

struct Device {
  u32 va = 0;
  u32 slot = 0;
  u8 *bytes = nullptr;

  explicit operator bool() const { return bytes != nullptr; }

  [[gnu::always_inline]] void Touch(u32 offset) const {
    g_touch[slot].chunks |= TouchBit(offset);
    if (slot == SetterField(g_setter_hot.chain_prefetch_slot, g_chain_prefetch_slot))
      __builtin_prefetch(SetterField(g_setter_hot.chain_shadow, g_chain_shadow) + (offset & ~63u));
    if (slot == SetterField(g_setter_hot.log_slot, g_log_slot)) [[unlikely]]
      g_log_raw |= TouchBit(offset);
  }
  [[gnu::always_inline]] void TouchLogged(u32 offset, u32 size) const {
    const uint64_t bits = TouchBit(offset) | TouchBit(offset + size - 1);
    g_touch[slot].chunks |= bits;
    if (slot == SetterField(g_setter_hot.chain_prefetch_slot, g_chain_prefetch_slot))
      __builtin_prefetch(SetterField(g_setter_hot.chain_shadow, g_chain_shadow) + (offset & ~63u));
    if (slot == SetterField(g_setter_hot.log_slot, g_log_slot) && bits) [[unlikely]]
      LogSetterWrite(offset, size, bytes + offset);
  }
  [[gnu::always_inline]] void TouchRange(u32 offset, u32 size) const {
    g_touch[slot].chunks |= TouchBits(offset, size);
    if (slot == SetterField(g_setter_hot.log_slot, g_log_slot)) [[unlikely]]
      g_log_raw |= TouchBits(offset, size);
  }
  [[gnu::always_inline]] void TouchAll() const {
    g_touch[slot].chunks = ~uint64_t(0);
    if (slot == SetterField(g_setter_hot.log_slot, g_log_slot)) [[unlikely]]
      g_log_raw = ~uint64_t(0);
  }
  [[gnu::always_inline]] void TouchTags() const {
    const uint64_t bits = TagChunks(Q(2 * 8), Q(3 * 8), Q(4 * 8));
    g_touch[slot].chunks |= bits;
    if (slot == SetterField(g_setter_hot.log_slot, g_log_slot)) [[unlikely]]
      g_log_raw |= bits;
  }

  [[gnu::always_inline]] u32 W(u32 offset) const { return *reinterpret_cast<const be_u32 *>(bytes + offset); }
  [[gnu::always_inline]] void SetW(u32 offset, u32 value) {
    be_u32 &word = *reinterpret_cast<be_u32 *>(bytes + offset);
    if (u32(word) == value && SetterField(g_setter_hot.touch_compare, g_touch_compare))
      return;
    word = value;
    TouchLogged(offset, 4);
  }
  template <u32 N>
  [[gnu::always_inline]] void SetWordsCompared(u32 offset, const u32 (&value)[N]) {
    static_assert(N >= 1 && N <= 16);
    be_u32 *const word = reinterpret_cast<be_u32 *>(bytes + offset);
    u32 changed = 0;
    for (u32 k = 0; k < N; ++k) {
      if (u32(word[k]) != value[k]) {
        word[k] = value[k];
        changed |= 1u << k;
      }
    }
    if (!changed)
      return;
    const u32 first = offset + 4 * u32(std::countr_zero(changed));
    const u32 last = offset + 4 * u32(31 - std::countl_zero(changed)) + 3;
    g_touch[slot].chunks |= TouchBit(first) | TouchBit(last);
    if (slot == SetterField(g_setter_hot.chain_prefetch_slot, g_chain_prefetch_slot)) {
      __builtin_prefetch(SetterField(g_setter_hot.chain_shadow, g_chain_shadow) + (first & ~63u));
      __builtin_prefetch(SetterField(g_setter_hot.chain_shadow, g_chain_shadow) + (last & ~63u));
    }
  }
  [[gnu::always_inline]] u16 H(u32 offset) const { return *reinterpret_cast<const be_u16 *>(bytes + offset); }
  [[gnu::always_inline]] void SetH(u32 offset, u16 value) {
    be_u16 &half = *reinterpret_cast<be_u16 *>(bytes + offset);
    if (u16(half) == value && SetterField(g_setter_hot.touch_compare, g_touch_compare))
      return;
    half = value;
    TouchLogged(offset, 2);
  }
  [[gnu::always_inline]] u8 B(u32 offset) const { return bytes[offset]; }
  [[gnu::always_inline]] void SetB(u32 offset, u8 value) {
    if (bytes[offset] == value && SetterField(g_setter_hot.touch_compare, g_touch_compare))
      return;
    bytes[offset] = value;
    TouchLogged(offset, 1);
  }
  [[gnu::always_inline]] float F(u32 offset) const { return std::bit_cast<float>(W(offset)); }
  [[gnu::always_inline]] void SetF(u32 offset, float value) { SetW(offset, std::bit_cast<u32>(value)); }
  [[gnu::always_inline]] u64 Q(u32 offset) const { return *reinterpret_cast<const be_u64 *>(bytes + offset); }
  [[gnu::always_inline]] void SetQ(u32 offset, u64 value) {
    be_u64 &quad = *reinterpret_cast<be_u64 *>(bytes + offset);
    if (u64(quad) == value && SetterField(g_setter_hot.touch_compare, g_touch_compare))
      return;
    quad = value;
    TouchLogged(offset, 8);
  }

  [[gnu::always_inline]] u64 Pending(u32 word) const { return Q(word * 8); }
  [[gnu::always_inline]] void SetPending(u32 word, u64 value) { SetQ(word * 8, value); }
  [[gnu::always_inline]] void Dirty(u32 word, u64 bits) {
    if (word >= 2 && SetterField(g_setter_hot.tags_apart, g_tags_apart) &&
        (slot - 1 < kTouchSlots - 1 || slot == SetterField(g_setter_hot.chain_tags_apart_slot, g_chain_tags_apart_slot)))
      return;
    SetPending(word, Pending(word) | bits);
  }
};
static_assert(sizeof(Device) == 16);

[[gnu::always_inline]] inline Device DeviceAt(u32 va) {
  const SetterHot &h = g_setter_hot;
  if (h.dev_on && va == h.dev_va && va) [[likely]]
    return Device{va, h.dev_slot, h.dev_bytes};
  return Device{va, TouchSlotOf(va), GuestPtr<u8>(va)};
}

constexpr u32 FieldMask(u32 shift, u32 width) {
  return (width >= 32 ? ~0u : ((1u << width) - 1)) << shift;
}
constexpr u32 Insert(u32 word, u32 value, u32 shift, u32 width) {
  const u32 mask = FieldMask(shift, width);
  return (word & ~mask) | ((value << shift) & mask);
}
constexpr u32 Extract(u32 word, u32 shift, u32 width) {
  return (word >> shift) & FieldMask(0, width);
}

constexpr u32 GpuAddress(u32 cpu_address) {
  return (cpu_address & 0x1FFFFFFFu) + (((cpu_address >> 20) + 0x200u) & 0x1000u);
}

inline i32 TruncateToI32(double value) {
  if (std::isnan(value))
    return std::numeric_limits<i32>::min();
  if (value >= 2147483647.0)
    return std::numeric_limits<i32>::max();
  if (value <= -2147483648.0)
    return std::numeric_limits<i32>::min();
  return static_cast<i32>(value);
}
inline i64 TruncateToI64(double value) {
  if (std::isnan(value))
    return std::numeric_limits<i64>::min();
  if (value >= 9223372036854775807.0)
    return std::numeric_limits<i64>::max();
  if (value <= -9223372036854775808.0)
    return std::numeric_limits<i64>::min();
  return static_cast<i64>(value);
}

namespace off {
constexpr u32 Ring = 0x30;
constexpr u32 RingLimit = 0x34;
constexpr u32 RingGuarantee = 0x38;
constexpr u32 PredicatedPending2 = 0x28;
constexpr u32 SetRenderStateCall = 0x40;
constexpr u32 SetSamplerStateCall = 0x1D4;
constexpr u32 GetRenderStateCall = 0x224;
constexpr u32 GetSamplerStateCall = 0x3B8;
constexpr u32 TextureFetch = 0x480;
constexpr u32 VertexFetch = 0x6F0;
constexpr u32 SurfaceInfo = 0x2880;
constexpr u32 Color0Info = 0x2884;
constexpr u32 DepthInfo = 0x2888;
constexpr u32 WindowOffset = 0x28C0;
constexpr u32 WindowScissorTL = 0x28C4;
constexpr u32 WindowScissorBR = 0x28C8;
constexpr u32 ColorMask = 0x28DC;
constexpr u32 DepthControl = 0x2934;
constexpr u32 BlendControl0 = 0x2938;
constexpr u32 ColorControl = 0x293C;
constexpr u32 HiControl = 0x2940;
constexpr u32 ClipControl = 0x2944;
constexpr u32 ModeControl = 0x2948;
constexpr u32 BlendControl1 = 0x2958;
constexpr u32 BlendControl2 = 0x295C;
constexpr u32 BlendControl3 = 0x2960;
constexpr u32 FenceCompletion = 0x2A90;
constexpr u32 FenceTag = 0x2A9C;
constexpr u32 FenceNoWrite = 0x540C;
constexpr u32 FenceRingBits = 0x3A38;
static_assert(FenceNoWrite % 4 == 0 && FenceRingBits % 4 == 0, "SetFence reads them as words");
constexpr u32 CommandBufferTagMask = 0x2AA0;
constexpr u32 TilePredication = 0x2AB4;
constexpr u32 RunPredication = 0x2AB8;
constexpr u32 Flags = 0x2ABC;
constexpr u32 Flags1 = 0x2ABD;
constexpr u32 Flags2 = 0x2ABE;
constexpr u32 Flags3 = 0x2ABF;
constexpr u32 ScissorRect = 0x317C;
constexpr u32 IndexBuffer = 0x308C;
constexpr u32 RenderTargets = 0x3090;
constexpr u32 DepthStencil = 0x30A0;
constexpr u32 StreamSources = 0x30A4;
constexpr u32 StreamStrides = 0x30E8;
constexpr u32 Textures = 0x30F8;
constexpr u32 Predication = 0x319C;
constexpr u32 RunPredicationState = 0x31A0;
constexpr u32 PredicationSet = 0x31A4;
constexpr u32 TilingSurfaces = 0x31B0;
constexpr u32 TileCount = 0x31C4;
constexpr u32 TileRects = 0x31C8;
constexpr u32 TileOrigins = 0x32B8;
constexpr u32 TilingExtent = 0x3374;
constexpr u32 CommandBuffer = 0x34BC;
constexpr u32 SideBuffer = 0x4148;
constexpr u32 AutoDepthStencil = 0x39D8;
constexpr u32 AutoFrontBuffer = 0x39DC;
constexpr u32 AutoBackBuffer = 0x39E0;
}

static_assert(off::Ring == offsetof(d3d::Device, m_pRing));
static_assert(off::FenceTag == d3d::kDeviceOffsetFenceTag);
static_assert(off::Flags1 == d3d::kDeviceOffsetSwapFlags);
static_assert(off::IndexBuffer == d3d::kDeviceOffsetIndexBuffer);
static_assert(off::RenderTargets == d3d::kDeviceOffsetRenderTargets);
static_assert(off::DepthStencil == d3d::kDeviceOffsetDepthStencil);
static_assert(off::StreamSources == d3d::kDeviceOffsetStreamSources);
static_assert(off::StreamStrides == d3d::kDeviceOffsetStreamStrides);
static_assert(off::Textures == d3d::kDeviceOffsetTextures);
static_assert(off::Predication == d3d::kDeviceOffsetPredication);
static_assert(off::CommandBuffer == d3d::kDeviceOffsetCommandBuffer);

constexpr u8 kFlagsNoHardware = 0x80;
constexpr u8 kFlags1ImmediateFences = 0x02;

void RewindRing(Device device);
u32 KickOff(u32 device_va);
void BlockOnFence(u32 device_va, u32 fence);
u32 GlobalDevice();
void Swap(u32 device_va, u32 front_buffer, u32 parameters);
void SetFence(u32 device_va);

u32 CreateSurface(u32 width, u32 height, u32 format, u32 multisample, u32 parameters_va);
u32 AddRefResource(u32 resource);

void SetRenderState(Device device, u32 state, u32 value);
void SetSamplerState(Device device, u32 sampler, u32 state, u32 value);
template <u32 State>
void SetRenderStateFixed(Device device, u32 value);
template <u32 State>
void SetSamplerStateFixed(Device device, u32 sampler, u32 value);
u32 GetRenderState(Device device, u32 state);
u32 GetSamplerState(Device device, u32 sampler, u32 state);
void InitializeStateTables(Device device);
void SetTexture(Device device, u32 sampler, u32 texture);
void SetStreamSource(Device device, u32 stream, u32 vertex_buffer, u32 offset, u32 stride);
void SetIndices(Device device, u32 index_buffer);
void SetVertexDeclaration(Device device, u32 declaration);
void SetVertexShader(Device device, u32 shader);
void SetPixelShader(Device device, u32 shader);
void SetViewport(Device device, float x, float y, float width, float height, float min_z,
                 float max_z);
void SetViewport(Device device, u32 viewport_va);
void SetScissorRect(Device device, i32 left, i32 top, i32 right, i32 bottom);
void SetRenderTarget(Device device, u32 index, u32 surface);
void SetDepthStencilSurface(Device device, u32 surface);
void SetSurfaceInfo(Device device, u32 surface);
void SetPredication(Device device, u32 mask);
void SetCommandBufferPredication(Device device, u32 tile_predication, u32 run_predication);
void SetShaderGPRAllocation(Device device, u32 flags, u32 vertex_count, u32 pixel_count);
void CleanupGprAllocationSetup(Device device);
void SetScreenExtentQueryMode(Device device, u32 mode);
void UnsetAll(Device device);
void ResetAllState(Device device);
void UpdateTilePredicated(Device device);
bool TilingBoundSurfaces(Device device);
void TagResourceFence(Device device, u32 resource, bool read_fence);
void HeaderSeqFrame();
void InvalidateConstants(Device device);
void InvalidateConstantsAndWait(Device device);

struct Rect {
  i32 x1, y1, x2, y2;
};
void Clear(Device device, u32 flags, const Rect *rect);
void Resolve(Device device, u32 flags, u32 dest_texture, float clear_z, u32 clear_stencil,
             u32 parameters);
void BeginExport(Device device, u32 index, u32 resource, u32 flags);
void EndExport(Device device, u32 index, u32 resource, u32 flags);

u32 QueryBlockPhysical(u32 pointer);
bool AnswerOcclusionQuery(u32 query);
void NoteOcclusionIssue(u32 query, u32 flags);
enum OcclusionAnswer : int {
  kOcclusionOff = -3,
  kOcclusionStale = -2,
  kOcclusionNever = -1,
  kOcclusionPending = 0,
  kOcclusionIn = 1,
};
int OcclusionLatest(u32 query, u32 &samples);
bool RealOcclusionOn();
void OcclusionExcludeBeginLocked();
void OcclusionExcludeEndLocked();

}
