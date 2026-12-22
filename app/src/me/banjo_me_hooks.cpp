#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc.h>

#include "me/banjo_d3d_census.h"
#include "me/banjo_d3d_native.h"
#include "me/banjo_d3d_clear.h"
#include "me/banjo_d3d_locks.h"
#include "me/me_native_system.h"
#include "renut_engine/gpu/banjo_renut_select.h"
#include "renut_engine/gpu/banjo_shared_hooks.h"

std::atomic<uint64_t> g_banjo_game_frames{0};

namespace {

inline uint32_t Load32(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  return __builtin_bswap32(v);
}

void ReportFrameRate(std::chrono::steady_clock::time_point now) {
  static auto last = now;
  static uint64_t last_frames = 0;
  const uint64_t frames = g_banjo_game_frames.load(std::memory_order_relaxed);
  const double seconds = std::chrono::duration<double>(now - last).count();
  if (seconds > 0.0)
    REXLOG_INFO("[frames] {} game frames in {:.1f} s: {:.2f} fps ({} renderer)", frames - last_frames, seconds,
                double(frames - last_frames) / seconds, ::banjo::renut_gpu::Active() ? "Renut's" : "banjo-nx's");
  last = now;
  last_frames = frames;
}

constexpr uint32_t kDeviceVertexShader = 12696;
constexpr uint32_t kDevicePixelShader = 12692;

}

REX_EXTERN(__imp__sub_821FAF10);
REX_HOOK_RAW(sub_821FAF10) {
  BANJO_RENUT_YIELD(sub_821FAF10)
  const uint32_t device = ctx.r3.u32;
  if (device >= 0x40000000 && device < 0x7F000000) {
    me::native::NoteShaderObject(base, Load32(base, device + kDeviceVertexShader), true);
    me::native::NoteShaderObject(base, Load32(base, device + kDevicePixelShader), false);
  }
  if (banjo::d3d::CensusOn()) [[unlikely]] {
    banjo::d3d::CensusEnter(0x821FAF10u, ctx.r3.u32, base);
    __imp__sub_821FAF10(ctx, base);
    banjo::d3d::CensusLeave(base);
    return;
  }
  __imp__sub_821FAF10(ctx, base);
}

REX_EXTERN(__imp__sub_821FB880);
REX_HOOK_RAW(sub_821FB880) {
  BANJO_RENUT_YIELD_SHARED(sub_821FB880)
  if (banjo::d3d::CensusOn()) [[unlikely]] {
    banjo::d3d::NoteDraw(base, ctx.r3.u32, 1, ctx.r6.u32);
    banjo::d3d::CensusEnter(0x821FB880u, ctx.r3.u32, base);
    __imp__sub_821FB880(ctx, base);
    banjo::d3d::CensusLeave(base);
    return;
  }
  uint32_t& depth = ctx.host_counters[me::native::kRecordDepthSlot];
  auto direct = me::native::BeginDrawDirect(base, ctx.r3.u32, depth, 0x821FB880u);
  me::native::NoteDrawCall(base, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32);
  if (!banjo::d3d::NativeDraw<false>(ctx, base, direct.ops.begin ? &direct.ops : nullptr)) {
    direct.ops.cur = nullptr;
    __imp__sub_821FB880(ctx, base);
  }
  me::native::EndDrawDirect(base, direct, depth);
}

REX_EXTERN(__imp__sub_8263F358);
REX_HOOK_RAW(sub_8263F358) {
  BANJO_RENUT_YIELD_SHARED(sub_8263F358)
  if (banjo::d3d::CensusOn()) [[unlikely]] {
    banjo::d3d::NoteDraw(base, ctx.r3.u32, 0, ctx.r7.u32);
    banjo::d3d::CensusEnter(0x8263F358u, ctx.r3.u32, base);
    __imp__sub_8263F358(ctx, base);
    banjo::d3d::CensusLeave(base);
    return;
  }
  uint32_t& depth = ctx.host_counters[me::native::kRecordDepthSlot];
  auto direct = me::native::BeginDrawDirect(base, ctx.r3.u32, depth, 0x8263F358u);
  me::native::NoteDrawCall(base, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32);
  if (!banjo::d3d::NativeDraw<true>(ctx, base, direct.ops.begin ? &direct.ops : nullptr)) {
    direct.ops.cur = nullptr;
    __imp__sub_8263F358(ctx, base);
  }
  me::native::EndDrawDirect(base, direct, depth);
}

REX_EXTERN(__imp__sub_821FD698);
REX_HOOK_RAW(sub_821FD698) {
  BANJO_RENUT_YIELD_SHARED(sub_821FD698)
  if (banjo::d3d::CensusOn()) [[unlikely]] {
    banjo::d3d::NoteDraw(base, ctx.r3.u32, 2, ctx.r5.u32);
    banjo::d3d::CensusEnter(0x821FD698u, ctx.r3.u32, base);
    __imp__sub_821FD698(ctx, base);
    banjo::d3d::CensusLeave(base);
    return;
  }
  uint32_t& depth = ctx.host_counters[me::native::kRecordDepthSlot];
  auto direct = me::native::BeginDrawDirect(base, ctx.r3.u32, depth, 0x821FD698u);
  direct.ops = {};
  me::native::NoteDrawCall(base, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32);
  __imp__sub_821FD698(ctx, base);
  me::native::EndDrawDirect(base, direct, depth);
}

REX_EXTERN(__imp__sub_821F2750);
REX_HOOK_RAW(sub_821F2750) {
  BANJO_RENUT_YIELD(sub_821F2750)
  const uint32_t device = ctx.r3.u32;
  const bool marked = banjo::d3d::clear::Begin(ctx, base);
  __imp__sub_821F2750(ctx, base);
  if (marked) banjo::d3d::clear::End(device, base);
}

REX_EXTERN(__imp__sub_821FC7A0);
REX_HOOK_RAW(sub_821FC7A0) {
  BANJO_RENUT_YIELD_SHARED(sub_821FC7A0)
  const uint32_t device = ctx.r3.u32;
  uint32_t& depth = ctx.host_counters[me::native::kRecordDepthSlot];
  const auto record = me::native::BeginWriterDirect(base, device, depth, 0x821FC7A0u);
  const bool marked = banjo::d3d::clear::ResolveBegin(ctx, base);
  __imp__sub_821FC7A0(ctx, base);
  if (marked) banjo::d3d::clear::ResolveEnd(device, base);
  me::native::EndDrawDirect(base, record, depth);
}

REX_EXTERN(__imp__sub_8263D5E8);
REX_HOOK_RAW(sub_8263D5E8) {
  BANJO_RENUT_YIELD_SHARED(sub_8263D5E8)
  const uint32_t vb = ctx.r3.u32;
  if (vb >= 0x10000u && vb < 0xFFFFFF00u) {
    const uint8_t* h = base + vb + (vb >= 0xE0000000u ? ::banjo::hot::PhysOff(vb) : 0u);
    banjo::d3d::locks::Mark(Load32(h, 24) & ~3u, Load32(h, 28) & 0x03FFFFFCu);
  }
  __imp__sub_8263D5E8(ctx, base);
}
REX_EXTERN(__imp__sub_8263D6F8);
REX_HOOK_RAW(sub_8263D6F8) {
  BANJO_RENUT_YIELD_SHARED(sub_8263D6F8)
  const uint32_t ib = ctx.r3.u32;
  if (ib >= 0x10000u && ib < 0xFFFFFF00u) {
    const uint8_t* h = base + ib + (ib >= 0xE0000000u ? ::banjo::hot::PhysOff(ib) : 0u);
    banjo::d3d::locks::Mark(Load32(h, 24), std::min<uint32_t>(Load32(h, 28) & 0x03FFFFFFu, 64u << 20));
  }
  __imp__sub_8263D6F8(ctx, base);
}

REX_EXTERN(__imp__sub_822554F8);
REX_HOOK_RAW(sub_822554F8) {
  if (::banjo::renut_gpu::Active()) {
    renut_native_sub_822554F8(ctx, base);
    g_banjo_game_frames.fetch_add(1, std::memory_order_relaxed);
    static auto last_report = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    if (now - last_report >= std::chrono::seconds(10)) {
      last_report = now;
      ReportFrameRate(now);
    }
    return;
  }
  if (banjo::d3d::CensusOn()) [[unlikely]] {
    banjo::d3d::CensusEnter(0x822554F8u, ctx.r3.u32, base);
    __imp__sub_822554F8(ctx, base);
    banjo::d3d::CensusLeave(base);
    g_banjo_game_frames.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  me::native::NoteMainDevice(ctx.r3.u32);
  uint32_t& depth = ctx.host_counters[me::native::kRecordDepthSlot];
  const auto record = me::native::BeginWriterDirect(base, ctx.r3.u32, depth, 0x822554F8u);
  __imp__sub_822554F8(ctx, base);
  me::native::EndDrawDirect(base, record, depth);
  g_banjo_game_frames.fetch_add(1, std::memory_order_relaxed);
  static auto last_report = std::chrono::steady_clock::now();
  const auto now = std::chrono::steady_clock::now();
  if (now - last_report >= std::chrono::seconds(10)) {
    last_report = now;
    banjo::d3d::NativeReport();
    banjo::d3d::clear::Report();
    ReportFrameRate(now);
  }
}

REX_EXTERN(__imp__sub_821DFFF0);
REX_HOOK_RAW(sub_821DFFF0) {
  BANJO_RENUT_YIELD_SHARED(sub_821DFFF0)
  const uint32_t device = ctx.r3.u32;
  const uint32_t old_end = device >= 0x40000000u && device < 0x7F000000u ? Load32(base, device + 48) : 0;
  __imp__sub_821DFFF0(ctx, base);
  me::native::NoteSegmentSwitch(base, device, ctx.host_counters[me::native::kRecordDepthSlot], old_end);
}

REX_EXTERN(__imp__sub_821DF948);
REX_HOOK_RAW(sub_821DF948) {
  BANJO_RENUT_YIELD(sub_821DF948)
  const bool noted = me::native::KickBegin(base, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32);
  __imp__sub_821DF948(ctx, base);
  if (noted) me::native::KickEnd();
}
REX_EXTERN(__imp__sub_8263FD60);
REX_HOOK_RAW(sub_8263FD60) {
  BANJO_RENUT_YIELD(sub_8263FD60)
  me::native::RingWords(base, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32);
  __imp__sub_8263FD60(ctx, base);
}

#define BANJO_D3D_RECORD_HOOK(ADDR) BANJO_D3D_RECORD_HOOK_WITH(ADDR, BANJO_RENUT_YIELD(sub_##ADDR))
#define BANJO_D3D_RECORD_HOOK_SHARED(ADDR) BANJO_D3D_RECORD_HOOK_WITH(ADDR, BANJO_RENUT_YIELD_SHARED(sub_##ADDR))
#define BANJO_D3D_RECORD_HOOK_WITH(ADDR, YIELD)                                             \
  REX_EXTERN(__imp__sub_##ADDR);                                                            \
  REX_HOOK_RAW(sub_##ADDR) {                                                                \
    YIELD                                                                                   \
    if (banjo::d3d::CensusOn()) [[unlikely]] {                                              \
      banjo::d3d::CensusEnter(0x##ADDR##u, ctx.r3.u32, base);                               \
      __imp__sub_##ADDR(ctx, base);                                                         \
      banjo::d3d::CensusLeave(base);                                                        \
      return;                                                                               \
    }                                                                                       \
    uint32_t& depth = ctx.host_counters[me::native::kRecordDepthSlot];                     \
    const auto record = me::native::BeginWriterDirect(base, ctx.r3.u32, depth, 0x##ADDR##u); \
    __imp__sub_##ADDR(ctx, base);                                                           \
    me::native::EndDrawDirect(base, record, depth);                                         \
  }
#if __has_include("me/banjo_d3d_record_hooks.inc")
#include "me/banjo_d3d_record_hooks.inc"
#endif

#if __has_include("me/census/banjo_d3d_census_hooks.inc")
#include "me/census/banjo_d3d_census_hooks.inc"
#endif
