#include "renut_engine/gpu/backend/queued.h"
#include <rex/latched_switch.h>
#include "renut_engine/gpu/host_batch.h"
#include "renut_engine/gpu/ssasr_host50.h"
#include "renut_engine/gpu/backend/latched_switch.h"
#include "renut_engine/gpu/backend/delta_layout_guard.h"
#include "renut_engine/gpu/backend/marked_compare_rule.h"
#include "renut_engine/gpu/render/draw.h"

#include <algorithm>
#include <array>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <thread>
#include <chrono>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <rex/cvar.h>

#include "renut_engine/gpu/guest/callbacks.h"
#include "renut_engine/gpu/guest/guest_records.h"
#include "renut_engine/gpu/guest/resources.h"
#include "renut_engine/gpu/shaders/shader_cache.h"
#include "renut_engine/gpu/guest/command_buffers.h"
#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/d3d/d3d_native.h"
#include "renut_engine/gpu/guest/guest_memory.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/render/surfaces.h"
#include "renut_engine/gpu/render/texture_layout.h"
#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/line_compare.h"

REXCVAR_DECLARE(bool, blur_renut_flush_fast_local);
REXCVAR_DECLARE(bool, banjo_renut_host_packets);

REXCVAR_DEFINE_BOOL(banjo_renut_snapshot_deltas, true, "Banjo/Enhancements",
                    "Renut's renderer: a draw keeps what changed in the device since the device's previous draw (its "
                    "64-byte chunks that differ, and the float constant groups the game marked dirty) instead of a "
                    "copy of the device's first 12,712 bytes (N&B's; SA2 13,088); the render thread rebuilds the device from them. Off: "
                    "the whole copy for every draw")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_snapshot_deltas_constants, true, "Banjo/Enhancements",
                    "Renut's renderer (banjo_renut_snapshot_deltas): the chain's draws tell the constant uploads which "
                    "float constant groups changed since the previous draw, so only those are compared with what the "
                    "GPU holds (as a recorded command buffer's replayed draws do); a frame's first draw compares them "
                    "all. Off: every draw compares every group its shaders read")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_capture_batches, true, "Banjo/Enhancements",
                    "Renut's renderer (with banjo_renut_capture_pool): the game thread takes its draws' captures from "
                    "the pool, and the render thread gives them back, 32 at a time instead of one lock of the pool's "
                    "per draw on each thread. Off: one at a time")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(deadpool_capture_binding_reset, true, "Banjo/Enhancements",
                    "deadpool-nx (a fix): a capture given back to the pool forgets its shader binding (halo3-nx's "
                    "banjo_renut_recorded_binds), so one given back without being drawn (a deferred draw replaced before "
                    "its flush, a tile twin's) cannot apply that binding at the next draw, clear or resolve made from it. "
                    "A drawn capture's binding is 0 already. false: kept, the base's")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_small_captures, true, "Banjo/Enhancements",
                    "Renut's renderer (banjo_renut_capture_pool): a delta is written into the chain's own scratch and "
                    "copied into its capture at its size (about 250 bytes), instead of into the capture's 12.9 KB "
                    "storage (zero-filled when the capture was made), and the pool keeps up to 8,192 captures or 32 MB "
                    "instead of 2,048. Bangai-O's missile storms queue ~4,250 draws a frame: past 2,048 the pool deleted "
                    "and made again ~2,200 captures a frame. Same data. In-run A/B target 82 (70 in bangaio-nx)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_delta_masks, true, "Banjo/Enhancements",
                    "Renut's renderer on the Switch (banjo_renut_snapshot_deltas): the game thread finds a draw's "
                    "changed device chunks with one NEON reduction per four chunks of a run (the 40 compared chunks are "
                    "three runs), then visits only those (1.1 a draw), instead of a reduction, a move to a register and "
                    "a branch per chunk (65 % of CaptureDelta, 18 % of the game thread in the v4 console storm). The "
                    "same chunks. In-run A/B target 81 (73 in bangaio-nx)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(deadpool_delta_copies, true, "Banjo/Enhancements",
                    "deadpool-nx (exact): a delta's short chunk is copied as fixed-size overlapping copies and its "
                    "constant groups 64 bytes at a time (inline, not a call of the run's size), on the game thread and "
                    "the render thread; PrefetchDeltaLines (banjo_renut_delta_prefetch) primes one line in four of the "
                    "guest device's compared runs and none of the shadow, and only when the chain is on this device. "
                    "The same bytes. false: the base's copies and prefetches")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(renut_delta_layout_guard, 256, "Banjo/Enhancements",
                     "The delta chain's float constant layout guard: every Nth capture (1-65536) checks that each "
                     "constant group whose bytes changed was marked dirty (an 8 KB compare and copy a look); one that was "
                     "not means the constants are not where d3d.h's Device puts them for this game's XDK: logged, and "
                     "the marked deltas and group copies turned off. 0: off (once a port's layout is known right)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(renut_delta_layout_guard_looks, 1024, "Banjo/Enhancements",
                     "With renut_delta_layout_guard: the clean looks (with changed groups seen) after which it stops "
                     "looking for the rest of the run (1024 at 256: about 262,000 captures). 0: it looks all run")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_delta_prefetch, true, "Banjo/Enhancements",
                    "Renut's renderer (banjo_renut_snapshot_deltas): a queued draw first asks for the device and shadow "
                    "lines its delta compares (80 lines), so that their cache misses overlap each other and the draw's "
                    "other work instead of stalling the compare (CaptureDelta's samples were its loads in the v5 console "
                    "storm). A hint only: the same data. In-run A/B target 84 (74 in bangaio-nx)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_immediate_packet_keys, false, "Renut",
                    "Renut's renderer (with banjo_renut_host_packets on): the immediate draws of the delta chain get a "
                    "host-packet key too, made on the render thread as it applies each draw's delta (only the changed "
                    "chunks that hold a packet word are hashed), so a draw whose shaders, declaration, targets, packets, "
                    "bools and predication words were seen before takes their derived answers instead of deriving them "
                    "again. The recorded command buffers' keys were the only ones before, so a game drawing immediately "
                    "(PGR4: every draw) never used a packet. Exact: the same words as those keys. In-run A/B target 478")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_deferred_narrow, true, "Banjo/Enhancements",
                    "Renut's renderer: a Begin*Vertices draw's device capture copies of the float constants only the "
                    "registers its vertex and pixel shaders read (their cache entries' masks; the whole device when a "
                    "shader has none). Exact: the render thread reads no other register of that capture. Off: the "
                    "whole device, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_deferred_narrow_groups, true, "Banjo/Enhancements",
                    "banjo_renut_deferred_narrow (blur-nx #53): the float constants copied by the 64-byte groups "
                    "(four registers) the shaders read, not up to their highest register. Exact either way")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_deferred_narrow_poison, false, "Banjo/Debug",
                    "banjo_renut_deferred_narrow's check: the float constant registers a narrowed capture leaves out "
                    "are filled with NaNs (a render path that read them would draw visibly wrong)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_snapshot_deltas_narrow, true, "Banjo/Enhancements",
                    "Renut's renderer (banjo_renut_snapshot_deltas): the game thread compares only the device chunks the "
                    "render thread reads (39 of 71 in N&B, 40 of 77 in SA2: not the dirty masks, ring pointers and call tables before the fetch "
                    "constants, nor the private words, 10880-11775 in N&B (SA2 11008-12223), which only the hooks use on the live "
                    "device). SA2's second console run: comparing all of them was 9 % of its game thread. Off: all")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_neon_compare, true, "Banjo/Enhancements",
                    "Renut's renderer on the Switch: the device chunks of the delta chain and the pushed shared "
                    "constants' lines are compared 64 bytes at a time with NEON (four 128-bit loads a side) instead of "
                    "eight 64-bit words, which GCC left scalar. Off: the 64-bit words")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(renut_capture_pool_count, 8192, "Renut",
                     "Renut's renderer, without banjo_renut_small_captures: how many queued draws' captures the pool keeps for "
                     "later (2,048 before: a game that draws more a frame had the rest deleted by the render thread and made "
                     "again by its own, every frame). Past 2,048 only while ssasr_capture_pool_mb has room")
    .range(2048, 16384)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(ssasr_capture_pool_mb, 64, "Banjo/Enhancements",
                     "The capture pool's byte cap in MB (8-512): 64 (the user's default, 2026-11-27; 32 before); ssasr-nx "
                     "uses 96 (its census: the pool's churn gone). Check the game's heap headroom first (ssasr_renut_host50_census's capture pool line)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_snapshot_deltas_verify, false, "Banjo/Enhancements",
                    "Tests (banjo_renut_snapshot_deltas): every draw also keeps the whole copy, and the render thread "
                    "counts the draws whose rebuilt device differs from it in any byte (the 10 s \"[renut] device "
                    "snapshots\" line)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(ssasr_renut_host50_always_compare, "", "Banjo/Enhancements",
                      "ssasr_renut_host50 #2 (the marked deltas): device chunk offsets compared at every delta, as "
                      "\"0x3140,0x3180\" (Theft4-NX's GTA IV): the chunks a game changes with no mark, which the sparse "
                      "check would otherwise find and turn the marked compare off for the run. Empty: none")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(ssasr_renut_host50_learn_chunks, 0, "Banjo/Enhancements",
                     "ssasr_renut_host50 #2 (the marked deltas): a chunk the sparse check finds changed with no mark "
                     "joins the chunks compared at every delta, up to this many, instead of turning the marked compare "
                     "off for the run (past that many: off, as before). Each new such chunk can be a delta behind for up "
                     "to ssasr_renut_host50_mark_check deltas before it is found, so 0 (off) by default: a port that loses "
                     "its marked compare to a few chunks (the warning names them) lists them in "
                     "ssasr_renut_host50_always_compare first")
    .range(0, 16)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_deferred_chain, false, "Banjo/Enhancements",
                    "Renut's renderer (banjo_renut_snapshot_deltas): a Begin*Vertices draw joins the delta chain too "
                    "instead of a whole device copy (made under the chain's lock and queued under it by the next hook's "
                    "FlushDeferredVertices, before any other draw of the device). OFF by default since package 36q: the "
                    "chain is one for every device, and N&B draws on two (from two threads): a draw of the other device "
                    "made and queued between a Begin*Vertices delta and its queueing puts that delta on the wrong device "
                    "(emulator hangs in 4 of 8 runs with it on, 0 before). Off: a whole copy, as sa2-nx has it. blur-nx (2026-11-13, "
                    "#51): while a Begin*Vertices delta waits for its vertices, a draw of any other device is a whole "
                    "capture outside the chain, so two devices keep the chain's order (Blur draws on one)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu {

namespace {

enum class SnapshotKind : u8 { Whole, Rebase, Delta };

struct DrawCapture {
  std::vector<u8> state;
  DrawCall call;
  u32 binding = 0;
  SnapshotKind snapshot = SnapshotKind::Whole;
  bool narrowed = false;
  bool staged = false;
  bool big = false;
  bool measured = false;
  u32 held = 0;
  u32 delta_bytes = 0;
  std::vector<u8> vertices, indices;
  std::unique_ptr<u8[]> narrow;
  StackHeaderSet stack_headers;
  std::vector<u8> verify;
  u32 flags = 0;
  bool has_rect = false, has_color = false, has_dest_format = false;
  ClearRect rect{};
  float color[4] = {};
  float depth = 0.0f;
  u32 stencil = 0;
  u32 dest_texture_va = 0, dest_level = 0, dest_slice = 0;
  i32 dest_x = 0, dest_y = 0;
  d3d::TextureFetchConstant dest_format{};
  u32 resolve_targets[kResolveTargetWords] = {};
  float clear_viewport[4] = {};
  const ShaderCacheEntry *narrow_vs = nullptr;
  const ShaderCacheEntry *narrow_ps = nullptr;
  u32 staged_va = 0;
};

bool CaptureBatchesOn();
bool GiveBatchBigOn();
bool SmallCapturesOn();
bool DeltasVerifyOn();

std::atomic<uint64_t> g_pool_new{0}, g_pool_deleted{0};
inline bool BindingResetOn() {
  static std::atomic<int8_t> latch{0};
  return ::banjo::renut_gpu::DrawSwitchValue(::banjo::renut_gpu::kDsBindingReset, [] {
    return ::rex::LatchedFlag(latch, [] { return bool(REXCVAR_GET(deadpool_capture_binding_reset)); });
  });
}
REXCVAR_DEFINE_BOOL(renut_capture_give_readonly, true, "Renut",
                    "Renut's renderer: the render thread writes nothing into a capture it gives back to the pool (the "
                    "game thread clears its binding and measured flag when it takes it again). The same values. "
                    "In-run A/B 520")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
RENUT_SWITCH_HOT(GiveReadonlyOn, ::banjo::renut_gpu::kDsGiveReadonly)
bool GiveReadonlyOn_slow_() {
  static const bool on = REXCVAR_GET(renut_capture_give_readonly);
  return ::banjo::renut_gpu::DrawSwitchFill(::banjo::renut_gpu::kDsGiveReadonly, on && banjo::renut_gpu::g_ab_off_plain != 520);
}
struct GiveHint {
  u32 held;
  bool measured, big;
};
REXCVAR_DEFINE_INT32(renut_capture_reuse_older, 0, "Renut",
                     "Renut's renderer: the game thread's captures are taken this many captures before the end of the "
                     "pool's free list (not the ones the render thread gave back last, still in its core's cache). 0: "
                     "from the end, as before. In-run A/B 604 (its off half: 0) and 605 (128)")
    .range(0, 4096)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
size_t CaptureReuseOlder() {
  static const size_t v = size_t(REXCVAR_GET(renut_capture_reuse_older));
  const int ab = banjo::renut_gpu::g_ab_off_plain;
  return ab == 604 ? 0 : ab == 605 ? std::min<size_t>(v, 128) : v;
}
class CapturePool {
public:
  static void Measure(DrawCapture &c) {
    if (banjo::renut_gpu::g_ab_off_plain == 245) [[unlikely]]
      return;
    c.held = HeldBytes(c);
    c.big = IsBig(c);
    c.measured = true;
  }
  CapturePool() {
    free_.reserve(kMaxFreeSmall);
    free_held_.reserve(kMaxFreeSmall);
    big_.reserve(kMaxFreeSmall);
    big_held_.reserve(kMaxFreeSmall);
  }

  enum class BigNeed { kAny, kState, kVertices };
  DrawCapture *TakeBig(BigNeed need = BigNeed::kAny) {
    if (::ssasr::host50::On(::ssasr::host50::N(23))) {
      std::lock_guard lock(mutex_);
      if (!big_.empty()) {
        if (need != BigNeed::kAny) {
          const size_t last = big_.size() - 1;
          for (size_t k = 0, i = big_.size(); k < 8 && i > 0; ++k) {
            --i;
            const DrawCapture &c = *big_[i];
            if (need == BigNeed::kState ? c.state.capacity() >= d3d::kDeviceSnapshotSize
                                        : c.vertices.capacity() >= 4096) {
              if (i != last) {
                std::swap(big_[i], big_[last]);
                std::swap(big_held_[i], big_held_[last]);
              }
              break;
            }
          }
        }
        DrawCapture *capture = big_.back();
        big_.pop_back();
        DropHeldLocked(big_held_, 1);
        Fresh(*capture);
        return capture;
      }
    }
    return Take();
  }

  void PrefetchNextStateForWrite(size_t bytes) {
    if (chain_taken_.empty())
      return;
    const DrawCapture *next = chain_taken_.back();
    const u8 *data = next->state.data();
    const size_t n = std::min(bytes, next->state.capacity());
    for (size_t off = 0; off < n; off += 64)
      __builtin_prefetch(data + off, 1, 3);
  }
  DrawCapture *Take(bool chain_locked = false) {
    if (CaptureBatchesOn() && chain_locked) {
      std::vector<DrawCapture *> &taken = chain_taken_;
      if (taken.empty()) {
        const size_t older = CaptureReuseOlder();
        std::lock_guard lock(mutex_);
        const size_t n = std::min(kBatch, free_.size());
        if (older == 0 || free_.size() == n) {
          taken.assign(free_.end() - std::ptrdiff_t(n), free_.end());
          free_.resize(free_.size() - n);
          DropHeldLocked(free_held_, n);
        } else {
          const size_t start = free_.size() - n - std::min(older, free_.size() - n);
          const auto at = free_.begin() + std::ptrdiff_t(start);
          taken.assign(at, at + std::ptrdiff_t(n));
          free_.erase(at, at + std::ptrdiff_t(n));
          DropHeldRangeLocked(free_held_, start, n);
        }
        if (n == 0 && !big_.empty()) {
          const size_t m = std::min(kBatch, big_.size());
          taken.assign(big_.end() - std::ptrdiff_t(m), big_.end());
          big_.resize(big_.size() - m);
          DropHeldLocked(big_held_, m);
        }
      }
      if (!taken.empty()) {
        DrawCapture *capture = taken.back();
        taken.pop_back();
        Fresh(*capture);
        if (!taken.empty()) {
          const char *next = reinterpret_cast<const char *>(taken.back());
          __builtin_prefetch(next, 1);
          __builtin_prefetch(next + 64, 1);
          __builtin_prefetch(next + 128, 1);
        }
        return capture;
      }
      g_pool_new.fetch_add(1, std::memory_order_relaxed);
      return new DrawCapture();
    }
    {
      std::lock_guard lock(mutex_);
      if (!free_.empty()) {
        DrawCapture *capture = free_.back();
        free_.pop_back();
        DropHeldLocked(free_held_, 1);
        Fresh(*capture);
        return capture;
      }
    }
    g_pool_new.fetch_add(1, std::memory_order_relaxed);
    return new DrawCapture();
  }
  void Give(DrawCapture *capture, bool render_thread = false, const GiveHint *hint = nullptr) {
    if (!capture)
      return;
    if (render_thread ? ::banjo::renut_gpu::DrawSwitchValue(::banjo::renut_gpu::kDsCapturePoolRt,
                                                            [] { return banjo::renut_gpu::CapturePoolOn(); })
                      : banjo::renut_gpu::CapturePoolOn()) {
      if (!render_thread) {
        capture->vertices.clear();
        capture->indices.clear();
        capture->narrowed = false;
      }
      const bool give_readonly = render_thread && GiveReadonlyOn();
      if (!give_readonly && BindingResetOn())
        capture->binding = 0;
      const bool measured = hint ? hint->measured : capture->measured;
      if (!measured) {
        capture->held = HeldBytes(*capture);
        capture->big = IsBig(*capture);
      }
      if (!give_readonly)
        capture->measured = false;
      if (render_thread && ::banjo::renut_gpu::DrawSwitchValue(::banjo::renut_gpu::kDsCaptureBatchesRt,
                                                               [] { return CaptureBatchesOn(); })) {
        std::vector<Given> &given = banjo::renut_gpu::g_ab_off_plain != 572 ? render_given_own_ : render_given_;
        if (hint && measured)
          given.push_back({capture, hint->held, hint->big});
        else
          given.push_back({capture, capture->held, capture->big});
        const size_t give_batch =
            ::banjo::renut_gpu::DrawSwitchValue(::banjo::renut_gpu::kDsGiveBatchBig, [] { return GiveBatchBigOn(); })
                ? kGiveBatchBig
                : kBatch;
        if (given.size() < give_batch)
          return;
        const bool small = SmallCapturesOn();
        {
          std::lock_guard lock(mutex_);
          for (Given &g : given) {
            if (KeepLocked(g.capture, g.held, g.big, small))
              g.capture = nullptr;
          }
        }
        for (const Given &g : given) {
          if (g.capture)
            g_pool_deleted.fetch_add(1, std::memory_order_relaxed);
          delete g.capture;
        }
        given.clear();
        return;
      }
      const bool small = SmallCapturesOn();
      {
        std::lock_guard lock(mutex_);
        if (KeepLocked(capture, capture->held, capture->big, small))
          return;
      }
    }
    g_pool_deleted.fetch_add(1, std::memory_order_relaxed);
    delete capture;
  }
  size_t HeldBytesNow() const { return held_; }

private:
  static constexpr size_t kMaxFree = 2048;
  static constexpr size_t kMaxFreeSmall = 8192;
  static size_t MaxFree() {
    static const size_t v = size_t(std::clamp(int(REXCVAR_GET(renut_capture_pool_count)), 2048, 16384));
    return v;
  }
  static size_t MaxHeldBytes() {
    static const size_t v = size_t(std::clamp(int(REXCVAR_GET(ssasr_capture_pool_mb)), 8, 512)) << 20;
    return v;
  }
  static constexpr size_t kBatch = 32;
  static constexpr size_t kGiveBatchBig = 128;

  static u32 HeldBytes(const DrawCapture &c) {
    return u32(sizeof(DrawCapture) + c.state.capacity() + c.vertices.capacity() + c.indices.capacity() +
               (DeltasVerifyOn() ? c.verify.capacity() : 0) + (c.narrow ? d3d::kDeviceSnapshotSize : 0));
  }
  bool KeepLocked(DrawCapture *c, u32 c_held, bool c_big, bool small) {
    const bool big = ::ssasr::host50::On(::ssasr::host50::N(23)) && c_big;
    std::vector<DrawCapture *> &list = big ? big_ : free_;
    std::vector<u32> &held = big ? big_held_ : free_held_;
    const size_t count = free_.size() + big_.size();
    if (small ? count >= kMaxFreeSmall || held_ + c_held > MaxHeldBytes()
              : count >= MaxFree() || (count >= kMaxFree && held_ + c_held > MaxHeldBytes()))
      return false;
    list.push_back(c);
    held.push_back(c_held);
    held_ += c_held;
    return true;
  }
  static void Fresh(DrawCapture &c) {
    if (!c.vertices.empty())
      c.vertices.clear();
    if (!c.indices.empty())
      c.indices.clear();
    if (c.narrowed)
      c.narrowed = false;
    if (c.measured)
      c.measured = false;
    if (c.binding && BindingResetOn())
      c.binding = 0;
  }
  static bool IsBig(const DrawCapture &c) {
    return c.state.capacity() >= d3d::kDeviceSnapshotSize || c.narrow || c.vertices.capacity() >= 4096;
  }
  void DropHeldLocked(std::vector<u32> &held, size_t n) {
    const size_t end = held.size();
    size_t bytes = 0;
    for (size_t i = end - n; i < end; ++i)
      bytes += held[i];
    held.resize(end - n);
    held_ -= bytes;
  }
  void DropHeldRangeLocked(std::vector<u32> &held, size_t start, size_t n) {
    size_t bytes = 0;
    for (size_t i = start; i < start + n; ++i)
      bytes += held[i];
    held.erase(held.begin() + std::ptrdiff_t(start), held.begin() + std::ptrdiff_t(start + n));
    held_ -= bytes;
  }

  std::mutex mutex_;
  std::vector<DrawCapture *> free_;
  std::vector<u32> free_held_;
  std::vector<DrawCapture *> big_;
  std::vector<u32> big_held_;
  size_t held_ = 0;
  std::vector<DrawCapture *> chain_taken_;
  struct Given {
    DrawCapture *capture;
    u32 held;
    bool big;
  };
  std::vector<Given> render_given_;
  alignas(64) std::vector<Given> render_given_own_;
};
CapturePool g_capture_pool;

enum GrowSite : u32 {
  kGrowWhole,
  kGrowRebase,
  kGrowMarked,
  kGrowStaged,
  kGrowDelta,
  kGrowUpVertices,
  kGrowUpIndices,
  kGrowDeferred,
  kGrowSites
};
std::atomic<uint64_t> g_grow_uses[kGrowSites], g_grow_count[kGrowSites], g_grow_bytes[kGrowSites];
[[gnu::always_inline]] inline void NoteGrow(GrowSite site, size_t capacity, size_t need) {
  if (::ssasr::host50::CensusOn()) [[unlikely]] {
    g_grow_uses[site].fetch_add(1, std::memory_order_relaxed);
    if (need > capacity) {
      g_grow_count[site].fetch_add(1, std::memory_order_relaxed);
      g_grow_bytes[site].fetch_add(need, std::memory_order_relaxed);
    }
  }
}
[[gnu::always_inline]] inline void GrowWithRoom(std::vector<u8> &v, size_t need, size_t step) {
  if (need > v.capacity()) [[unlikely]]
    v.reserve((need + step - 1) / step * step);
}
std::atomic<uint64_t> g_n18_draws{0}, g_n18_raw_chunks{0}, g_n18_state_tagged{0}, g_n18_states_alone{0},
    g_n18_in_map{0}, g_n18_chunks_now{0}, g_n18_chunks_narrow{0};
std::atomic<uint64_t> g_n18_tag_draws[64];
std::string N18Report() {
  const uint64_t draws = g_n18_draws.exchange(0, std::memory_order_relaxed);
  const uint64_t raw = g_n18_raw_chunks.exchange(0, std::memory_order_relaxed);
  const uint64_t tagged = g_n18_state_tagged.exchange(0, std::memory_order_relaxed);
  const uint64_t alone = g_n18_states_alone.exchange(0, std::memory_order_relaxed);
  const uint64_t in_map = g_n18_in_map.exchange(0, std::memory_order_relaxed);
  const uint64_t now = g_n18_chunks_now.exchange(0, std::memory_order_relaxed);
  const uint64_t narrow = g_n18_chunks_narrow.exchange(0, std::memory_order_relaxed);
  uint64_t per_tag[64];
  for (int t = 0; t < 64; ++t) per_tag[t] = g_n18_tag_draws[t].exchange(0, std::memory_order_relaxed);
  std::string top;
  for (int k = 0; k < 4; ++k) {
    int best = -1;
    for (int t = 0; t < 64; ++t)
      if (per_tag[t] && (best < 0 || per_tag[t] > per_tag[best])) best = t;
    if (best < 0) break;
    top += fmt::format("{}2.{} {:.0f} %", top.empty() ? "" : ", ", best,
                       alone ? 100.0 * double(per_tag[best]) / double(alone) : 0.0);
    per_tag[best] = 0;
  }
  return fmt::format("; N18 census: {} staged draws, {:.1f} raw chunks each; {} with a state tag ({:.0f} %), {} of them "
                     "word 2's alone (tags: {}); {} with the map's tags alone ({:.0f} % of the tagged): their compare "
                     "sets {:.1f} chunks, narrowed {:.1f}",
                     draws, draws ? double(raw) / double(draws) : 0.0, tagged,
                     draws ? 100.0 * double(tagged) / double(draws) : 0.0, alone, top.empty() ? "none" : top, in_map,
                     tagged ? 100.0 * double(in_map) / double(tagged) : 0.0, in_map ? double(now) / double(in_map) : 0.0,
                     in_map ? double(narrow) / double(in_map) : 0.0);
}
std::string GrowReport() {
  static const char *const kNames[kGrowSites] = {"whole", "rebase", "marked", "staged", "delta", "UP vertices",
                                                 "UP indices", "deferred vertices"};
  std::string out = fmt::format("; capture pool (census): {} made, {} deleted, {:.1f} MB held",
                                g_pool_new.exchange(0, std::memory_order_relaxed),
                                g_pool_deleted.exchange(0, std::memory_order_relaxed),
                                double(g_capture_pool.HeldBytesNow()) / 1048576.0);
  out += "; capture buffers grown on the game thread (census):";
  for (u32 i = 0; i < kGrowSites; ++i) {
    const uint64_t uses = g_grow_uses[i].exchange(0, std::memory_order_relaxed);
    const uint64_t n = g_grow_count[i].exchange(0, std::memory_order_relaxed);
    const uint64_t bytes = g_grow_bytes[i].exchange(0, std::memory_order_relaxed);
    if (uses)
      out += fmt::format(" {} {} of {} ({:.0f} bytes each)", kNames[i], n, uses, n ? double(bytes) / double(n) : 0.0);
  }
  return out;
}
bool g_capture_big_next = false;
bool g_capture_full_check = false;

class ChainMutex {
public:
  void lock() {
    if (!::ssasr::host50::On(13)) [[unlikely]] {
      fallback_.lock();
      return;
    }
    if (!flag_.exchange(true, std::memory_order_acquire)) [[likely]]
      return;
    LockSlow();
  }
  void unlock() {
    if (!::ssasr::host50::On(13)) [[unlikely]] {
      fallback_.unlock();
      return;
    }
    flag_.store(false, std::memory_order_release);
  }

private:
  [[gnu::noinline, gnu::cold]] void LockSlow() {
    for (u32 n = 0;; ++n) {
      while (flag_.load(std::memory_order_relaxed)) {
        if (++n > 64)
          std::this_thread::sleep_for(std::chrono::microseconds(50));
      }
      if (!flag_.exchange(true, std::memory_order_acquire))
        return;
    }
  }
  std::atomic<bool> flag_{false};
  std::mutex fallback_;
};

struct DeferredDraw {
  DrawCapture *capture = nullptr;
  const u8 *scratch = nullptr;
  u32 bytes = 0;
  const u8 *index_scratch = nullptr;
  u32 index_bytes = 0;
};
ChainMutex g_deferred_mutex;
class DeferredMap {
public:
  struct Entry {
    u32 first = 0;
    DeferredDraw second;
  };
  DeferredMap() { entries_.reserve(16); }
  Entry *find(u32 key) {
    if (!::ssasr::host50::On(31))
      return MapFind(key);
    for (Entry &e : entries_)
      if (e.first == key)
        return &e;
    return nullptr;
  }
  Entry *end() { return nullptr; }
  void erase(Entry *e) {
    if (!::ssasr::host50::On(31)) {
      map_.erase(e->first);
      return;
    }
    *e = entries_.back();
    entries_.pop_back();
  }
  size_t count(u32 key) { return find(key) ? 1 : 0; }
  DeferredDraw &operator[](u32 key) {
    if (!::ssasr::host50::On(31))
      return map_[key];
    if (Entry *e = find(key))
      return e->second;
    entries_.push_back({key, {}});
    return entries_.back().second;
  }
  size_t size() const { return ::ssasr::host50::On(31) ? entries_.size() : map_.size(); }

private:
  Entry *MapFind(u32 key) {
    const auto it = map_.find(key);
    if (it == map_.end())
      return nullptr;
    map_entry_ = {it->first, it->second};
    return &map_entry_;
  }
  std::vector<Entry> entries_;
  std::unordered_map<u32, DeferredDraw> map_;
  Entry map_entry_;
};
DeferredMap g_deferred;
std::atomic<size_t> g_deferred_count{0};
constexpr u32 kDeferredSlots = 64;
std::atomic<u32> g_deferred_by_device[kDeferredSlots];
inline std::atomic<u32> &DeferredOf(u32 device_va) { return g_deferred_by_device[(device_va * 2654435761u) >> 26]; }
std::atomic<uint64_t> g_deferred_vertex_bytes{0}, g_deferred_vertex_draws{0};

constexpr u32 kDeltaVertexF = u32(offsetof(d3d::Device, m_Constants) + offsetof(d3d::Constants, VertexShaderF));
constexpr u32 kDeltaPixelF = u32(offsetof(d3d::Device, m_Constants) + offsetof(d3d::Constants, PixelShaderF));
constexpr u32 kDeltaTailBegin = kDeltaPixelF + 256 * 16;
constexpr u32 kDeltaUnitBytes = 64;
constexpr u32 kDeltaHeadChunks = kDeltaVertexF / kDeltaUnitBytes;
constexpr u32 kDeltaTailBytes = d3d::kDeviceSnapshotSize - kDeltaTailBegin;
constexpr u32 kDeltaChunks = kDeltaHeadChunks + (kDeltaTailBytes + kDeltaUnitBytes - 1) / kDeltaUnitBytes;
static_assert(kDeltaVertexF % kDeltaUnitBytes == 0 && kDeltaPixelF == kDeltaVertexF + 256 * 16);
static_assert(kDeltaTailBegin == u32(offsetof(d3d::Device, m_Constants) + offsetof(d3d::Constants, VertexShaderB)));
static_assert(kDeltaChunks <= 128);
static_assert(kDeltaHeadChunks == kChainHeadChunks && kDeltaTailBegin == kChainTailBegin);

constexpr u32 DeltaChunkOffset(u32 i) {
  return i < kDeltaHeadChunks ? i * kDeltaUnitBytes : kDeltaTailBegin + (i - kDeltaHeadChunks) * kDeltaUnitBytes;
}
constexpr u32 DeltaChunkSize(u32 i) {
  return i < kDeltaHeadChunks ? kDeltaUnitBytes
                              : std::min(kDeltaUnitBytes, kDeltaTailBytes - (i - kDeltaHeadChunks) * kDeltaUnitBytes);
}

REXCVAR_DEFINE_BOOL(renut_chain_word_fields, true, "Renut",
                    "Renut's renderer (banjo_renut_snapshot_deltas): a delta's changed device fields found from the "
                    "words that changed, not from every field of a changed 64-byte chunk. Exact. false: by chunk")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
constexpr u32 kChunkFieldParts = 6;
struct ChunkFieldParts {
  u32 n = 0;
  uint16_t mask[kChunkFieldParts] = {};
  u32 field[kChunkFieldParts] = {};
};
struct ChunkFieldTable {
  ChunkFieldParts c[kDeltaChunks];
  bool fits = true;
};
constexpr ChunkFieldTable MakeChunkFieldTable() {
  ChunkFieldTable t{};
  for (u32 c = 0; c < kDeltaChunks; ++c) {
    const u32 at = DeltaChunkOffset(c), words = DeltaChunkSize(c) / 4;
    ChunkFieldParts &p = t.c[c];
    for (u32 w = 0; w < words; ++w) {
      const u32 f = FieldOfOffset(at + 4 * w);
      if (!f)
        continue;
      u32 k = 0;
      while (k < p.n && p.field[k] != f)
        ++k;
      if (k == p.n) {
        if (p.n == kChunkFieldParts) {
          t.fits = false;
          continue;
        }
        p.field[p.n++] = f;
      }
      p.mask[k] |= uint16_t(1u << w);
    }
  }
  return t;
}
constexpr ChunkFieldTable kChunkFieldTable = MakeChunkFieldTable();
static_assert(kChunkFieldTable.fits, "a chain chunk holds more fields than kChunkFieldParts");
constexpr u32 kChunkFieldMulti = 1u << 31;
struct ChunkFieldOneTable {
  u32 e[kDeltaChunks];
};
constexpr ChunkFieldOneTable MakeChunkFieldOneTable() {
  ChunkFieldOneTable t{};
  for (u32 c = 0; c < kDeltaChunks; ++c) {
    const ChunkFieldParts &p = kChunkFieldTable.c[c];
    if (p.n == 1 && p.field[0] && (p.field[0] & (p.field[0] - 1)) == 0) {
      u32 bit = 0;
      while (!((p.field[0] >> bit) & 1u))
        ++bit;
      t.e[c] = u32(p.mask[0]) | bit << 16;
    } else if (p.n != 0) {
      t.e[c] = kChunkFieldMulti;
    }
  }
  return t;
}
alignas(64) constexpr ChunkFieldOneTable kChunkFieldOneTable = MakeChunkFieldOneTable();
REXCVAR_DEFINE_BOOL(renut_chunk_field_one, true, "Renut",
                    "Renut's renderer, with renut_chain_word_fields: a delta chunk whose words are of one field "
                    "answers from a 512-byte table, not the 5 KB parts table. Exact. In-run A/B 573")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
RENUT_SWITCH_HOT(ChunkFieldOneOn, ::banjo::renut_gpu::kDsChunkFieldOne)
bool ChunkFieldOneOn_slow_() {
  static const bool on = REXCVAR_GET(renut_chunk_field_one);
  return ::banjo::renut_gpu::DrawSwitchFill(::banjo::renut_gpu::kDsChunkFieldOne,
                                            on && banjo::renut_gpu::g_ab_off_plain != 573);
}
[[gnu::always_inline]] inline u32 ChunkWordsDiffer(u32 words, const u8 *old, const u8 *now) {
  u32 diff = 0;
  for (u32 w = 0; w < words; ++w) {
    u32 a, b;
    std::memcpy(&a, old + 4 * w, 4);
    std::memcpy(&b, now + 4 * w, 4);
    diff |= u32(a != b) << w;
  }
  return diff;
}
REXCVAR_DEFINE_BOOL(renut_chunk_words_neon, true, "Renut",
                    "Renut's renderer (renut_chain_word_fields): a whole changed chunk's 16 words compared in vectors. "
                    "The same mask. In-run A/B 517")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
RENUT_SWITCH_HOT(ChunkWordsNeonOn, ::banjo::renut_gpu::kDsChunkWordsNeon)
bool ChunkWordsNeonOn_slow_() {
  static const bool on = REXCVAR_GET(renut_chunk_words_neon);
  return ::banjo::renut_gpu::DrawSwitchFill(::banjo::renut_gpu::kDsChunkWordsNeon, on && banjo::renut_gpu::g_ab_off_plain != 517);
}
#if defined(__aarch64__)
[[gnu::always_inline]] inline u32 ChunkWordsDiffer16(const u8 *old, const u8 *now) {
  const auto *o = reinterpret_cast<const uint32_t *>(old);
  const auto *n = reinterpret_cast<const uint32_t *>(now);
  const uint32x4_t e0 = vceqq_u32(vld1q_u32(o), vld1q_u32(n));
  const uint32x4_t e1 = vceqq_u32(vld1q_u32(o + 4), vld1q_u32(n + 4));
  const uint32x4_t e2 = vceqq_u32(vld1q_u32(o + 8), vld1q_u32(n + 8));
  const uint32x4_t e3 = vceqq_u32(vld1q_u32(o + 12), vld1q_u32(n + 12));
  const uint8x16_t eq = vcombine_u8(vmovn_u16(vcombine_u16(vmovn_u32(e0), vmovn_u32(e1))),
                                    vmovn_u16(vcombine_u16(vmovn_u32(e2), vmovn_u32(e3))));
  static const uint8_t kWeights[16] = {1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128};
  const uint8x16_t ne = vandq_u8(vmvnq_u8(eq), vld1q_u8(kWeights));
  return u32(vaddv_u8(vget_low_u8(ne))) | u32(vaddv_u8(vget_high_u8(ne))) << 8;
}
#endif
[[gnu::always_inline]] inline u32 ChunkChangedFields(u32 c, const u8 *old, const u8 *now) {
  const u32 words = DeltaChunkSize(c) / 4;
#if defined(__aarch64__)
  const u32 diff = words == 16 && ChunkWordsNeonOn() ? ChunkWordsDiffer16(old, now) : ChunkWordsDiffer(words, old, now);
  if (words == 16 && DeltasVerifyOn()) [[unlikely]] {
    static uint32_t logged = 0;
    const u32 scalar = ChunkWordsDiffer(words, old, now);
    if (diff != scalar && logged++ < 8)
      RGPU_WARN("[renut] renut_chunk_words_neon: chunk {} mask {:04X}, the scalar compare's {:04X}", c, diff, scalar);
  }
#else
  const u32 diff = ChunkWordsDiffer(words, old, now);
#endif
  if (ChunkFieldOneOn()) {
    const u32 e = kChunkFieldOneTable.e[c];
    if (!(e & kChunkFieldMulti))
      return (diff & e & 0xFFFFu) ? 1u << (e >> 16) : 0u;
  }
  const ChunkFieldParts &p = kChunkFieldTable.c[c];
  u32 fields = 0;
  for (u32 k = 0; k < p.n; ++k)
    if (diff & p.mask[k])
      fields |= p.field[k];
  return fields;
}
std::atomic<uint64_t> g_word_fields_deltas{0}, g_word_fields_narrowed{0};
REXCVAR_DEFINE_BOOL(renut_word_census, false, "Renut/Diagnostics",
                    "Renut's renderer (banjo_renut_snapshot_deltas): a 10 s census of the device words that changed from "
                    "one chain draw to the next (outside the float constants), the most changed with their offset and "
                    "field. Diagnostics")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool WordCensusOn() {
  static const bool on = REXCVAR_GET(renut_word_census);
  return on;
}
std::mutex g_word_census_mutex;
uint32_t g_word_census[kDeltaChunks][16] = {};
uint64_t g_word_census_deltas = 0;
[[gnu::noinline, gnu::cold]] void WordCensusChunk(u32 c, const u8 *old, const u8 *now) {
  std::lock_guard lock(g_word_census_mutex);
  const u32 words = DeltaChunkSize(c) / 4;
  for (u32 w = 0; w < words; ++w)
    if (std::memcmp(old + 4 * w, now + 4 * w, 4) != 0)
      ++g_word_census[c][w];
}
std::string WordCensusReport() {
  if (!WordCensusOn())
    return {};
  std::lock_guard lock(g_word_census_mutex);
  if (!g_word_census_deltas)
    return {};
  std::vector<std::pair<uint32_t, u32>> top;
  for (u32 c = 0; c < kDeltaChunks; ++c)
    for (u32 w = 0; w < 16; ++w)
      if (g_word_census[c][w])
        top.emplace_back(g_word_census[c][w], c * 16 + w);
  std::sort(top.begin(), top.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
  std::string out = fmt::format("; word census (renut_word_census), {} deltas, most changed words:", g_word_census_deltas);
  for (size_t i = 0; i < top.size() && i < 24; ++i) {
    const u32 c = top[i].second / 16, w = top[i].second % 16, at = DeltaChunkOffset(c) + 4 * w;
    out += fmt::format(" +{:04X} (fields {:X}) {:.1f} %{}", at, FieldOfOffset(at),
                       100.0 * double(top[i].first) / double(g_word_census_deltas), i + 1 < top.size() && i < 23 ? "," : "");
  }
  std::memset(g_word_census, 0, sizeof(g_word_census));
  g_word_census_deltas = 0;
  return out;
}
RENUT_SWITCH_HOT(ChainWordFieldsOn, ::banjo::renut_gpu::kDsChainWordFields)
bool ChainWordFieldsOn_slow_() {
  static const bool on = REXCVAR_GET(renut_chain_word_fields);
  return ::banjo::renut_gpu::DrawSwitchFill(::banjo::renut_gpu::kDsChainWordFields, on && banjo::renut_gpu::g_ab_off_plain != 485);
}
REXCVAR_DEFINE_BOOL(renut_chain_fields_skip, true, "Renut",
                    "Renut's renderer, with renut_chain_word_fields: a delta's chunks' fields not worked out beside "
                    "its words' (they fed only the 10 s line's narrowed count, which then reads 0). Exact. In-run "
                    "A/B 583")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
RENUT_SWITCH_HOT(ChainFieldsSkipOn, ::banjo::renut_gpu::kDsChainFieldsSkip)
bool ChainFieldsSkipOn_slow_() {
  static const bool on = REXCVAR_GET(renut_chain_fields_skip);
  return ::banjo::renut_gpu::DrawSwitchFill(::banjo::renut_gpu::kDsChainFieldsSkip,
                                            on && banjo::renut_gpu::g_ab_off_plain != 583);
}

constexpr u32 kImmediatePacketFields = kFieldShaders | kFieldDecl | kFieldTargets | kFieldViewPackets | kFieldBools |
                                       kFieldDest | kField29C0 | kFieldPredication;
struct ImmediatePacketWords {
  uint16_t words[kDeltaChunks] = {};
  uint64_t chunks[2] = {};
  bool whole[kDeltaChunks] = {};
};
constexpr ImmediatePacketWords MakeImmediatePacketWords() {
  ImmediatePacketWords t{};
  for (u32 c = 0; c < kDeltaChunks; ++c) {
    const u32 at = DeltaChunkOffset(c), words = DeltaChunkSize(c) / 4;
    for (u32 w = 0; w < words; ++w)
      if (FieldOfOffset(at + 4 * w) & kImmediatePacketFields)
        t.words[c] |= uint16_t(1u << w);
    if (t.words[c]) {
      t.chunks[c / 64] |= uint64_t(1) << (c % 64);
      t.whole[c] = t.words[c] == uint16_t((1u << words) - 1u);
    }
  }
  return t;
}
constexpr ImmediatePacketWords kImmediatePacketWords = MakeImmediatePacketWords();
static_assert((kImmediatePacketWords.chunks[0] & ((uint64_t(1) << kDeltaHeadChunks) - 1)) == 0,
              "the packet words are all after the float constants (the chain's tail)");

inline uint64_t ImmediatePacketPart(const u8 *device, u32 c) {
  const u32 size = DeltaChunkSize(c);
  const u8 *src = device + DeltaChunkOffset(c);
  alignas(16) u8 kept[kDeltaUnitBytes] = {};
  if (!kImmediatePacketWords.whole[c]) {
    for (u32 m = kImmediatePacketWords.words[c]; m; m &= m - 1) {
      const u32 w = u32(std::countr_zero(m));
      std::memcpy(kept + 4 * w, src + 4 * w, 4);
    }
    src = kept;
  }
  uint64_t h = banjo::renut_gpu::ContentHash64(src, size) ^ (uint64_t(c + 1) * 0x9E3779B97F4A7C15ull);
  h ^= h >> 33;
  h *= 0xFF51AFD7ED558CCDull;
  h ^= h >> 33;
  h *= 0xC4CEB9FE1A85EC53ull;
  h ^= h >> 33;
  return h;
}

struct alignas(64) ImmediatePacketKey {
  uint64_t state = 0;
  bool valid = false;
  uint64_t part[kDeltaChunks] = {};
};
ImmediatePacketKey g_immediate_key;
std::atomic<uint64_t> g_immediate_key_checked{0}, g_immediate_key_differ{0};

bool ImmediatePacketKeysOn() {
  static std::atomic<int8_t> on{0};
  return LatchedSwitch(on, [] {
    return bool(REXCVAR_GET(renut_immediate_packet_keys)) && bool(REXCVAR_GET(banjo_renut_host_packets));
  });
}
[[gnu::always_inline]] inline bool ImmediateKeysFirst() {
  if (banjo::renut_gpu::g_ab_off_plain == 564)
    return true;
  return ::banjo::renut_gpu::DrawSwitchValue(::banjo::renut_gpu::kDsImmediateKeys, [] { return ImmediatePacketKeysOn(); });
}

void RebuildImmediatePacketKey(const u8 *device) {
  ImmediatePacketKey &k = g_immediate_key;
  k.state = 0;
  for (u32 w = 0; w < 2; ++w) {
    for (uint64_t bits = kImmediatePacketWords.chunks[w]; bits; bits &= bits - 1) {
      const u32 c = w * 64 + u32(std::countr_zero(bits));
      k.part[c] = ImmediatePacketPart(device, c);
      k.state ^= k.part[c];
    }
  }
  k.valid = true;
}

void UpdateImmediatePacketKey(const u8 *device, const uint64_t changed[2]) {
  ImmediatePacketKey &k = g_immediate_key;
  for (u32 w = 0; w < 2; ++w) {
    for (uint64_t bits = changed[w] & kImmediatePacketWords.chunks[w]; bits; bits &= bits - 1) {
      const u32 c = w * 64 + u32(std::countr_zero(bits));
      const uint64_t part = ImmediatePacketPart(device, c);
      k.state ^= k.part[c] ^ part;
      k.part[c] = part;
    }
  }
}

constexpr u32 kMaterialFields = kFieldsAll & ~(kFieldVertexFetch | kFieldStreams | kFieldIndex | kFieldUnread);
constexpr ImmediatePacketWords MakeMaterialWords() {
  ImmediatePacketWords t{};
  for (u32 c = 0; c < kDeltaChunks; ++c) {
    const u32 at = DeltaChunkOffset(c), words = DeltaChunkSize(c) / 4;
    for (u32 w = 0; w < words; ++w)
      if (FieldOfOffset(at + 4 * w) & kMaterialFields)
        t.words[c] |= uint16_t(1u << w);
    if (t.words[c]) {
      t.chunks[c / 64] |= uint64_t(1) << (c % 64);
      t.whole[c] = t.words[c] == uint16_t((1u << words) - 1u);
    }
  }
  return t;
}
constexpr ImmediatePacketWords kMaterialWords = MakeMaterialWords();
inline uint64_t MaterialPart(const u8 *device, u32 c) {
  const u32 size = DeltaChunkSize(c);
  const u8 *src = device + DeltaChunkOffset(c);
  alignas(16) u8 kept[kDeltaUnitBytes] = {};
  if (!kMaterialWords.whole[c]) {
    for (u32 m = kMaterialWords.words[c]; m; m &= m - 1) {
      const u32 w = u32(std::countr_zero(m));
      std::memcpy(kept + 4 * w, src + 4 * w, 4);
    }
    src = kept;
  }
  uint64_t h = banjo::renut_gpu::ContentHash64(src, size) ^ (uint64_t(c + 1) * 0x9E3779B97F4A7C15ull);
  h ^= h >> 33;
  h *= 0xFF51AFD7ED558CCDull;
  h ^= h >> 33;
  h *= 0xC4CEB9FE1A85EC53ull;
  h ^= h >> 33;
  return h;
}
struct alignas(64) MaterialKey {
  uint64_t state = 0;
  bool valid = false;
  uint64_t part[kDeltaChunks] = {};
};
MaterialKey g_material_key;
REXCVAR_DEFINE_BOOL(renut_material_census, false, "Renut/Diagnostics",
                    "Renut's renderer: a 10 s census of the material key (the device words a draw's derived state "
                    "reads besides its geometry and float constants): how often it changes from a draw to the next, and "
                    "how 2-way pools of 64, 128 and 256 materials would hold the materials met again. Diagnostics")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool MaterialKeyOn() {
  static const bool on = REXCVAR_GET(renut_material_census);
  return on;
}
void RebuildMaterialKey(const u8 *device) {
  MaterialKey &k = g_material_key;
  k.state = 0;
  for (u32 w = 0; w < 2; ++w) {
    for (uint64_t bits = kMaterialWords.chunks[w]; bits; bits &= bits - 1) {
      const u32 c = w * 64 + u32(std::countr_zero(bits));
      k.part[c] = MaterialPart(device, c);
      k.state ^= k.part[c];
    }
  }
  k.valid = true;
}
void UpdateMaterialKey(const u8 *device, const uint64_t changed[2]) {
  MaterialKey &k = g_material_key;
  for (u32 w = 0; w < 2; ++w) {
    for (uint64_t bits = changed[w] & kMaterialWords.chunks[w]; bits; bits &= bits - 1) {
      const u32 c = w * 64 + u32(std::countr_zero(bits));
      const uint64_t part = MaterialPart(device, c);
      k.state ^= k.part[c] ^ part;
      k.part[c] = part;
    }
  }
}
struct MaterialCensus {
  uint64_t keys[3][256][2] = {};
  uint64_t stamp[3][256][2] = {};
  uint64_t tick = 0;
  uint64_t last = 0;
  std::atomic<uint64_t> deltas{0}, changes{0}, hits[3] = {};
};
MaterialCensus g_material_census;
void MaterialCensusNote(uint64_t key) {
  MaterialCensus &c = g_material_census;
  c.deltas.store(c.deltas.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  if (key == c.last)
    return;
  c.last = key;
  c.changes.store(c.changes.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  ++c.tick;
  static constexpr u32 kSets[3] = {32, 64, 128};
  for (u32 p = 0; p < 3; ++p) {
    const u32 set = u32((key * 0x9E3779B97F4A7C15ull) >> 40) & (kSets[p] - 1);
    uint64_t *k = c.keys[p][set], *s = c.stamp[p][set];
    if (k[0] == key || k[1] == key) {
      s[k[0] == key ? 0 : 1] = c.tick;
      c.hits[p].store(c.hits[p].load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    } else {
      const u32 way = s[0] <= s[1] ? 0 : 1;
      k[way] = key;
      s[way] = c.tick;
    }
  }
}
constexpr u32 kClassFields = 21;
constexpr u32 kClassBoolsB = 1u << 18, kClassInts = 1u << 19, kClassClip = 1u << 20;
constexpr u32 ClassOfOffset(u32 at) {
  const u32 f = FieldOfOffset(at) & kMaterialFields;
  if (!f)
    return kClassFields;
  if (f & kFieldBools)
    return at < 0x27A0 ? 18u : at < 0x2820 ? 19u : 20u;
  return u32(std::countr_zero(f));
}
struct MaterialClassWords {
  uint16_t words[kDeltaChunks][kClassFields] = {};
};
constexpr MaterialClassWords MakeMaterialClassWords() {
  MaterialClassWords t{};
  for (u32 c = 0; c < kDeltaChunks; ++c) {
    const u32 at = DeltaChunkOffset(c), words = DeltaChunkSize(c) / 4;
    for (u32 w = 0; w < words; ++w) {
      const u32 k = ClassOfOffset(at + 4 * w);
      if (k < kClassFields)
        t.words[c][k] |= uint16_t(1u << w);
    }
  }
  return t;
}
constexpr MaterialClassWords kMaterialClassWords = MakeMaterialClassWords();
constexpr u32 kClassAll = (kMaterialFields & ~kFieldBools) | kClassBoolsB | kClassInts | kClassClip;
constexpr u32 kClassBase = kClassAll & ~kClassClip;
constexpr u32 kClassVariants[] = {
    kClassAll,
    kClassBase,
    kClassAll & ~kClassInts,
    kClassAll & ~kClassBoolsB,
    kClassBase & ~kFieldFetch,
    kClassBase & ~kClassInts,
    kClassBase & ~kClassBoolsB,
    kClassBase & ~kFieldDest,
    kClassBase & ~kFieldViewPackets,
    kClassBase & ~kFieldMisc,
    kClassBase & ~kField29C0,
    kClassBase & ~kFieldPrivate,
    kClassBase & ~kFieldDecl,
    kClassBase & ~kFieldTail,
    kClassBase & ~kFieldTargets,
    kClassBase & ~kFieldTexWords,
    kClassBase & ~kFieldScissor,
    kClassBase & ~kFieldShaders,
    kClassBase & ~kFieldPredication,
    kClassBase & ~(kFieldFetch | kFieldTexWords),
    kClassBase & ~(kFieldFetch | kFieldTexWords | kClassInts),
    kClassBase & ~(kFieldFetch | kFieldTexWords | kFieldTargets),
    kFieldShaders | kFieldDecl,
};
constexpr const char *kClassVariantNames[] = {
    "all", "-clip", "-ints", "-boolsB", "-clip-fetch", "-clip-ints", "-clip-boolsB", "-clip-dest", "-clip-viewpk",
    "-clip-misc", "-clip-29C0", "-clip-private", "-clip-decl", "-clip-tail", "-clip-targets", "-clip-texwords",
    "-clip-scissor", "-clip-shaders", "-clip-predication", "-clip-textures", "-clip-textures-ints",
    "-clip-textures-targets", "shaders+decl only",
};
constexpr u32 kClassVariantCount = sizeof(kClassVariants) / sizeof(kClassVariants[0]);
static_assert(sizeof(kClassVariantNames) / sizeof(kClassVariantNames[0]) == kClassVariantCount);
constexpr u32 kClassTable = 8192, kClassProbe = 16, kClassAges = 4;
struct MaterialClasses {
  uint64_t part[kDeltaChunks][kClassFields] = {};
  uint64_t field_key[kClassFields] = {};
  bool valid = false;
  u32 frame = 2;
  uint64_t last[kClassVariantCount] = {};
  struct Entry {
    uint64_t key;
    u32 frame;
  };
  Entry table[kClassVariantCount][kClassTable] = {};
  std::atomic<uint64_t> changes[kClassVariantCount] = {}, met[kClassVariantCount][kClassAges] = {}, frames{0};
};
MaterialClasses *g_material_classes = nullptr;
REXCVAR_DEFINE_BOOL(renut_material_classes, false, "Renut/Diagnostics",
                    "Renut's renderer: a 10 s census of which device fields keep a material from being met again "
                    "(the material key split by field; at each change of the whole key, of the key without one field, "
                    "and of the shaders' alone: whether it was met this frame or the frame before). Diagnostics")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool MaterialClassesOn() {
  static const bool on = REXCVAR_GET(renut_material_classes);
  return on;
}
inline uint64_t MaterialClassPart(const u8 *chunk, u32 c, u32 f, u16 words) {
  alignas(16) u8 kept[kDeltaUnitBytes] = {};
  for (u32 m = words; m; m &= m - 1) {
    const u32 w = u32(std::countr_zero(m));
    std::memcpy(kept + 4 * w, chunk + 4 * w, 4);
  }
  uint64_t h = banjo::renut_gpu::ContentHash64(kept, kDeltaUnitBytes) ^
               (uint64_t(c * kClassFields + f + 1) * 0x9E3779B97F4A7C15ull);
  h ^= h >> 33;
  h *= 0xFF51AFD7ED558CCDull;
  h ^= h >> 33;
  h *= 0xC4CEB9FE1A85EC53ull;
  h ^= h >> 33;
  return h;
}
void MaterialClassChunk(MaterialClasses &m, const u8 *device, u32 c) {
  const u8 *chunk = device + DeltaChunkOffset(c);
  for (u32 f = 0; f < kClassFields; ++f) {
    const u16 words = kMaterialClassWords.words[c][f];
    if (!words)
      continue;
    const uint64_t part = MaterialClassPart(chunk, c, f, words);
    m.field_key[f] ^= m.part[c][f] ^ part;
    m.part[c][f] = part;
  }
}
void MaterialClassesNote(const u8 *device, const uint64_t *changed) {
  if (!g_material_classes)
    g_material_classes = new MaterialClasses();
  MaterialClasses &m = *g_material_classes;
  if (!changed || !m.valid) {
    std::memset(m.part, 0, sizeof(m.part));
    std::memset(m.field_key, 0, sizeof(m.field_key));
    for (u32 c = 0; c < kDeltaChunks; ++c)
      MaterialClassChunk(m, device, c);
    m.valid = true;
  } else {
    for (u32 w = 0; w < 2; ++w)
      for (uint64_t bits = changed[w]; bits; bits &= bits - 1)
        MaterialClassChunk(m, device, w * 64 + u32(std::countr_zero(bits)));
  }
  if (!changed) {
    ++m.frame;
    m.frames.store(m.frames.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  }
  for (u32 v = 0; v < kClassVariantCount; ++v) {
    uint64_t key = 0;
    for (u32 f = 0; f < kClassFields; ++f)
      if (kClassVariants[v] & (1u << f))
        key ^= m.field_key[f];
    constexpr u32 kPoolVariant = 14;
    static_assert(kClassVariants[kPoolVariant] == (kClassBase & ~kFieldTargets));
    if (v == kPoolVariant)
      g_chain_hint.census_material_changed = g_chain_hint.census_material_met = false;
    if (key == m.last[v])
      continue;
    m.last[v] = key;
    if (v == kPoolVariant)
      g_chain_hint.census_material_changed = true;
    m.changes[v].store(m.changes[v].load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    MaterialClasses::Entry *t = m.table[v];
    const u32 home = u32((key * 0x9E3779B97F4A7C15ull) >> 52) & (kClassTable - 1);
    MaterialClasses::Entry *free_slot = nullptr, *hit = nullptr;
    for (u32 p = 0; p < kClassProbe; ++p) {
      MaterialClasses::Entry &e = t[(home + p) & (kClassTable - 1)];
      const bool live = e.frame + (kClassAges - 1) >= m.frame;
      if (live && e.key == key) {
        hit = &e;
        break;
      }
      if (!live && !free_slot)
        free_slot = &e;
    }
    if (hit) {
      if (v == kPoolVariant)
        g_chain_hint.census_material_met = true;
      auto &count = m.met[v][std::min<u32>(m.frame - hit->frame, kClassAges - 1)];
      count.store(count.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
      hit->frame = m.frame;
    } else {
      MaterialClasses::Entry &e = free_slot ? *free_slot : t[home];
      e.key = key;
      e.frame = m.frame;
    }
  }
}
std::string MaterialClassesReport() {
  if (!g_material_classes)
    return {};
  MaterialClasses &m = *g_material_classes;
  const uint64_t frames = m.frames.exchange(0, std::memory_order_relaxed);
  std::string line = fmt::format("; material classes (renut_material_classes), {} frames, changes a frame and met again "
                                 "this frame / 1 / 2 / 3 frames before:", frames);
  for (u32 v = 0; v < kClassVariantCount; ++v) {
    const uint64_t changes = m.changes[v].exchange(0, std::memory_order_relaxed);
    uint64_t met[kClassAges];
    for (u32 a = 0; a < kClassAges; ++a)
      met[a] = m.met[v][a].exchange(0, std::memory_order_relaxed);
    const double pct = changes ? 100.0 / double(changes) : 0.0;
    line += fmt::format(" {} {:.0f} {:.1f}/{:.1f}/{:.1f}/{:.1f} %;", kClassVariantNames[v],
                        frames ? double(changes) / double(frames) : 0.0, double(met[0]) * pct, double(met[1]) * pct,
                        double(met[2]) * pct, double(met[3]) * pct);
  }
  return line;
}

std::string MaterialCensusReport() {
  MaterialCensus &c = g_material_census;
  const std::string classes = MaterialClassesOn() ? MaterialClassesReport() : std::string();
  const uint64_t deltas = c.deltas.exchange(0, std::memory_order_relaxed);
  if (!deltas)
    return classes;
  const uint64_t changes = c.changes.exchange(0, std::memory_order_relaxed);
  uint64_t hits[3];
  for (u32 p = 0; p < 3; ++p)
    hits[p] = c.hits[p].exchange(0, std::memory_order_relaxed);
  const auto pct = [](uint64_t a, uint64_t b) { return b ? 100.0 * double(a) / double(b) : 0.0; };
  return fmt::format("; material census (renut_material_census): {} deltas, the material changed at {} ({:.1f} %); met "
                     "again in a pool of 64 {:.1f} %, 128 {:.1f} %, 256 {:.1f} %",
                     deltas, changes, pct(changes, deltas), pct(hits[0], changes), pct(hits[1], changes),
                     pct(hits[2], changes)) +
         classes;
}

inline uint64_t ImmediatePacketKeyOf(uint64_t state, const DrawCall &call) {
  const uint64_t k = state ^ ((uint64_t(call.primitive) | uint64_t(call.indexed) << 8 |
                               uint64_t(call.tessellation) << 9) * 0xD6E8FEB86659FD93ull);
  return k ? k : 1;
}

constexpr u32 kDeltaUnreadEnd = kDeltaVertexF - 0x300;
constexpr u32 kDeltaPrivateUnreadBegin = 10880, kDeltaPrivateUnreadEnd = 11776;
constexpr bool DeltaChunkRead(u32 i) {
  const u32 at = DeltaChunkOffset(i);
  return !(at < kDeltaUnreadEnd || (at >= kDeltaPrivateUnreadBegin && at + 64 <= kDeltaPrivateUnreadEnd));
}
static_assert(kDeltaUnreadEnd == 0x480 && kDeltaUnreadEnd % kDeltaUnitBytes == 0);
static_assert((kDeltaPrivateUnreadBegin - kDeltaTailBegin) % kDeltaUnitBytes == 0 &&
              (kDeltaPrivateUnreadEnd - kDeltaTailBegin) % kDeltaUnitBytes == 0);
static_assert(d3d::kDeviceOffsetVertexDeclaration >= kDeltaPrivateUnreadEnd);
struct DeltaChunkList {
  u32 count = 0;
  u8 index[128] = {};
};
constexpr DeltaChunkList MakeDeltaChunkList(bool narrow) {
  DeltaChunkList l{};
  for (u32 i = 0; i < kDeltaChunks; ++i)
    if (!narrow || DeltaChunkRead(i))
      l.index[l.count++] = u8(i);
  return l;
}
constexpr DeltaChunkList kDeltaAllChunks = MakeDeltaChunkList(false);
constexpr DeltaChunkList kDeltaReadChunks = MakeDeltaChunkList(true);
static_assert(kDeltaReadChunks.count == 39);

struct DeltaRun {
  u8 first = 0;
  u8 count = 0;
  bool short_chunk = false;
};
struct DeltaRuns {
  u32 count = 0;
  DeltaRun run[16] = {};
};
constexpr DeltaRuns MakeDeltaRuns(const DeltaChunkList &l) {
  DeltaRuns r{};
  for (u32 k = 0; k < l.count; ++k) {
    const u32 i = l.index[k];
    const bool whole = DeltaChunkSize(i) == kDeltaUnitBytes;
    if (whole && r.count) {
      DeltaRun &last = r.run[r.count - 1];
      if (!last.short_chunk && last.count < 32 && last.first + last.count == i &&
          DeltaChunkOffset(i) == DeltaChunkOffset(last.first) + last.count * kDeltaUnitBytes) {
        ++last.count;
        continue;
      }
    }
    r.run[r.count++] = DeltaRun{u8(i), u8(1), !whole};
  }
  return r;
}
inline bool ShortChunkDiffers(const u8 *a, const u8 *b, u32 size) {
  uint64_t diff = 0;
  u32 k = 0;
  for (; k + 8 <= size; k += 8) {
    uint64_t x, y;
    std::memcpy(&x, a + k, 8);
    std::memcpy(&y, b + k, 8);
    diff |= x ^ y;
  }
  for (; k < size; ++k)
    diff |= u8(a[k] ^ b[k]);
  return diff != 0;
}
inline void ShortChunkCopy(u8 *dst, const u8 *src, u32 size) {
  if (size >= 16) {
    u32 k = 0;
    for (; k + 16 <= size; k += 16)
      std::memcpy(dst + k, src + k, 16);
    if (k < size)
      std::memcpy(dst + size - 16, src + size - 16, 16);
    return;
  }
  if (size >= 8) {
    std::memcpy(dst, src, 8);
    std::memcpy(dst + size - 8, src + size - 8, 8);
    return;
  }
  if (size >= 4) {
    std::memcpy(dst, src, 4);
    std::memcpy(dst + size - 4, src + size - 4, 4);
    return;
  }
  for (u32 k = 0; k < size; ++k)
    dst[k] = src[k];
}
std::atomic<bool> g_layout_mismatch{false};
layout_guard::Guard g_layout_guard;
inline bool DeltaCopiesOn() {
  static std::atomic<int8_t> on_latch{0};
  const bool on = ::rex::LatchedFlag(on_latch, [&] { return bool(REXCVAR_GET(deadpool_delta_copies)); });
  return on && !g_layout_mismatch.load(std::memory_order_relaxed);
}
constexpr DeltaRuns kDeltaAllRuns = MakeDeltaRuns(kDeltaAllChunks);
constexpr DeltaRuns kDeltaReadRuns = MakeDeltaRuns(kDeltaReadChunks);
static_assert(kDeltaReadRuns.count <= 16 && kDeltaAllRuns.count <= 16);
constexpr bool DeltaByteRead(u32 at) {
  return !(at < kDeltaUnreadEnd || (at >= kDeltaPrivateUnreadBegin && at < kDeltaPrivateUnreadEnd));
}

struct DeltaHeader {
  uint64_t chunks[2];
  uint64_t vs, ps;
};
constexpr size_t kDeltaMaxBytes = sizeof(DeltaHeader) + d3d::kDeviceSnapshotSize;

template <typename F>
void ForEachGroupRun(uint64_t mask, F f) {
  while (mask) {
    const u32 first = u32(std::countl_zero(mask));
    const u32 count = u32(std::countl_one(mask << first));
    f(first, count);
    mask = first + count >= 64 ? 0 : mask & (~uint64_t(0) >> (first + count));
  }
}

bool DeltaChunkDiffers(const u8 *a, const u8 *b) {
  uint64_t diff = 0;
  for (u32 k = 0; k < kDeltaUnitBytes; k += 8) {
    uint64_t x, y;
    std::memcpy(&x, a + k, 8);
    std::memcpy(&y, b + k, 8);
    diff |= x ^ y;
  }
  return diff != 0;
}

struct DeltaChain {
  ChainMutex mutex;
  std::atomic<const d3d::Device *> device{nullptr};
  uint64_t vs = 0, ps = 0;
  uint64_t learned = 0;
  bool learn = false;
  bool marked = false;
  bool out_prefetch = false;
  bool guard_ready = false;
  bool verify = false;
  bool blind = false;
  bool groups_compared = true;
  bool fallback_groups = false;
  bool kick_notes = false;
  bool next_delta_prefetch = false;
  uint64_t deltas = 0, rebases = 0, bytes = 0, chunks = 0, groups = 0;
  uint64_t whole = 0;
  uint64_t narrowed = 0, narrowed_bytes = 0;
  uint64_t narrowed_prefix_bytes = 0;
  u32 deferred_device = 0;
  uint64_t cross = 0;
  alignas(64) u8 shadow_storage[d3d::kDeviceSnapshotSize + 16384];
  u8 *shadow = shadow_storage;
  alignas(64) u8 scratch[kDeltaMaxBytes];
};
DeltaChain g_delta;

alignas(64) u8 g_delta_device[d3d::kDeviceSnapshotSize];
std::atomic<uint64_t> g_delta_verified{0}, g_delta_differ{0};

std::atomic<uint64_t> g_census_devices[4]{}, g_census_threads[4]{};
std::atomic<uint32_t> g_census_more_devices{0}, g_census_more_threads{0};
void CensusNote(std::atomic<uint64_t> (&set)[4], std::atomic<uint32_t> &more, uint64_t value) {
  for (auto &slot : set) {
    uint64_t seen = slot.load(std::memory_order_relaxed);
    if (seen == value)
      return;
    if (seen == 0 && (slot.compare_exchange_strong(seen, value, std::memory_order_relaxed) || seen == value))
      return;
  }
  more.fetch_add(1, std::memory_order_relaxed);
}
u32 g_note_last_device = 0;
void NoteDrawerSlow(u32 device_va);
[[gnu::always_inline]] inline void NoteDrawer(u32 device_va) {
  if (::ssasr::host50::On(22) && g_note_last_device == device_va)
    return;
  NoteDrawerSlow(device_va);
}
void NoteDrawerSlow(u32 device_va) {
  if (::ssasr::host50::On(22)) {
    if (g_note_last_device == device_va)
      return;
    g_note_last_device = device_va;
    static thread_local char tag;
    CensusNote(g_census_threads, g_census_more_threads, uint64_t(reinterpret_cast<uintptr_t>(&tag)));
    CensusNote(g_census_devices, g_census_more_devices, device_va);
    return;
  }
  thread_local u32 last_device = 0;
  if (last_device == device_va)
    return;
  if (last_device == 0) {
    static thread_local char tag;
    CensusNote(g_census_threads, g_census_more_threads, uint64_t(reinterpret_cast<uintptr_t>(&tag)));
  }
  last_device = device_va;
  CensusNote(g_census_devices, g_census_more_devices, device_va);
}
std::string DrawerCensus() {
  std::string devices;
  uint32_t n_devices = 0, n_threads = 0;
  for (auto &slot : g_census_devices)
    if (const uint64_t v = slot.load(std::memory_order_relaxed)) {
      devices += fmt::format("{}{:08X}", n_devices ? " " : "", uint32_t(v));
      ++n_devices;
    }
  for (auto &slot : g_census_threads)
    n_threads += slot.load(std::memory_order_relaxed) != 0;
  return fmt::format("; drawing since the start: {} devices ({}{}), {} threads{}", n_devices, devices,
                     g_census_more_devices.load(std::memory_order_relaxed) ? " and more" : "", n_threads,
                     g_census_more_threads.load(std::memory_order_relaxed) ? " and more" : "");
}
struct alignas(64) RenderChainState {
  uint64_t id = 0, count = 0;
  uint64_t vs_dirty = ~uint64_t(0), ps_dirty = ~uint64_t(0);
  uint64_t seq = 0;
};
RenderChainState g_render_chain;
uint64_t &g_chain_id = g_render_chain.id, &g_chain_count = g_render_chain.count;
uint64_t &g_chain_vs_dirty = g_render_chain.vs_dirty, &g_chain_ps_dirty = g_render_chain.ps_dirty;
uint64_t &g_chain_seq = g_render_chain.seq;

bool DeltasOn() {
  static std::atomic<int8_t> on{0};
  return LatchedSwitch(on, [] { return bool(REXCVAR_GET(banjo_renut_snapshot_deltas)); });
}
bool ChainConstantsOn() {
  static std::atomic<int8_t> on{0};
  return ::banjo::renut_gpu::DrawSwitchValue(::banjo::renut_gpu::kDsChainConstants, [] {
    return LatchedSwitch(on, [] { return DeltasOn() && REXCVAR_GET(banjo_renut_snapshot_deltas_constants); });
  });
}
bool CaptureBatchesOn() {
  return banjo::renut_gpu::Latch().capture_batches;
}
REXCVAR_DEFINE_BOOL(renut_capture_give_batch_128, true, "Renut",
                    "Renut's renderer: the render thread gives its drawn captures back to the pool 128 at a time, not "
                    "32 (a quarter of the pool lock's trips between the game thread's core and its own). In-run A/B 592")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool GiveBatchBigOn() {
  static const bool on = REXCVAR_GET(renut_capture_give_batch_128);
  return on && banjo::renut_gpu::g_ab_off_plain != 592;
}
bool SmallCapturesOn() {
  return banjo::renut_gpu::Latch().small_captures && banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) != 82;
}
bool NeonCompareOn() {
  return banjo::renut_gpu::Latch().neon_compare;
}
[[gnu::always_inline]] inline bool DeltasNarrowOn() {
  return banjo::renut_gpu::Latch().deltas_narrow;
}
bool DeltaMasksOn() {
  return banjo::renut_gpu::Latch().delta_masks && banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) != 81;
}
bool DeltaPrefetchOn() {
  return banjo::renut_gpu::Latch().delta_prefetch && banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) != 84;
}
bool DeferredChainOn() {
  static std::atomic<int8_t> on{0};
  return LatchedSwitch(on, [] { return bool(REXCVAR_GET(banjo_renut_deferred_chain)); });
}
bool DeltasVerifyOn() {
  return ::banjo::renut_gpu::DrawSwitchValue(::banjo::renut_gpu::kDsDeltasVerify, [] {
    return banjo::renut_gpu::Latch().deltas_verify;
  });
}

void ClearPending(d3d::Device *device, u32 device_va) {
  if (device == g_delta.device.load(std::memory_order_relaxed)) {
    g_delta.vs |= uint64_t(device->m_Pending[0]);
    g_delta.ps |= uint64_t(device->m_Pending[1]);
  }
  if (::ssasr::host50::On(2) && device_va) {
    const u32 slot = native::TouchSlotOf(device_va);
    const uint64_t bits =
        native::TagChunks(uint64_t(device->m_Pending[2]), uint64_t(device->m_Pending[3]), uint64_t(device->m_Pending[4]));
    native::g_touch[slot].chunks |= bits;
    if (slot == native::g_log_slot) [[unlikely]]
      native::g_log_raw |= bits;
  }
  g_layout_guard.Fold(device, uint64_t(device->m_Pending[0]), uint64_t(device->m_Pending[1]));
  for (auto &mask : device->m_Pending)
    mask = 0;
}

REXCVAR_DEFINE_BOOL(renut_chain_resume, false, "Renut",
                    "Renut's renderer (banjo_renut_snapshot_deltas): a whole copy between two of the delta chain's draws "
                    "(Begin*Vertices) marks only the chunks and fields where its device differs from the chain's, and the "
                    "chain's next draw its own and those, not every one. Exact. In-run A/B 541")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
RENUT_SWITCH_HOT(ChainResumeOn, ::banjo::renut_gpu::kDsChainResume)
bool ChainResumeOn_slow_() {
  static const bool on = REXCVAR_GET(renut_chain_resume);
  return ::banjo::renut_gpu::DrawSwitchFill(::banjo::renut_gpu::kDsChainResume, on && banjo::renut_gpu::g_ab_off_plain != 541);
}
struct ChainResume {
  uint64_t last_seq = 0;
  uint64_t chunks[2] = {};
  u32 fields = 0;
  bool valid = false;
};
ChainResume g_chain_resume;
std::atomic<uint64_t> g_resume_wholes{0}, g_resume_chains{0};
u8 g_resume_verify_copy[d3d::kDeviceSnapshotSize];
bool g_resume_verify_have = false;
std::atomic<uint64_t> g_resume_verified{0}, g_resume_differ{0};
void WholeAgainstChain(const u8 *whole, const u8 *chain, uint64_t chunks[2], u32 &fields);
void ResumeVerify(const u8 *before, const u8 *now, const char *what) {
  uint64_t chunks[2];
  u32 fields;
  WholeAgainstChain(now, before, chunks, fields);
  g_resume_verified.fetch_add(1, std::memory_order_relaxed);
  if ((chunks[0] & ~g_chain_hint.changed[0]) || (chunks[1] & ~g_chain_hint.changed[1]) || (fields & ~g_chain_hint.fields)) {
    g_resume_differ.fetch_add(1, std::memory_order_relaxed);
    static uint32_t logged = 0;
    if (logged++ < 16)
      RGPU_WARN("[renut] renut_chain_resume: {} changed chunks {:016X}{:016X} fields {:05X}, marked {:016X}{:016X} {:05X}", what,
                chunks[1], chunks[0], fields, g_chain_hint.changed[1], g_chain_hint.changed[0], g_chain_hint.fields);
  }
}
void WholeAgainstChain(const u8 *whole, const u8 *chain, uint64_t chunks[2], u32 &fields) {
  chunks[0] = chunks[1] = 0;
  fields = 0;
  for (u32 r = 0; r < kDeltaReadRuns.count; ++r) {
    const DeltaRun &run = kDeltaReadRuns.run[r];
    const u32 at = DeltaChunkOffset(run.first);
    uint32_t mask = run.short_chunk ? uint32_t(ShortChunkDiffers(whole + at, chain + at, DeltaChunkSize(run.first)))
                                    : banjo::renut_gpu::Lines64DifferMask(whole + at, chain + at, run.count);
    for (; mask; mask &= mask - 1) {
      const u32 i = run.first + u32(std::countr_zero(mask));
      chunks[i / 64] |= uint64_t(1) << (i % 64);
      fields |= ChunkChangedFields(i, chain + DeltaChunkOffset(i), whole + DeltaChunkOffset(i));
    }
  }
}

const u8 *DeviceForDraw(const DrawCapture &capture) {
  struct Switches {
    bool word_census, material_key, material_classes;
  };
  Switches sw;
  if (const uint8_t b = ::banjo::renut_gpu::g_draw_switches.v[::banjo::renut_gpu::kDsHandOverCensus]) {
    sw = Switches{(b & 2) != 0, (b & 4) != 0, (b & 8) != 0};
  } else {
    static const Switches sw_slow{WordCensusOn(), MaterialKeyOn(), MaterialClassesOn()};
    sw = sw_slow;
    if (::banjo::renut_gpu::DrawSwitchAllowed(::banjo::renut_gpu::kDsHandOverCensus) &&
        banjo::renut_gpu::g_ab_off_plain != 564)
      ::banjo::renut_gpu::g_draw_switches.v[::banjo::renut_gpu::kDsHandOverCensus] =
          u8(1u | u32(sw.word_census) << 1 | u32(sw.material_key) << 2 | u32(sw.material_classes) << 3);
  }
  if (capture.snapshot == SnapshotKind::Whole) {
    const u8 *whole = capture.narrowed ? capture.narrow.get() : capture.state.data();
    if (banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) == 62) {
      g_chain_hint = {};
      g_chain_resume.valid = false;
      g_chain_resume.last_seq = 0;
      g_resume_verify_have = false;
    } else {
      const uint64_t seq = NextChainSeq();
      g_chain_hint.seq = seq;
      if (g_chain_resume.last_seq && seq == g_chain_resume.last_seq + 1 && ChainResumeOn()) {
        uint64_t chunks[2];
        u32 fields;
        WholeAgainstChain(whole, g_delta_device, chunks, fields);
        const bool after_whole = g_chain_resume.valid;
        g_chain_hint.changed[0] = chunks[0] | (after_whole ? g_chain_resume.chunks[0] : 0);
        g_chain_hint.changed[1] = chunks[1] | (after_whole ? g_chain_resume.chunks[1] : 0);
        g_chain_hint.fields = fields | (after_whole ? g_chain_resume.fields : 0u);
        g_chain_resume.chunks[0] = chunks[0];
        g_chain_resume.chunks[1] = chunks[1];
        g_chain_resume.fields = fields;
        g_chain_resume.valid = true;
        g_resume_wholes.store(g_resume_wholes.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        if (DeltasVerifyOn()) [[unlikely]] {
          ResumeVerify(after_whole && g_resume_verify_have ? g_resume_verify_copy : g_delta_device, whole,
                       after_whole ? "a whole copy after a whole copy:" : "a whole copy after the chain's draw:");
          std::memcpy(g_resume_verify_copy, whole, d3d::kDeviceSnapshotSize);
          g_resume_verify_have = true;
        }
      } else {
        g_chain_hint.changed[0] = g_chain_hint.changed[1] = ~uint64_t(0);
        g_chain_hint.fields = kFieldsAll;
        g_chain_resume.valid = false;
        g_resume_verify_have = false;
      }
      g_chain_resume.last_seq = seq;
    }
    return whole;
  }
  if (capture.snapshot == SnapshotKind::Rebase) {
    std::memcpy(g_delta_device, capture.state.data(), d3d::kDeviceSnapshotSize);
    g_chain_id = (uint64_t(1) << 63) | ++g_chain_count;
    g_chain_vs_dirty = g_chain_ps_dirty = ~uint64_t(0);
    g_chain_hint.seq = g_chain_seq = NextChainSeq();
    g_chain_hint.changed[0] = g_chain_hint.changed[1] = ~uint64_t(0);
    g_chain_hint.fields = kFieldsAll;
    g_chain_resume.last_seq = g_chain_seq;
    g_chain_resume.valid = false;
    g_resume_verify_have = false;
    if (ImmediatePacketKeysOn())
      RebuildImmediatePacketKey(g_delta_device);
    if (sw.material_key) {
      RebuildMaterialKey(g_delta_device);
      MaterialCensusNote(g_material_key.state);
    }
    if (sw.material_classes) [[unlikely]]
      MaterialClassesNote(g_delta_device, nullptr);
  } else {
    const u8 *from = capture.state.data();
    DeltaHeader h;
    std::memcpy(&h, from, sizeof(h));
    from += sizeof(h);
    const uint64_t seq = NextChainSeq();
    const bool resumed = seq != g_chain_seq + 1 && g_chain_resume.valid && seq == g_chain_resume.last_seq + 1 &&
                         ChainResumeOn();
    const bool consecutive = seq == g_chain_seq + 1 || resumed;
    const uint64_t resume0 = resumed ? g_chain_resume.chunks[0] : 0, resume1 = resumed ? g_chain_resume.chunks[1] : 0;
    const u32 resume_fields = resumed ? g_chain_resume.fields : 0u;
    g_chain_resume.valid = false;
    g_chain_resume.last_seq = seq;
    if (resumed)
      g_resume_chains.store(g_resume_chains.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    g_chain_hint.seq = g_chain_seq = seq;
    g_chain_hint.changed[0] = consecutive ? h.chunks[0] | resume0 : ~uint64_t(0);
    g_chain_hint.changed[1] = consecutive ? h.chunks[1] | resume1 : ~uint64_t(0);
    const bool word_fields = consecutive && ChainWordFieldsOn();
    const bool chunk_fields = !word_fields || !ChainFieldsSkipOn();
    g_chain_hint.fields =
        consecutive ? (chunk_fields ? ChainFields(h.chunks) : 0u) | resume_fields : kFieldsAll;
    g_chain_vs_dirty |= h.vs;
    g_chain_ps_dirty |= h.ps;
    const bool word_census = consecutive && sw.word_census;
    u32 changed_fields = 0;
    for (u32 word = 0; word < 2; ++word) {
      for (uint64_t bits = h.chunks[word]; bits; bits &= bits - 1) {
        const u32 i = word * 64 + u32(std::countr_zero(bits));
        const u32 size = DeltaChunkSize(i);
        if (word_fields)
          changed_fields |= ChunkChangedFields(i, g_delta_device + DeltaChunkOffset(i), from);
        if (word_census) [[unlikely]]
          WordCensusChunk(i, g_delta_device + DeltaChunkOffset(i), from);
        if (size == kDeltaUnitBytes)
          std::memcpy(g_delta_device + DeltaChunkOffset(i), from, kDeltaUnitBytes);
        else if (DeltaCopiesOn())
          ShortChunkCopy(g_delta_device + DeltaChunkOffset(i), from, size);
        else
          std::memcpy(g_delta_device + DeltaChunkOffset(i), from, size);
        from += size;
      }
    }
    if (consecutive && sw.word_census) [[unlikely]] {
      std::lock_guard lock(g_word_census_mutex);
      ++g_word_census_deltas;
    }
    if (word_fields) {
      g_word_fields_deltas.store(g_word_fields_deltas.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
      changed_fields |= resume_fields;
      if (chunk_fields && changed_fields != g_chain_hint.fields)
        g_word_fields_narrowed.store(g_word_fields_narrowed.load(std::memory_order_relaxed) + 1,
                                     std::memory_order_relaxed);
      g_chain_hint.fields = changed_fields;
    }
    if (ImmediateKeysFirst() && g_immediate_key.valid && ImmediatePacketKeysOn())
      UpdateImmediatePacketKey(g_delta_device, h.chunks);
    if (sw.material_key) {
      if (g_material_key.valid)
        UpdateMaterialKey(g_delta_device, h.chunks);
      else
        RebuildMaterialKey(g_delta_device);
      MaterialCensusNote(g_material_key.state);
    }
    if (sw.material_classes) [[unlikely]]
      MaterialClassesNote(g_delta_device, h.chunks);
    for (const auto [dirty, base] : {std::pair{h.vs, kDeltaVertexF}, std::pair{h.ps, kDeltaPixelF}}) {
      ForEachGroupRun(dirty, [&](u32 first, u32 count) {
        if (DeltaCopiesOn()) {
          u8 *dst = g_delta_device + base + first * kDeltaUnitBytes;
          for (u32 k = 0; k < count; ++k, dst += kDeltaUnitBytes, from += kDeltaUnitBytes)
            std::memcpy(dst, from, kDeltaUnitBytes);
          return;
        }
        const u32 bytes = count * kDeltaUnitBytes;
        std::memcpy(g_delta_device + base + first * kDeltaUnitBytes, from, bytes);
        from += bytes;
      });
    }
    if (resumed && g_resume_verify_have && DeltasVerifyOn()) [[unlikely]]
      ResumeVerify(g_resume_verify_copy, g_delta_device, "the chain's draw after a whole copy:");
    g_resume_verify_have = false;
  }
  if (DeltasVerifyOn() && ImmediateKeysFirst() && g_immediate_key.valid && ImmediatePacketKeysOn()) {
    uint64_t whole = 0;
    for (u32 w = 0; w < 2; ++w)
      for (uint64_t bits = kImmediatePacketWords.chunks[w]; bits; bits &= bits - 1)
        whole ^= ImmediatePacketPart(g_delta_device, w * 64 + u32(std::countr_zero(bits)));
    g_immediate_key_checked.fetch_add(1, std::memory_order_relaxed);
    if (whole != g_immediate_key.state) {
      g_immediate_key_differ.fetch_add(1, std::memory_order_relaxed);
      static uint32_t logged = 0;
      if (logged < 8) {
        ++logged;
        RGPU_WARN("[packets] the chain's packet key kept a delta at a time ({:016X}) differs from the device's "
                  "({:016X}) after {} checked (renut_immediate_packet_keys)",
                  g_immediate_key.state, whole, g_immediate_key_checked.load(std::memory_order_relaxed));
      }
    }
  }
  if (DeltasVerifyOn() && !capture.verify.empty()) {
    g_delta_verified.fetch_add(1, std::memory_order_relaxed);
    bool same;
    if (DeltasNarrowOn()) {
      same = std::memcmp(g_delta_device + kDeltaUnreadEnd, capture.verify.data() + kDeltaUnreadEnd,
                         kDeltaPrivateUnreadBegin - kDeltaUnreadEnd) == 0 &&
             std::memcmp(g_delta_device + kDeltaPrivateUnreadEnd, capture.verify.data() + kDeltaPrivateUnreadEnd,
                         d3d::kDeviceSnapshotSize - kDeltaPrivateUnreadEnd) == 0;
    } else {
      same = std::memcmp(g_delta_device, capture.verify.data(), d3d::kDeviceSnapshotSize) == 0;
    }
    if (!same) {
      g_delta_differ.fetch_add(1, std::memory_order_relaxed);
      static uint32_t logged = 0;
      if (logged < 8) {
        ++logged;
        u32 at = 0;
        while (at < d3d::kDeviceSnapshotSize &&
               (g_delta_device[at] == capture.verify[at] || (DeltasNarrowOn() && !DeltaByteRead(at))))
          ++at;
        RGPU_WARN("Device snapshot delta: the rebuilt device differs from the device at +{} ({} draw): {:02X}, the "
                  "device {:02X} (banjo_renut_snapshot_deltas_verify)",
                  at, capture.snapshot == SnapshotKind::Rebase ? "a whole" : "a delta", g_delta_device[at],
                  capture.verify[at]);
      }
    }
  }
  return g_delta_device;
}

std::atomic<uint64_t> g_narrow_checked{0}, g_narrow_differ{0};

void NarrowCheckLocked(const DrawCapture &capture, const u8 *device) {
  auto word = [device](u32 offset) {
    u32 v;
    std::memcpy(&v, device + offset, 4);
    return __builtin_bswap32(v);
  };
  const ShaderRecord *vs = FindShaderLocked(word(d3d::kDeviceOffsetVertexShader), RecordKind::VertexShader);
  const ShaderRecord *ps = FindShaderLocked(word(d3d::kDeviceOffsetPixelShader), RecordKind::PixelShader);
  const bool vs_differs = vs && vs->entry && vs->entry != capture.narrow_vs;
  const bool ps_differs = ps && ps->entry && ps->entry != capture.narrow_ps;
  g_narrow_checked.fetch_add(1, std::memory_order_relaxed);
  if (vs_differs || ps_differs)
    g_narrow_differ.fetch_add(1, std::memory_order_relaxed);
}

[[gnu::hot]] void RunCaptureItem(void *arg) {
  DrawCapture *capture = static_cast<DrawCapture *>(arg);
  DrawCall call = capture->call;
  if (!capture->vertices.empty())
    call.up_vertices = capture->vertices.data();
  if (!capture->indices.empty())
    call.up_indices = capture->indices.data();
  const u8 *device = DeviceForDraw(*capture);
  if (capture->snapshot != SnapshotKind::Whole && ImmediateKeysFirst() && g_chain_hint.seq &&
      g_immediate_key.valid && ImmediatePacketKeysOn() && banjo::renut_gpu::g_ab_off_plain != 478) {
    g_chain_hint.packet_key = ImmediatePacketKeyOf(g_immediate_key.state, call);
    PrefetchHostPacket(g_chain_hint.packet_key);
  }
  const GiveHint give_hint{capture->held, capture->measured, capture->big};
  if (capture->narrowed)
    NarrowCheckLocked(*capture, device);
  banjo::renut_gpu::CountDrawSource(0);
  SetReplayStackHeaders(capture->stack_headers.count ? &capture->stack_headers : nullptr);
  if (capture->binding) {
    ApplyBindingLocked(capture->binding);
    if (!(GiveReadonlyOn() && BindingResetOn()))
      capture->binding = 0;
  }
  if (capture->snapshot != SnapshotKind::Whole && ChainConstantsOn()) {
    const ReplayConstants chain{nullptr, ~uint64_t(0), ~uint64_t(0), &g_chain_vs_dirty, &g_chain_ps_dirty,
                                g_chain_id};
    DrawStateLocked(device, call, &chain);
  } else {
    DrawStateLocked(device, call);
  }
  g_chain_hint = {};
  SetReplayStackHeaders(nullptr);
  g_capture_pool.Give(capture, true,
                      banjo::renut_gpu::g_ab_off_plain != 570 && ::banjo::renut_gpu::DrawRound3KeepsOn() ? &give_hint : nullptr);
}

void FinishStagedCapture(void *arg);
bool StagingOn();

[[gnu::hot]] void QueueCapture(DrawCapture *capture) {
  if (capture->staged) {
    render_thread::QueuePrefetchedPlainPre(capture, capture->state.data(), &RunCaptureItem, capture,
                                           &FinishStagedCapture);
    return;
  }
  CapturePool::Measure(*capture);
  render_thread::QueuePrefetchedPlain(capture, capture->narrowed ? capture->narrow.get() : capture->state.data(),
                                      &RunCaptureItem, capture,
                                      !capture->narrowed && capture->snapshot == SnapshotKind::Delta
                                          ? capture->delta_bytes
                                          : 0u);
}
[[gnu::hot]] void QueueWholeOrDelta(DrawCapture *capture) {
  if (capture->staged) {
    render_thread::QueuePrefetchedPlainPre(capture, capture->state.data(), &RunCaptureItem, capture,
                                           &FinishStagedCapture);
    return;
  }
  CapturePool::Measure(*capture);
  render_thread::QueuePrefetchedPlain(capture, capture->state.data(), &RunCaptureItem, capture,
                                      capture->snapshot == SnapshotKind::Delta ? capture->delta_bytes : 0u);
}

struct HeldTwin {
  DrawCapture *capture = nullptr;
  u32 device_va = 0;
  int tile = -1;
};
std::mutex g_twin_mutex;
HeldTwin g_twin_held;
std::atomic<bool> g_twin_holding{false};
thread_local bool t_twin_queueing = false;
std::atomic<uint64_t> g_twin_pairs_queued{0};
std::atomic<uint64_t> g_twin_holds{0}, g_twin_flush_hook{0}, g_twin_flush_draw{0}, g_twin_flush_draw_tess{0};

int TwinTileOf(u32 device_va, u32 &tiles) {
  const u8 *device = GuestPtr<const u8>(device_va);
  if (!device)
    return -1;
  tiles = *reinterpret_cast<const be_u32 *>(device + native::off::TileCount);
  if (!(device[native::off::Flags] & 0x20) || tiles < 2 || tiles > 16)
    return -1;
  const u32 mask = *reinterpret_cast<const be_u32 *>(device + d3d::kDeviceOffsetPredication);
  if (!mask)
    return -1;
  int tile = -1;
  for (u32 i = 0; i < tiles; ++i) {
    if (!(mask & (3u << (2 * i))))
      continue;
    if (tile >= 0)
      return -1;
    tile = int(i);
  }
  return tile;
}

void QueueTwinPair(DrawCapture *a, DrawCapture *b) {
  g_twin_pairs_queued.fetch_add(1, std::memory_order_relaxed);
  render_thread::QueuePrefetched(a, a->narrowed ? a->narrow.get() : a->state.data(), [a, b] {
    static std::array<u8, d3d::kDeviceSnapshotSize> image;
    const u8 *device_a = DeviceForDraw(*a);
    if (a->narrowed)
      NarrowCheckLocked(*a, device_a);
    std::memcpy(image.data(), device_a, image.size());
    const u8 *device_b = DeviceForDraw(*b);
    if (b->narrowed)
      NarrowCheckLocked(*b, device_b);
    banjo::renut_gpu::CountDrawSource(0);
    banjo::renut_gpu::CountDrawSource(0);
    const auto draw = [](DrawCapture *c, const u8 *device) {
      g_chain_hint = {};
      SetReplayStackHeaders(c->stack_headers.count ? &c->stack_headers : nullptr);
      if (c->binding) {
        ApplyBindingLocked(c->binding);
        c->binding = 0;
      }
      if (c->snapshot != SnapshotKind::Whole && ChainConstantsOn()) {
        const ReplayConstants chain{nullptr, ~uint64_t(0), ~uint64_t(0), &g_chain_vs_dirty, &g_chain_ps_dirty,
                                    g_chain_id};
        DrawStateLocked(device, c->call, &chain);
      } else {
        DrawStateLocked(device, c->call);
      }
      g_chain_vs_dirty = g_chain_ps_dirty = ~uint64_t(0);
      g_chain_hint = {};
      SetReplayStackHeaders(nullptr);
    };
    g_tile_twin.device_b = device_b;
    g_tile_twin.call_b = b->call;
    g_tile_twin.active = true;
    g_tile_twin.merged = false;
    draw(a, image.data());
    const bool merged = g_tile_twin.merged;
    g_tile_twin = {};
    if (!merged)
      draw(b, device_b);
    g_capture_pool.Give(a, true);
    g_capture_pool.Give(b, true);
  });
}

void FlushHeldTwin() {
  if (!g_twin_holding.load(std::memory_order_relaxed) || t_twin_queueing)
    return;
  std::lock_guard lock(g_twin_mutex);
  if (!g_twin_held.capture)
    return;
  DrawCapture *held = g_twin_held.capture;
  g_twin_held = {};
  g_twin_holding.store(false, std::memory_order_release);
  g_twin_flush_hook.fetch_add(1, std::memory_order_relaxed);
  t_twin_queueing = true;
  QueueCapture(held);
  t_twin_queueing = false;
}

bool TakeTwinCapture(u32 device_va, const DrawCall &call, DrawCapture *capture) {
  static std::atomic<int8_t> on_latched{0};
  const bool on = LatchedSwitch(on_latched, [] {
    const bool v = TileTwinMergeOn() && DeltasOn() && !StagingOn();
    if (v)
      render_thread::SetBeforePushHook2(&FlushHeldTwin, &g_twin_holding);
    return v;
  });
  if (!on)
    return false;
  if (capture->staged)
    return false;
  u32 tiles = 0;
  const int tile = call.tessellation && !call.up_vertices && !call.up_indices && capture->vertices.empty() &&
                           capture->indices.empty() && banjo::renut_gpu::g_ab_off_plain != 204
                       ? TwinTileOf(device_va, tiles)
                       : -1;
  if (tile < 0 && !g_twin_holding.load(std::memory_order_relaxed))
    return false;
  if (tile >= 0) {
    t_twin_queueing = true;
    render_thread::RunBeforePushHook(1);
    t_twin_queueing = false;
  }
  std::lock_guard lock(g_twin_mutex);
  t_twin_queueing = true;
  if (DrawCapture *held = g_twin_held.capture) {
    const HeldTwin h = g_twin_held;
    g_twin_held = {};
    g_twin_holding.store(false, std::memory_order_release);
    const DrawCall &c = held->call;
    if (tile >= 0 && h.device_va == device_va && h.tile != tile && c.primitive == call.primitive &&
        c.indexed == call.indexed && c.start_vertex == call.start_vertex && c.count == call.count &&
        c.base_vertex == call.base_vertex && c.start_index == call.start_index && c.tessellation) {
      QueueTwinPair(held, capture);
      t_twin_queueing = false;
      return true;
    }
    g_twin_flush_draw.fetch_add(1, std::memory_order_relaxed);
    if (call.tessellation)
      g_twin_flush_draw_tess.fetch_add(1, std::memory_order_relaxed);
    QueueCapture(held);
  }
  if (tile >= 0 && u32(tile) + 1 < tiles) {
    g_twin_holds.fetch_add(1, std::memory_order_relaxed);
    g_twin_held = {capture, device_va, tile};
    g_twin_holding.store(true, std::memory_order_release);
    t_twin_queueing = false;
    return true;
  }
  t_twin_queueing = false;
  return false;
}

[[gnu::cold]] DrawCapture *Capture(u32 device_va, const DrawCall &call) {
  auto *device = GuestPtr<d3d::Device>(device_va);
  if (!device)
    return nullptr;
  ClearPending(device, device_va);
  DrawCapture *capture = g_capture_pool.TakeBig(CapturePool::BigNeed::kState);
  const auto *bytes = reinterpret_cast<const u8 *>(device);
  NoteGrow(kGrowWhole, capture->state.capacity(), d3d::kDeviceSnapshotSize);
  capture->state.assign(bytes, bytes + d3d::kDeviceSnapshotSize);
  capture->snapshot = SnapshotKind::Whole;
  CaptureStackHeaders(bytes, capture->stack_headers);
  if (DeltasVerifyOn())
    capture->verify.clear();
  capture->call = call;
  SasrtNoteKickStreams(bytes);
  capture->call.up_vertices = nullptr;
  capture->call.up_indices = nullptr;
  return capture;
}

bool ShaderRegisters(const u8 *device, u32 offset, RecordKind kind, bool none_ok, u32 &count, uint64_t &groups,
                     const ShaderCacheEntry *&out) {
  const u32 va = (u32(device[offset]) << 24) | (u32(device[offset + 1]) << 16) | (u32(device[offset + 2]) << 8) |
                 u32(device[offset + 3]);
  groups = 0;
  out = nullptr;
  if (!va) {
    count = 0;
    return none_ok;
  }
  RecordKind found;
  const ShaderCacheEntry *entry = nullptr;
  if (records::Lookup(va, &found) && found == kind) {
    const auto *record = GuestPtr<const ShaderRecord>(va);
    if (!record)
      return false;
    entry = record->entry;
  } else if (!InPlaceShaderEntry(va, kind, &entry)) {
    return false;
  }
  if (!entry)
    return false;
  out = entry;
  struct Memo {
    const ShaderCacheEntry *entry = nullptr;
    uint32_t mask[8] = {};
    u32 count = 0;
    uint64_t groups = 0;
  };
  static Memo memo[2];
  const bool memo_on = ::ssasr::host50::On(::ssasr::host50::H(10)) && DeltasOn();
  Memo &m = memo[kind == RecordKind::PixelShader ? 1 : 0];
  if (memo_on && m.entry == entry && std::memcmp(m.mask, entry->floatConstants, sizeof(m.mask)) == 0) {
    count = m.count;
    groups = m.groups;
    return true;
  }
  count = 0;
  for (int w = 7; w >= 0; --w) {
    if (const u32 bits = entry->floatConstants[w]) {
      count = u32(w) * 32 + 32 - u32(__builtin_clz(bits));
      break;
    }
  }
  for (u32 w = 0; w < 8; ++w) {
    const u32 bits = entry->floatConstants[w];
    for (u32 g = 0; g < 8; ++g)
      if ((bits >> (4 * g)) & 0xFu) groups |= uint64_t(1) << (w * 8 + g);
  }
  if (memo_on) {
    m.entry = entry;
    std::memcpy(m.mask, entry->floatConstants, sizeof(m.mask));
    m.count = count;
    m.groups = groups;
  }
  return true;
}

size_t CopyGroups(u8 *out, const u8 *bytes, u32 base, uint64_t groups) {
  size_t copied = 0;
  while (groups) {
    const u32 first = u32(__builtin_ctzll(groups));
    const uint64_t rest = groups >> first;
    const u32 run = rest == ~uint64_t(0) >> first ? 64 - first : u32(__builtin_ctzll(~rest));
    std::memcpy(out + base + first * 64, bytes + base + first * 64, size_t(run) * 64);
    copied += size_t(run) * 64;
    groups = first + run >= 64 ? 0 : groups & ~((uint64_t(1) << (first + run)) - 1);
  }
  return copied;
}

DrawCapture *CaptureDeferred(u32 device_va, const DrawCall &call) {
  static std::atomic<int8_t> narrow_on_latch{0};
  const bool narrow_on = ::rex::LatchedFlag(narrow_on_latch, [&] { return bool(REXCVAR_GET(banjo_renut_deferred_narrow)); });
  if (!narrow_on)
    return Capture(device_va, call);
  auto *device = GuestPtr<d3d::Device>(device_va);
  if (!device)
    return nullptr;
  const auto *bytes = reinterpret_cast<const u8 *>(device);
  u32 vs_regs = 0, ps_regs = 0;
  uint64_t vs_groups = 0, ps_groups = 0;
  const ShaderCacheEntry *vs_entry = nullptr, *ps_entry = nullptr;
  if (!ShaderRegisters(bytes, d3d::kDeviceOffsetVertexShader, RecordKind::VertexShader, false, vs_regs, vs_groups,
                       vs_entry) ||
      !ShaderRegisters(bytes, d3d::kDeviceOffsetPixelShader, RecordKind::PixelShader, true, ps_regs, ps_groups,
                       ps_entry))
    return Capture(device_va, call);
  ClearPending(device, device_va);
  DrawCapture *capture = g_capture_pool.TakeBig();
  capture->narrow_vs = vs_entry;
  capture->narrow_ps = ps_entry;
  if (!capture->narrow)
    capture->narrow.reset(new u8[d3d::kDeviceSnapshotSize]);
  u8 *out = capture->narrow.get();
  static std::atomic<int8_t> poison_latch{0};
  const bool poison = ::rex::LatchedFlag(poison_latch, [&] { return bool(REXCVAR_GET(banjo_renut_deferred_narrow_poison)); });
  if (poison)
    std::memset(out, 0xFF, d3d::kDeviceSnapshotSize);
  static std::atomic<int8_t> groups_on_latch{0};
  const bool groups_on = ::rex::LatchedFlag(groups_on_latch, [&] { return bool(REXCVAR_GET(banjo_renut_deferred_narrow_groups)); });
  size_t copied = 0;
  std::memcpy(out + kDeltaUnreadEnd, bytes + kDeltaUnreadEnd, kDeltaVertexF - kDeltaUnreadEnd);
  copied += kDeltaVertexF - kDeltaUnreadEnd;
  if (groups_on) {
    copied += CopyGroups(out, bytes, kDeltaVertexF, vs_groups);
    copied += CopyGroups(out, bytes, kDeltaPixelF, ps_groups);
  } else {
    std::memcpy(out + kDeltaVertexF, bytes + kDeltaVertexF, size_t(vs_regs) * 16);
    std::memcpy(out + kDeltaPixelF, bytes + kDeltaPixelF, size_t(ps_regs) * 16);
    copied += size_t(vs_regs + ps_regs) * 16;
  }
  std::memcpy(out + kDeltaTailBegin, bytes + kDeltaTailBegin, kDeltaPrivateUnreadBegin - kDeltaTailBegin);
  std::memcpy(out + kDeltaPrivateUnreadEnd, bytes + kDeltaPrivateUnreadEnd,
              d3d::kDeviceSnapshotSize - kDeltaPrivateUnreadEnd);
  copied += (kDeltaPrivateUnreadBegin - kDeltaTailBegin) + (d3d::kDeviceSnapshotSize - kDeltaPrivateUnreadEnd);
  capture->narrowed = true;
  capture->snapshot = SnapshotKind::Whole;
  CaptureStackHeaders(bytes, capture->stack_headers);
  if (DeltasVerifyOn())
    capture->verify.clear();
  capture->call = call;
  SasrtNoteKickStreams(bytes);
  capture->call.up_vertices = nullptr;
  capture->call.up_indices = nullptr;
  if (DeltasOn()) {
    ++g_delta.narrowed;
    g_delta.narrowed_bytes += copied;
    g_delta.narrowed_prefix_bytes += d3d::kDeviceSnapshotSize - size_t(512 - vs_regs - ps_regs) * 16;
  }
  return capture;
}

constexpr u32 kTouchFetchBits = (native::kTouchFetchEnd - native::kTouchFetchBegin) / kDeltaUnitBytes;
static_assert(native::kTouchFetchBegin == kDeltaUnreadEnd && native::kTouchFetchEnd == kDeltaVertexF &&
              native::kTouchTailBegin == kDeltaTailBegin);
constexpr u32 TouchBitChunk(u32 b) {
  return b < kTouchFetchBits ? kDeltaUnreadEnd / kDeltaUnitBytes + b : kDeltaHeadChunks + (b - kTouchFetchBits);
}
constexpr uint64_t MakeReadTouchBits() {
  uint64_t m = 0;
  for (u32 b = 0; b < 64; ++b) {
    const u32 i = TouchBitChunk(b);
    if (i < kDeltaChunks && DeltaChunkRead(i))
      m |= uint64_t(1) << b;
  }
  return m;
}
constexpr uint64_t kReadTouchBits = MakeReadTouchBits();
static_assert(std::popcount(kReadTouchBits) == kDeltaReadChunks.count);
u32 g_marked_deltas = 0;

inline uint64_t &DeltaMarksOf(u32 device_va) {
  return native::g_touch[native::TouchSlotOf(device_va)].chunks;
}
inline bool DeltaMarksSink(u32 device_va) {
  return native::TouchSlotOf(device_va) >= native::kTouchSlots;
}
[[gnu::always_inline]] inline bool MarkedDeltasOn(u32 device_va) {
  return ::ssasr::host50::On(2) && DeltasNarrowOn() &&
         !::ssasr::host50::g_marks_failed.load(std::memory_order_relaxed) &&
         !g_layout_mismatch.load(std::memory_order_relaxed) && DeltaMarksSink(device_va);
}
void TakeDeltaMarks(u32 device_va) {
  if (::ssasr::host50::On(2) && DeltaMarksSink(device_va))
    DeltaMarksOf(device_va) = 0;
}
REXCVAR_DEFINE_BOOL(renut_draw_hot_line, true, "Renut",
                    "Renut's renderer: the switches each draw reads (the marked compare's, the hooks' fast paths', the "
                    "delta prefetch's, the vertex shader binding's kept answer) read from one cache line, set once a "
                    "frame. Off: each from its own place, as before. In-run A/B 606")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
struct alignas(64) DrawHot {
  bool ready = false;
  bool on = false;
  bool fast15 = false;
  bool marked = false;
  bool delta_prefetch = false;
  bool h9 = false;
  bool verify = false;
  int32_t mark_check = 0;
  u32 marked_deltas = 0;
  std::atomic<u32> binding_gen{0};
  u32 cached_vs = 0, cached_id = 0, cached_gen = ~0u;
  bool stack_fast = false;
};
DrawHot g_draw_hot;
REXCVAR_DEFINE_BOOL(renut_stack_headers_fast, true, "Renut",
                    "Renut's renderer: a draw with none of its bound surfaces on the guest stack leaves its stack "
                    "header set empty with its switches read once a frame. Off: CaptureStackHeaders at every draw, as "
                    "before. In-run A/B 609")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool StackHeadersFastKey() {
  static const bool on = REXCVAR_GET(renut_stack_headers_fast);
  return on;
}
[[gnu::cold, gnu::noinline]] void RefreshDrawHot() {
  namespace h50 = ::ssasr::host50;
  static const bool key = REXCVAR_GET(renut_draw_hot_line);
  DrawHot &h = g_draw_hot;
  h.on = key && banjo::renut_gpu::g_ab_off_plain != 606;
  h.fast15 = h50::On(15) && HookFastPathsOn();
  h.marked = h50::On(2) && DeltasNarrowOn() && !h50::g_marks_failed.load(std::memory_order_relaxed) &&
             !g_layout_mismatch.load(std::memory_order_relaxed);
  h.delta_prefetch = DeltaPrefetchOn();
  h.h9 = h50::On(h50::H(9));
  h.verify = h50::VerifyOn();
  h.mark_check = h50::MarkCheckEvery();
  render_thread::RefreshPushHot();
  h.stack_fast = StackHeadersFastKey() && banjo::renut_gpu::g_ab_off_plain != 609 && h50::On(17) &&
                 StackHeaderModeNow() == 2 && banjo::renut_gpu::g_ab_off_plain != 215;
  h.ready = true;
}
[[gnu::always_inline]] inline const DrawHot &DrawHotNow() {
  if (!g_draw_hot.ready) [[unlikely]]
    RefreshDrawHot();
  return g_draw_hot;
}
[[gnu::always_inline]] inline bool MarkedDeltasHot(const DrawHot &hot, u32 device_va) {
  return hot.on ? hot.marked && DeltaMarksSink(device_va) : MarkedDeltasOn(device_va);
}
[[gnu::always_inline]] inline void DrawHotMarksFailed() {
  if (::ssasr::host50::g_marks_failed.load(std::memory_order_relaxed))
    g_draw_hot.marked = false;
}
REXCVAR_DEFINE_BOOL(renut_marks_learn, false, "Renut",
                    "Renut's renderer: a chunk the marks' sparse check finds changed with no mark is compared at every "
                    "delta from then on, so the marked compare (ssasr_renut_host50 #2) stays on (past "
                    "renut_marks_learn_most such chunks it goes off as before). Off: one change with no mark turns the marked compare off for the run, as "
                    "before; a game's known unmarked chunks go in ssasr_renut_host50_always_compare. In-run A/B 593")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool MarksLearnOn() {
  static const bool on = REXCVAR_GET(renut_marks_learn);
  return on;
}
REXCVAR_DEFINE_BOOL(renut_delta_out_prefetch_off, true, "Renut",
                    "Renut's renderer: a marked delta's buffer is not prefetched for writing before its chunks are "
                    "compared (ssasr_renut_host50 N16's 512 bytes). In-run A/B 594")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool DeltaOutPrefetchOffKey() {
  static const bool on = REXCVAR_GET(renut_delta_out_prefetch_off);
  return on;
}
REXCVAR_DEFINE_BOOL(renut_marks_blind_take, true, "Renut",
                    "Renut's renderer: the device chunks a setter marked go into the delta without a compare with the "
                    "shadow (ssasr_renut_host50 #45). The same pixels. In-run A/B 596")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_groups_uncompared, false, "Renut",
                    "Renut's renderer: a delta's dirty float constant groups are copied without a compare with the "
                    "shadow (ssasr_renut_host50 #5 off for the chain). The same pixels. In-run A/B 597")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool MarksBlindTakeKey() {
  static const bool on = REXCVAR_GET(renut_marks_blind_take);
  return on;
}
bool GroupsUncomparedKey() {
  static const bool on = REXCVAR_GET(renut_groups_uncompared);
  return on;
}
REXCVAR_DEFINE_BOOL(renut_next_delta_prefetch, false, "Renut",
                    "Renut's renderer: at a draw's end the next draw's delta buffer (four lines) is asked for for "
                    "writing. A hint only. In-run A/B 601")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool NextDeltaPrefetchKey() {
  static const bool on = REXCVAR_GET(renut_next_delta_prefetch);
  return on;
}
uint64_t g_marks_learned = 0;
REXCVAR_DEFINE_INT32(renut_marks_learn_most, 16, "Renut",
                     "Renut's renderer: with renut_marks_learn, the most device chunks learned before the marked compare "
                     "goes off for the run. The log's list goes in ssasr_renut_host50_always_compare")
    .range(1, 40)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_fallback_groups_compared, true, "Renut",
                    "Renut's renderer: a delta made without the marks takes the dirty float constant groups that differ "
                    "from the last delta's only, as the marked one does (ssasr_renut_host50 #5). The same pixels. false: "
                    "every dirty group, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool FallbackGroupsKey() {
  static const bool on = REXCVAR_GET(renut_fallback_groups_compared);
  return on;
}
std::atomic<bool> g_setter_log_failed{false};
std::atomic<uint64_t> g_log_chunks{0}, g_log_entries{0}, g_log_overflows{0};

void PlaceShadowBuffer(const u8 *bytes) {
  namespace h50 = ::ssasr::host50;
  DeltaChain &c = g_delta;
  if (h50::On(h50::H(32))) {
    const uintptr_t dev = reinterpret_cast<uintptr_t>(bytes), st = reinterpret_cast<uintptr_t>(c.shadow_storage);
    uintptr_t at = (st & ~uintptr_t(16383)) + ((dev + 8192) & 16383);
    if (at < st)
      at += 16384;
    if (u8 *const placed = reinterpret_cast<u8 *>(at); placed != c.shadow) {
      static bool logged = false;
      if (!logged) {
        logged = true;
        RGPU_INFO("[renut] ssasr batch 5 H32: the delta shadow at L1 offset {:#x} of 16 KB (the device's {:#x}; it "
                  "was {:#x})",
                  at & 16383, dev & 16383, reinterpret_cast<uintptr_t>(c.shadow) & 16383);
      }
      c.shadow = placed;
    }
  }
}
REXCVAR_DEFINE_BOOL(renut_setter_shadow_prefetch_off, true, "Renut",
                    "Renut's renderer: the setters do not ask for the delta chain shadow's line at each write that "
                    "changes the drawing device (ssasr_renut_host50 H31). A hint only. In-run A/B 608")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool SetterShadowPrefetchOffNow() {
  static const bool key = REXCVAR_GET(renut_setter_shadow_prefetch_off);
  return key && banjo::renut_gpu::g_ab_off_plain != 608;
}
void PlaceDeltaShadow(u32 device_va, const u8 *bytes, bool staged = false) {
  namespace h50 = ::ssasr::host50;
  DeltaChain &c = g_delta;
  if (!staged)
    PlaceShadowBuffer(bytes);
  const bool marked = MarkedDeltasOn(device_va);
  const u32 slot = native::TouchSlotOf(device_va);
  native::g_chain_tags_apart_slot = marked && h50::On(h50::H(3)) ? slot : ~0u;
  native::g_chain_shadow = staged ? nullptr : c.shadow;
  native::g_chain_prefetch_slot =
      !staged && marked && h50::On(h50::H(31)) && !SetterShadowPrefetchOffNow() ? slot : ~0u;
  native::g_log_slot = staged && marked && render_thread::SetterLogOn() &&
                               !g_setter_log_failed.load(std::memory_order_relaxed)
                           ? slot
                           : ~0u;
  native::g_setter_log.count = 0;
  native::g_setter_log.overflow = false;
  native::g_log_raw = 0;
  native::SyncSetterHot();
  native::g_setter_hot.dev_slot = slot;
  native::g_setter_hot.dev_bytes = const_cast<u8 *>(bytes);
  native::g_setter_hot.dev_va = device_va;
}
struct TouchBitTable {
  u16 at[64] = {};
  u8 chunk[64] = {};
  uint64_t short_bits = 0;
};
constexpr TouchBitTable MakeTouchBitTable() {
  TouchBitTable t{};
  for (u32 b = 0; b < 64; ++b) {
    const u32 i = TouchBitChunk(b);
    if (i >= kDeltaChunks)
      continue;
    t.at[b] = u16(DeltaChunkOffset(i));
    t.chunk[b] = u8(i);
    if (DeltaChunkSize(i) != kDeltaUnitBytes)
      t.short_bits |= uint64_t(1) << b;
  }
  return t;
}
constexpr TouchBitTable kTouchBit = MakeTouchBitTable();
static_assert(std::popcount(kTouchBit.short_bits & kReadTouchBits) <= 1);

static_assert(kReadTouchBits != ~uint64_t(0), "UINT64_MAX marks the always-compare bits as not read yet");
uint64_t ReadAlwaysCompareBits() {
  const std::string text = REXCVAR_GET(ssasr_renut_host50_always_compare);
  const uint64_t bits = marked_compare::ParseBits(text, kTouchBit.at, kReadTouchBits, [](const std::string &item) {
    RGPU_WARN("[renut] ssasr_renut_host50_always_compare: \"{}\" is not a read chunk's device offset: left out", item);
  });
  if (bits)
    RGPU_INFO("[renut] ssasr_renut_host50_always_compare: {} chunks compared at every marked delta (touch bits "
                "{:016X})", std::popcount(bits), bits);
  return bits;
}
std::atomic<uint64_t> g_always_compare_bits{UINT64_MAX};
std::atomic<uint64_t> g_learned_compare{0};
[[gnu::always_inline]] inline uint64_t AlwaysCompareBits() {
  uint64_t v = g_always_compare_bits.load(std::memory_order_relaxed);
  if (v == UINT64_MAX) [[unlikely]] {
    v = ReadAlwaysCompareBits();
    g_always_compare_bits.store(v, std::memory_order_relaxed);
  }
  return v | g_learned_compare.load(std::memory_order_relaxed);
}
REXCVAR_DEFINE_BOOL(renut_marked_deltas_own_declaration, true, "Renut",
                    "The marked device compare (ssasr_renut_host50 #2) also compares the device's own vertex "
                    "declaration (the XDK's SetFVF writes it with no setter mark) once a draw has used it, instead of "
                    "turning the marked compare off at the first such change. false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
constexpr uint64_t MakeOwnDeclarationBits() {
  uint64_t m = 0;
  for (u32 b = 0; b < 64; ++b) {
    const u32 i = TouchBitChunk(b);
    if (i >= kDeltaChunks)
      continue;
    const u32 at = DeltaChunkOffset(i), end = at + DeltaChunkSize(i);
    const bool declaration = at < kDeviceOwnDeclarationEnd && end > kDeviceOwnDeclarationBegin;
    const bool word = at <= d3d::kDeviceOffsetVertexDeclaration && d3d::kDeviceOffsetVertexDeclaration + 4 <= end;
    if (declaration || word)
      m |= uint64_t(1) << b;
  }
  return m & kReadTouchBits;
}
constexpr uint64_t kOwnDeclarationBits = MakeOwnDeclarationBits();
static_assert(std::popcount(kOwnDeclarationBits) >= 2 && std::popcount(kOwnDeclarationBits) <= 7,
              "the own declaration's chunks and the declaration word's are read touch chunks");
std::atomic<bool> g_own_declaration_seen{false};
std::atomic<uint64_t> g_own_declaration_learned{0};
std::atomic<int8_t> g_own_declaration_latch{0};
[[gnu::always_inline]] inline bool OwnDeclarationOn() {
  return ::rex::LatchedFlag(g_own_declaration_latch,
                            [] { return bool(REXCVAR_GET(renut_marked_deltas_own_declaration)); });
}
[[gnu::always_inline]] inline uint64_t OwnDeclarationBits(const u8 *bytes, u32 device_va) {
  if (!OwnDeclarationOn())
    return 0;
  if (g_own_declaration_seen.load(std::memory_order_relaxed))
    return kOwnDeclarationBits;
  u32 word;
  std::memcpy(&word, bytes + d3d::kDeviceOffsetVertexDeclaration, 4);
  if (__builtin_bswap32(word) != device_va + kDeviceOwnDeclarationBegin)
    return 0;
  g_own_declaration_seen.store(true, std::memory_order_relaxed);
  RGPU_INFO("[renut] marked compare: the device's own vertex declaration (SetFVF's) is in use; its chunks are compared "
            "at every draw from now on (renut_marked_deltas_own_declaration)");
  return kOwnDeclarationBits;
}
bool OwnDeclarationLearn(u32 b) {
  if (!OwnDeclarationOn() || !((kOwnDeclarationBits >> b) & 1))
    return false;
  g_own_declaration_seen.store(true, std::memory_order_relaxed);
  if (g_own_declaration_learned.fetch_add(1, std::memory_order_relaxed) == 0)
    RGPU_INFO("[renut] marked compare: a change in the device's own vertex declaration found by a check; its chunks are "
              "compared at every draw from now on (renut_marked_deltas_own_declaration)");
  return true;
}

void MarkMissed(u32 bit, uint64_t marked) {
  if (OwnDeclarationLearn(bit))
    return;
  static const int32_t learn = REXCVAR_GET(ssasr_renut_host50_learn_chunks);
  if (learn > 0) {
    const uint64_t b = uint64_t(1) << bit;
    if (marked_compare::LearnFits(g_learned_compare.fetch_or(b, std::memory_order_relaxed), b, learn)) {
      ::ssasr::host50::MarksMissed(kTouchBit.at[bit], marked, true);
      return;
    }
  }
  ::ssasr::host50::MarksMissed(kTouchBit.at[bit], marked);
}

[[gnu::always_inline]] inline uint64_t DifferingChunks(uint64_t bits, const u8 *bytes, const u8 *shadow, bool neon) {
  for (uint64_t m = bits; m; m &= m - 1) {
    const u32 at = kTouchBit.at[std::countr_zero(m)];
    __builtin_prefetch(bytes + at);
    __builtin_prefetch(shadow + at);
  }
  uint64_t differ = 0;
  for (uint64_t m = bits & ~kTouchBit.short_bits; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    const u32 at = kTouchBit.at[b];
    differ |= uint64_t(banjo::renut_gpu::Line64Differs(bytes + at, shadow + at, neon)) << b;
  }
  for (uint64_t m = bits & kTouchBit.short_bits; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    const u32 at = kTouchBit.at[b];
    differ |= uint64_t(ShortChunkDiffers(bytes + at, shadow + at, DeltaChunkSize(kTouchBit.chunk[b]))) << b;
  }
  return differ;
}

inline uint64_t ChangedGroups(uint64_t dirty, const u8 *bytes, const u8 *shadow, u32 base, bool neon) {
  if (dirty & (dirty - 1)) {
    for (uint64_t m = dirty; m; m &= m - 1) {
      const u32 at = base + (63 - u32(std::countr_zero(m))) * kDeltaUnitBytes;
      __builtin_prefetch(bytes + at);
      __builtin_prefetch(shadow + at);
    }
  }
  uint64_t changed = 0;
  for (uint64_t m = dirty; m; m &= m - 1) {
    const u32 bit = u32(std::countr_zero(m));
    const u32 at = base + (63 - bit) * kDeltaUnitBytes;
    changed |= uint64_t(banjo::renut_gpu::Line64Differs(bytes + at, shadow + at, neon)) << bit;
  }
  return changed;
}

[[gnu::cold, gnu::noinline]] void LearnMarkMiss(u32 bit, uint64_t marks) {
  g_marks_learned |= uint64_t(1) << bit;
  g_delta.learned = g_marks_learned;
  const int learned = std::popcount(g_marks_learned);
  static const int most = REXCVAR_GET(renut_marks_learn_most);
  RGPU_WARN("[renut] renut_marks_learn: device chunk +{} (0x{:X}) changed with no mark (marks {:016X}): compared at "
            "every marked delta from now on ({} chunks learned of {}){}. For the game's toml: "
            "ssasr_renut_host50_always_compare = \"{}\"",
            kTouchBit.at[bit], kTouchBit.at[bit], marks, learned, most,
            learned > most ? "; too many: the marked compare is off for the rest of the run" : "",
            marked_compare::ListText(AlwaysCompareBits() | g_marks_learned, kTouchBit.at));
  if (learned > most)
    ::ssasr::host50::g_marks_failed.store(true, std::memory_order_relaxed);
}

[[gnu::hot]] void MarkedDelta(u32 device_va, d3d::Device *device, const u8 *bytes, DrawCapture *capture) {
  namespace h50 = ::ssasr::host50;
  if (g_delta.out_prefetch) {
    const u8 *const out_data = capture->state.data();
    const size_t ahead = std::min<size_t>(capture->state.capacity(), 512);
    for (size_t k = 0; k < ahead; k += 64)
      __builtin_prefetch(out_data + k, 1);
  }
  DeltaChain &c = g_delta;
  const bool neon = NeonCompareOn();
  uint64_t &marks = DeltaMarksOf(device_va);
  const uint64_t touched = marks & kReadTouchBits;
  marks = 0;
  const uint64_t tag_states = uint64_t(device->m_Pending[2]), tag_fetch = uint64_t(device->m_Pending[3]),
                 tag_misc = uint64_t(device->m_Pending[4]);
  const uint64_t tagged = (native::TagChunks(tag_states, tag_fetch, tag_misc) & kReadTouchBits) |
                          OwnDeclarationBits(bytes, device_va);
  const uint64_t vs = c.vs | uint64_t(device->m_Pending[0]);
  const uint64_t ps = c.ps | uint64_t(device->m_Pending[1]);
  c.vs = c.ps = 0;
  for (auto &mask : device->m_Pending)
    mask = 0;
  const bool blind = c.blind;
  const uint64_t blind_take = blind ? touched : 0;
  const uint64_t always = AlwaysCompareBits();
  const uint64_t learned = c.learned;
  const uint64_t compare = ((tagged | touched | always) & ~blind_take) | learned;
  uint64_t take = blind_take | DifferingChunks(compare, bytes, c.shadow, neon);
  DrawHot &hot = g_draw_hot;
  const bool hot_on = hot.on;
  const int every = hot_on ? hot.mark_check : h50::MarkCheckEvery();
  u32 &marked_count = hot_on ? hot.marked_deltas : g_marked_deltas;
  const bool check = g_capture_full_check || (hot_on ? hot.verify : h50::VerifyOn()) ||
                     (every > 0 && ++marked_count >= u32(every));
  if (check) {
    marked_count = 0;
    if (h50::CensusOn())
      h50::Add(h50::kMarkChecks);
    const uint64_t missed =
        DifferingChunks(kReadTouchBits & ~(tagged | touched | always | learned), bytes, c.shadow, neon);
    for (uint64_t m = missed; m; m &= m - 1) {
      if (c.learn && !h50::VerifyOn())
        LearnMarkMiss(u32(std::countr_zero(m)), tagged | touched);
      else
        MarkMissed(u32(std::countr_zero(m)), tagged | touched);
    }
    take |= missed;
    if (missed)
      DrawHotMarksFailed();
  }
  if (h50::CensusOn())
    h50::NoteTags(tag_states, tag_fetch, tag_misc, take & ~touched);
  const bool groups_compared = c.groups_compared;
  const uint64_t vs_take = groups_compared ? ChangedGroups(vs, bytes, c.shadow, kDeltaVertexF, neon) : vs;
  const uint64_t ps_take = groups_compared ? ChangedGroups(ps, bytes, c.shadow, kDeltaPixelF, neon) : ps;
  u32 chunk_bytes = u32(std::popcount(take & ~kTouchBit.short_bits)) * kDeltaUnitBytes;
  for (uint64_t m = take & kTouchBit.short_bits; m; m &= m - 1)
    chunk_bytes += DeltaChunkSize(kTouchBit.chunk[std::countr_zero(m)]);
  const u32 groups = u32(std::popcount(vs_take) + std::popcount(ps_take));
  const u32 size = u32(sizeof(DeltaHeader)) + chunk_bytes + groups * kDeltaUnitBytes;
  auto &out = capture->state;
  NoteGrow(kGrowMarked, out.capacity(), size);
  GrowWithRoom(out, size, 2048);
  if (out.size() < size)
    out.resize(size);
  u8 *const begin = out.data();
  u8 *to = begin + sizeof(DeltaHeader);
  DeltaHeader h{};
  for (uint64_t m = take; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    const u32 at = kTouchBit.at[b], i = kTouchBit.chunk[b];
    if (!((kTouchBit.short_bits >> b) & 1)) [[likely]] {
      std::memcpy(c.shadow + at, bytes + at, kDeltaUnitBytes);
      std::memcpy(to, bytes + at, kDeltaUnitBytes);
      to += kDeltaUnitBytes;
    } else {
      const u32 csize = DeltaChunkSize(i);
      std::memcpy(c.shadow + at, bytes + at, csize);
      std::memcpy(to, bytes + at, csize);
      to += csize;
    }
    h.chunks[i / 64] |= uint64_t(1) << (i % 64);
  }
  for (const auto [dirty, base] : {std::pair{vs_take, kDeltaVertexF}, std::pair{ps_take, kDeltaPixelF}}) {
    for (uint64_t m = dirty; m;) {
      const u32 group = u32(std::countl_zero(m));
      const u32 at = base + group * kDeltaUnitBytes;
      std::memcpy(to, bytes + at, kDeltaUnitBytes);
      if (groups_compared)
        std::memcpy(c.shadow + at, bytes + at, kDeltaUnitBytes);
      to += kDeltaUnitBytes;
      m &= ~(uint64_t(1) << (63 - group));
    }
  }
  h.vs = vs_take;
  h.ps = ps_take;
  std::memcpy(begin, &h, sizeof(h));
  capture->snapshot = SnapshotKind::Delta;
  capture->delta_bytes = size;
  ++c.deltas;
  c.bytes += size;
  const u32 chunks = u32(std::popcount(take));
  c.chunks += chunks;
  c.groups += groups;
  if (h50::CensusOn()) {
    h50::Add(h50::kDeltas);
    h50::Add(h50::kChunksMarked, uint64_t(std::popcount(tagged | touched)));
    h50::Add(h50::kChunksCompared, uint64_t(std::popcount(compare)));
    h50::Add(h50::kChunksTaken, chunks);
    h50::Add(h50::kChunksTakenBlind, uint64_t(std::popcount(blind_take)));
    if (!(tagged | touched | vs | ps))
      h50::Add(h50::kEmptyDeltas);
    h50::Add(h50::kGroupsDirty, uint64_t(std::popcount(vs) + std::popcount(ps)));
    h50::Add(h50::kGroupsSame, uint64_t(std::popcount(vs) + std::popcount(ps)) - groups);
    h50::Add(h50::kDeltaBytes, size);
  }
}

struct StageHeader {
  uint64_t compare = 0;
  uint64_t blind = 0;
  uint64_t check = 0;
  uint64_t vs = 0, ps = 0;
  uint64_t marked = 0;
  uint64_t log = 0;
  uint64_t logcheck = 0;
  uint32_t groups_compared = 0;
  uint32_t log_count = 0;
  uint64_t pad[3] = {};
};
static_assert(sizeof(StageHeader) == 96 && sizeof(StageHeader) >= sizeof(DeltaHeader),
              "the staged chunks start at or after the delta's: the compaction never writes ahead of what it reads");
[[gnu::always_inline]] inline u32 TouchChunkBytes(u32 b) {
  return ((kTouchBit.short_bits >> b) & 1) ? DeltaChunkSize(kTouchBit.chunk[b]) : kDeltaUnitBytes;
}
[[gnu::always_inline]] inline u32 TouchBitsBytes(uint64_t bits) {
  u32 n = u32(std::popcount(bits & ~kTouchBit.short_bits)) * kDeltaUnitBytes;
  for (uint64_t m = bits & kTouchBit.short_bits; m; m &= m - 1)
    n += DeltaChunkSize(kTouchBit.chunk[std::countr_zero(m)]);
  return n;
}
std::atomic<uint64_t> g_staged_deltas{0}, g_staged_bytes{0}, g_staged_chunks{0}, g_staged_groups{0};

bool StagingOn() {
  static std::atomic<int8_t> on_latch{0};
  const bool on = ::rex::LatchedFlag(on_latch, [&] { return bool(render_thread::SubmitWorkerOn() && DeltasNarrowOn()); });
  return on;
}

REXCVAR_DEFINE_BOOL(prototype_stage_const_prefetch, true, "Banjo/Enhancements",
                    "Port 676 (prototype-nx): the staged capture's dirty float constant groups are prefetched with "
                    "the chunks' lines (no byte differs). false: the chunks only, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool StageConstPrefetchOn() {
  static const bool on = REXCVAR_GET(prototype_stage_const_prefetch);
  return on;
}

[[gnu::hot]] void StageChunks(DrawCapture *capture, const u8 *bytes, StageHeader &sh) {
  const uint64_t bits = sh.compare | sh.blind | sh.check;
  const uint64_t raw = (bits & ~sh.log) | sh.logcheck;
  const u32 groups_bytes = u32(std::popcount(sh.vs) + std::popcount(sh.ps)) * kDeltaUnitBytes;
  u32 log_count = 0;
  if (sh.log) {
    const native::SetterLog &l = native::g_setter_log;
    for (u32 k = 0; k < l.count; ++k) {
      const native::SetterLogEntry &e = l.entry[k];
      if ((native::TouchBit(e.offset) | native::TouchBit(e.offset + e.size - 1u)) & sh.log)
        ++log_count;
    }
  }
  sh.log_count = log_count;
  const u32 size = u32(sizeof(StageHeader)) + TouchBitsBytes(raw) + log_count * u32(sizeof(native::SetterLogEntry)) +
                   groups_bytes;
  const u32 finished_most = sh.log ? u32(sizeof(DeltaHeader)) + TouchBitsBytes(bits) + groups_bytes : 0;
  for (uint64_t m = raw; m; m &= m - 1)
    __builtin_prefetch(bytes + kTouchBit.at[std::countr_zero(m)]);
  if (StageConstPrefetchOn()) [[likely]] {
    for (const auto [dirty, base] : {std::pair{sh.vs, kDeltaVertexF}, std::pair{sh.ps, kDeltaPixelF}}) {
      for (uint64_t m = dirty; m;) {
        const u32 group = u32(std::countl_zero(m));
        __builtin_prefetch(bytes + base + group * kDeltaUnitBytes);
        m &= ~(uint64_t(1) << (63 - group));
      }
    }
  }
  auto &out = capture->state;
  NoteGrow(kGrowStaged, out.capacity(), std::max(size, finished_most));
  GrowWithRoom(out, std::max(size, finished_most), 2048);
  if (out.size() < std::max(size, finished_most))
    out.resize(std::max(size, finished_most));
  u8 *const begin = out.data();
  std::memcpy(begin, &sh, sizeof(sh));
  u8 *to = begin + sizeof(StageHeader);
  for (uint64_t m = raw; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    const u32 at = kTouchBit.at[b];
    if (!((kTouchBit.short_bits >> b) & 1)) [[likely]] {
      std::memcpy(to, bytes + at, kDeltaUnitBytes);
      to += kDeltaUnitBytes;
    } else {
      const u32 csize = DeltaChunkSize(kTouchBit.chunk[b]);
      std::memcpy(to, bytes + at, csize);
      to += csize;
    }
  }
  if (log_count) {
    const native::SetterLog &l = native::g_setter_log;
    for (u32 k = 0; k < l.count; ++k) {
      const native::SetterLogEntry &e = l.entry[k];
      if ((native::TouchBit(e.offset) | native::TouchBit(e.offset + e.size - 1u)) & sh.log) {
        std::memcpy(to, &e, sizeof(e));
        to += sizeof(e);
      }
    }
  }
  for (const auto [dirty, base] : {std::pair{sh.vs, kDeltaVertexF}, std::pair{sh.ps, kDeltaPixelF}}) {
    for (uint64_t m = dirty; m;) {
      const u32 group = u32(std::countl_zero(m));
      std::memcpy(to, bytes + base + group * kDeltaUnitBytes, kDeltaUnitBytes);
      to += kDeltaUnitBytes;
      m &= ~(uint64_t(1) << (63 - group));
    }
  }
  capture->staged = true;
  capture->snapshot = SnapshotKind::Delta;
  capture->delta_bytes = 0;
  if (::ssasr::host50::On(::ssasr::host50::N(60)))
    g_capture_pool.PrefetchNextStateForWrite(1536);
}

[[gnu::hot]] void MarkedStage(u32 device_va, d3d::Device *device, const u8 *bytes, DrawCapture *capture) {
  namespace h50 = ::ssasr::host50;
  if (h50::On(h50::N(16)) && !h50::On(h50::N(60))) {
    const u8 *const out_data = capture->state.data();
    const size_t ahead = std::min<size_t>(capture->state.capacity(), 512);
    for (size_t k = 0; k < ahead; k += 64)
      __builtin_prefetch(out_data + k, 1);
  }
  DeltaChain &c = g_delta;
  uint64_t &marks = DeltaMarksOf(device_va);
  const uint64_t touched = marks & kReadTouchBits;
  marks = 0;
  const uint64_t st = uint64_t(device->m_Pending[2]), ft = uint64_t(device->m_Pending[3]),
                 mt = uint64_t(device->m_Pending[4]);
  const uint64_t tagged =
      (native::TagChunks(st, ft, mt) & kReadTouchBits) | OwnDeclarationBits(bytes, device_va);
  const uint64_t vs = c.vs | uint64_t(device->m_Pending[0]);
  const uint64_t ps = c.ps | uint64_t(device->m_Pending[1]);
  c.vs = c.ps = 0;
  for (auto &mask : device->m_Pending)
    mask = 0;
  const uint64_t blind_take = h50::On(45) ? touched : 0;
  const uint64_t always = AlwaysCompareBits();
  StageHeader sh;
  sh.compare = (tagged | touched | always) & ~blind_take;
  sh.blind = blind_take;
  const int every = h50::MarkCheckEvery();
  bool check_draw = false;
  if (g_capture_full_check || h50::VerifyOn() || (every > 0 && ++g_marked_deltas >= u32(every))) {
    g_marked_deltas = 0;
    if (h50::CensusOn())
      h50::Add(h50::kMarkChecks);
    sh.check = kReadTouchBits & ~(tagged | touched | always);
    check_draw = true;
  }
  sh.vs = vs;
  sh.ps = ps;
  sh.marked = tagged | touched;
  if (h50::CensusOn()) [[unlikely]] {
    g_n18_draws.fetch_add(1, std::memory_order_relaxed);
    g_n18_raw_chunks.fetch_add(uint64_t(std::popcount(sh.compare | sh.blind | sh.check)), std::memory_order_relaxed);
    if (st | mt | (ft >> 32)) {
      g_n18_state_tagged.fetch_add(1, std::memory_order_relaxed);
      if (st && mt == 0 && (ft >> 32) == 0) {
        g_n18_states_alone.fetch_add(1, std::memory_order_relaxed);
        for (uint64_t bits = st; bits; bits &= bits - 1)
          g_n18_tag_draws[std::countr_zero(bits)].fetch_add(1, std::memory_order_relaxed);
        if (native::g_narrow_tags && (st & ~native::g_narrow_tags) == 0) {
          uint64_t narrow_tag = 0;
          for (uint64_t bits = st; bits; bits &= bits - 1)
            narrow_tag |= native::g_narrow_chunks[std::countr_zero(bits)];
          for (uint32_t bits = uint32_t(ft); bits; bits &= bits - 1)
            narrow_tag |= native::kFetchTagChunks.chunks[31 - std::countr_zero(bits)];
          g_n18_in_map.fetch_add(1, std::memory_order_relaxed);
          g_n18_chunks_now.fetch_add(uint64_t(std::popcount(sh.compare | sh.blind)), std::memory_order_relaxed);
          g_n18_chunks_narrow.fetch_add(uint64_t(std::popcount(((narrow_tag & kReadTouchBits) | touched))),
                                        std::memory_order_relaxed);
        }
      }
    }
  }
  sh.groups_compared = h50::On(5) ? 1 : 0;
  native::SetterLog &setter_log = native::g_setter_log;
  if (native::g_log_slot == native::TouchSlotOf(device_va)) {
    if (!setter_log.overflow && !g_setter_log_failed.load(std::memory_order_relaxed))
      sh.log = touched & ~tagged & ~native::g_log_raw & (sh.compare | sh.blind);
    else
      g_log_overflows.fetch_add(setter_log.overflow ? 1 : 0, std::memory_order_relaxed);
    sh.logcheck = check_draw ? sh.log : 0;
  }
  StageChunks(capture, bytes, sh);
  setter_log.count = 0;
  setter_log.overflow = false;
  native::g_log_raw = 0;
  ++c.deltas;
  if (h50::CensusOn()) {
    h50::Add(h50::kChunksMarked, uint64_t(std::popcount(tagged | touched)));
    h50::Add(h50::kChunksCompared, uint64_t(std::popcount(sh.compare)));
    h50::Add(h50::kChunksTakenBlind, uint64_t(std::popcount(blind_take)));
    if (!(tagged | touched | vs | ps))
      h50::Add(h50::kEmptyDeltas);
    h50::Add(h50::kGroupsDirty, uint64_t(std::popcount(vs) + std::popcount(ps)));
  }
}

[[gnu::hot]] void CompareAllStage(d3d::Device *device, const u8 *bytes, DrawCapture *capture) {
  DeltaChain &c = g_delta;
  const uint64_t vs = c.vs | uint64_t(device->m_Pending[0]);
  const uint64_t ps = c.ps | uint64_t(device->m_Pending[1]);
  c.vs = c.ps = 0;
  for (auto &mask : device->m_Pending)
    mask = 0;
  StageHeader sh;
  sh.compare = kReadTouchBits;
  sh.vs = vs;
  sh.ps = ps;
  sh.groups_compared = 0;
  StageChunks(capture, bytes, sh);
  native::g_setter_log.count = 0;
  native::g_setter_log.overflow = false;
  native::g_log_raw = 0;
  ++c.deltas;
}

void FinishStagedWithLog(DrawCapture *capture, const StageHeader &sh) {
  namespace h50 = ::ssasr::host50;
  DeltaChain &c = g_delta;
  const bool neon = NeonCompareOn();
  u8 *const begin = capture->state.data();
  const uint64_t bits = sh.compare | sh.blind | sh.check;
  const uint64_t raw = (bits & ~sh.log) | sh.logcheck;
  const u8 *raw_at[64] = {};
  const u8 *in = begin + sizeof(StageHeader);
  for (uint64_t m = raw; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    raw_at[b] = in;
    in += TouchChunkBytes(b);
  }
  const u8 *const entries = in;
  in += sh.log_count * sizeof(native::SetterLogEntry);
  const u8 *const groups_in = in;
  alignas(64) static thread_local u8 image[64][kDeltaUnitBytes];
  for (uint64_t m = sh.log; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    std::memcpy(image[b], c.shadow + kTouchBit.at[b], TouchChunkBytes(b));
  }
  for (u32 k = 0; k < sh.log_count; ++k) {
    native::SetterLogEntry e;
    std::memcpy(&e, entries + k * sizeof(native::SetterLogEntry), sizeof(e));
    const u8 *src = reinterpret_cast<const u8 *>(&e.bytes);
    for (u32 j = 0; j < e.size; ++j) {
      const u32 at = u32(e.offset) + j;
      const uint64_t bit = native::TouchBit(at);
      if (bit & sh.log) {
        const u32 b = u32(std::countr_zero(bit));
        image[b][at - kTouchBit.at[b]] = src[j];
      }
    }
  }
  g_log_chunks.fetch_add(uint64_t(std::popcount(sh.log)), std::memory_order_relaxed);
  g_log_entries.fetch_add(sh.log_count, std::memory_order_relaxed);
  const u8 *chunk[64] = {};
  for (uint64_t m = bits; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    chunk[b] = ((sh.log >> b) & 1) ? image[b] : raw_at[b];
  }
  for (uint64_t m = sh.logcheck; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    if (std::memcmp(image[b], raw_at[b], TouchChunkBytes(b)) != 0) {
      chunk[b] = raw_at[b];
      if (!g_setter_log_failed.exchange(true, std::memory_order_relaxed)) {
        std::string where;
        int shown = 0;
        for (u32 j = 0; j < TouchChunkBytes(b) && shown < 8; ++j) {
          if (image[b][j] != raw_at[b][j]) {
            where += fmt::format(" +{:#x}: {:02x} not {:02x};", u32(kTouchBit.at[b]) + j, image[b][j], raw_at[b][j]);
            ++shown;
          }
        }
        u32 touching = 0;
        for (u32 k = 0; k < sh.log_count; ++k) {
          native::SetterLogEntry e;
          std::memcpy(&e, entries + k * sizeof(native::SetterLogEntry), sizeof(e));
          touching += ((native::TouchBit(e.offset) | native::TouchBit(e.offset + e.size - 1u)) >> b) & 1;
        }
        RGPU_WARN("[renut] ssasr thread batch F1: device chunk +{:#x} rebuilt from the setter log differs from the "
                  "device ({} of the draw's {} log entries touch it;{}): the setter log is off for the rest of the run",
                  u32(kTouchBit.at[b]), touching, sh.log_count, where);
      }
    }
  }
  uint64_t take = sh.blind;
  for (uint64_t m = bits & ~sh.blind; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    const u32 at = kTouchBit.at[b];
    const u32 csize = TouchChunkBytes(b);
    const bool differs = csize != kDeltaUnitBytes ? ShortChunkDiffers(chunk[b], c.shadow + at, csize)
                                                  : banjo::renut_gpu::Line64Differs(chunk[b], c.shadow + at, neon);
    if (differs) {
      take |= uint64_t(1) << b;
      if ((sh.check >> b) & 1) {
        MarkMissed(b, sh.marked);
        DrawHotMarksFailed();
      }
    }
  }
  uint64_t taken_groups[2] = {0, 0};
  {
    const u8 *g = groups_in;
    int stage = 0;
    for (const auto [dirty, base] : {std::pair{sh.vs, kDeltaVertexF}, std::pair{sh.ps, kDeltaPixelF}}) {
      for (uint64_t m = dirty; m;) {
        const u32 group = u32(std::countl_zero(m));
        const uint64_t bit = uint64_t(1) << (63 - group);
        if (!sh.groups_compared ||
            banjo::renut_gpu::Line64Differs(g, c.shadow + base + group * kDeltaUnitBytes, neon))
          taken_groups[stage] |= bit;
        g += kDeltaUnitBytes;
        m &= ~bit;
      }
      ++stage;
    }
  }
  alignas(64) static thread_local u8 out_buf[kDeltaMaxBytes];
  DeltaHeader h{};
  u8 *out = out_buf + sizeof(DeltaHeader);
  for (uint64_t m = bits; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    if (!((take >> b) & 1))
      continue;
    const u32 at = kTouchBit.at[b], i = kTouchBit.chunk[b];
    const u32 csize = TouchChunkBytes(b);
    std::memcpy(c.shadow + at, chunk[b], csize);
    std::memcpy(out, chunk[b], csize);
    out += csize;
    h.chunks[i / 64] |= uint64_t(1) << (i % 64);
  }
  {
    const u8 *g = groups_in;
    int stage = 0;
    for (const auto [dirty, base] : {std::pair{sh.vs, kDeltaVertexF}, std::pair{sh.ps, kDeltaPixelF}}) {
      for (uint64_t m = dirty; m;) {
        const u32 group = u32(std::countl_zero(m));
        const uint64_t bit = uint64_t(1) << (63 - group);
        if (taken_groups[stage] & bit) {
          if (sh.groups_compared)
            std::memcpy(c.shadow + base + group * kDeltaUnitBytes, g, kDeltaUnitBytes);
          std::memcpy(out, g, kDeltaUnitBytes);
          out += kDeltaUnitBytes;
        }
        g += kDeltaUnitBytes;
        m &= ~bit;
      }
      ++stage;
    }
  }
  h.vs = taken_groups[0];
  h.ps = taken_groups[1];
  std::memcpy(out_buf, &h, sizeof(h));
  const u32 size = u32(out - out_buf);
  std::memcpy(begin, out_buf, size);
  capture->staged = false;
  const u32 chunks = u32(std::popcount(take));
  const u32 groups = u32(std::popcount(taken_groups[0]) + std::popcount(taken_groups[1]));
  g_staged_deltas.fetch_add(1, std::memory_order_relaxed);
  g_staged_bytes.fetch_add(size, std::memory_order_relaxed);
  g_staged_chunks.fetch_add(chunks, std::memory_order_relaxed);
  g_staged_groups.fetch_add(groups, std::memory_order_relaxed);
  if (h50::CensusOn()) {
    h50::Add(h50::kDeltas);
    h50::Add(h50::kChunksTaken, chunks);
    h50::Add(h50::kGroupsSame, uint64_t(std::popcount(sh.vs) + std::popcount(sh.ps)) - groups);
    h50::Add(h50::kDeltaBytes, size);
  }
}

void FinishStagedCapture(void *arg) {
  namespace h50 = ::ssasr::host50;
  DrawCapture *capture = static_cast<DrawCapture *>(arg);
  DeltaChain &c = g_delta;
  if (capture->snapshot == SnapshotKind::Rebase) {
    PlaceShadowBuffer(GuestPtr<const u8>(capture->staged_va));
    std::memcpy(c.shadow, capture->state.data(), d3d::kDeviceSnapshotSize);
    capture->staged = false;
    return;
  }
  const bool neon = NeonCompareOn();
  u8 *const begin = capture->state.data();
  StageHeader sh;
  std::memcpy(&sh, begin, sizeof(sh));
  if (sh.log) {
    FinishStagedWithLog(capture, sh);
    return;
  }
  const uint64_t bits = sh.compare | sh.blind | sh.check;
  for (uint64_t m = bits; m; m &= m - 1)
    __builtin_prefetch(c.shadow + kTouchBit.at[std::countr_zero(m)]);
  const u8 *in = begin + sizeof(StageHeader);
  uint64_t take = sh.blind;
  for (uint64_t m = bits; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    const u32 at = kTouchBit.at[b];
    const bool is_short = (kTouchBit.short_bits >> b) & 1;
    const u32 csize = is_short ? DeltaChunkSize(kTouchBit.chunk[b]) : kDeltaUnitBytes;
    if (!((sh.blind >> b) & 1)) {
      const bool differs = is_short ? ShortChunkDiffers(in, c.shadow + at, csize)
                                    : banjo::renut_gpu::Line64Differs(in, c.shadow + at, neon);
      if (differs) {
        take |= uint64_t(1) << b;
        if ((sh.check >> b) & 1) {
          MarkMissed(b, sh.marked);
          DrawHotMarksFailed();
        }
      }
    }
    in += csize;
  }
  uint64_t taken_groups[2] = {0, 0};
  const u8 *const groups_in = in;
  {
    const u8 *g = groups_in;
    int stage = 0;
    for (const auto [dirty, base] : {std::pair{sh.vs, kDeltaVertexF}, std::pair{sh.ps, kDeltaPixelF}}) {
      for (uint64_t m = dirty; m;) {
        const u32 group = u32(std::countl_zero(m));
        const uint64_t bit = uint64_t(1) << (63 - group);
        if (!sh.groups_compared ||
            banjo::renut_gpu::Line64Differs(g, c.shadow + base + group * kDeltaUnitBytes, neon))
          taken_groups[stage] |= bit;
        g += kDeltaUnitBytes;
        m &= ~bit;
      }
      ++stage;
    }
  }
  DeltaHeader h{};
  u8 *out = begin + sizeof(DeltaHeader);
  in = begin + sizeof(StageHeader);
  for (uint64_t m = bits; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    const u32 at = kTouchBit.at[b], i = kTouchBit.chunk[b];
    const u32 csize = ((kTouchBit.short_bits >> b) & 1) ? DeltaChunkSize(i) : kDeltaUnitBytes;
    if ((take >> b) & 1) {
      std::memcpy(c.shadow + at, in, csize);
      std::memmove(out, in, csize);
      out += csize;
      h.chunks[i / 64] |= uint64_t(1) << (i % 64);
    }
    in += csize;
  }
  {
    int stage = 0;
    for (const auto [dirty, base] : {std::pair{sh.vs, kDeltaVertexF}, std::pair{sh.ps, kDeltaPixelF}}) {
      for (uint64_t m = dirty; m;) {
        const u32 group = u32(std::countl_zero(m));
        const uint64_t bit = uint64_t(1) << (63 - group);
        if (taken_groups[stage] & bit) {
          if (sh.groups_compared)
            std::memcpy(c.shadow + base + group * kDeltaUnitBytes, in, kDeltaUnitBytes);
          std::memmove(out, in, kDeltaUnitBytes);
          out += kDeltaUnitBytes;
        }
        in += kDeltaUnitBytes;
        m &= ~bit;
      }
      ++stage;
    }
  }
  h.vs = taken_groups[0];
  h.ps = taken_groups[1];
  std::memcpy(begin, &h, sizeof(h));
  capture->staged = false;
  const u32 size = u32(out - begin);
  const u32 chunks = u32(std::popcount(take));
  const u32 groups = u32(std::popcount(taken_groups[0]) + std::popcount(taken_groups[1]));
  g_staged_deltas.fetch_add(1, std::memory_order_relaxed);
  g_staged_bytes.fetch_add(size, std::memory_order_relaxed);
  g_staged_chunks.fetch_add(chunks, std::memory_order_relaxed);
  g_staged_groups.fetch_add(groups, std::memory_order_relaxed);
  if (h50::CensusOn()) {
    h50::Add(h50::kDeltas);
    h50::Add(h50::kChunksTaken, chunks);
    h50::Add(h50::kGroupsSame, uint64_t(std::popcount(sh.vs) + std::popcount(sh.ps)) - groups);
    h50::Add(h50::kDeltaBytes, size);
  }
}

static_assert(kDeltaPixelF == kDeltaVertexF + layout_guard::kStageBytes);
void LayoutGuardInit() {
  const int32_t period = REXCVAR_GET(renut_delta_layout_guard), looks = REXCVAR_GET(renut_delta_layout_guard_looks);
  g_layout_guard.period = period <= 0 ? 0u : uint32_t(std::min<int32_t>(period, 65536));
  g_layout_guard.retire_after = looks <= 0 ? 0u : uint32_t(looks);
}
[[gnu::cold, gnu::noinline]] void LayoutGuardReport(layout_guard::Result r) {
  const layout_guard::Guard &g = g_layout_guard;
  switch (r) {
    case layout_guard::Result::kTripped:
      g_layout_mismatch.store(true, std::memory_order_relaxed);
      g_draw_hot.marked = false;
      RGPU_ERROR("[renut] delta layout guard: float constant groups changed with no dirty mark (vertex {:016X}, pixel "
                 "{:016X}; bit 63 - group) at look {}: this game's float constants are not where d3d.h's Device puts "
                 "them (m_Constants +0x480, VertexShaderF +0x300: device +0x{:X}), or a path lost a mark. The marked "
                 "deltas and the group copies are off from now on{}. Fix d3d.h's layout for this game's XDK "
                 "(renut_delta_layout_guard)",
                 g.unmarked_vs, g.unmarked_ps, g.looks, kDeltaVertexF,
                 StagingOn() ? "; the staged deltas cannot change in a run: set ssasr_submit_worker = false" : "");
      break;
    case layout_guard::Result::kNeverChanges:
      RGPU_WARN("[renut] delta layout guard: {} marked float constant groups over {} looks, and none changed at device "
                "+0x{:X} (d3d.h's VertexShaderF): check this game's XDK device layout (renut_delta_layout_guard)",
                g.marked, g.looks, kDeltaVertexF);
      break;
    case layout_guard::Result::kRetired:
      RGPU_INFO("[renut] delta layout guard: {} clean looks ({} marked groups, {} changed, every change marked): "
                "retired for this run (renut_delta_layout_guard_looks)",
                g.looks, g.marked, g.changed);
      break;
    case layout_guard::Result::kNone:
      break;
  }
}

[[gnu::hot]] DrawCapture *CaptureDelta(u32 device_va, const DrawCall &call) {
  auto *device = GuestPtr<d3d::Device>(device_va);
  if (!device)
    return nullptr;
  DeltaChain &c = g_delta;
  if (!c.guard_ready) [[unlikely]] {
    LayoutGuardInit();
    c.guard_ready = true;
  }
  if (g_layout_guard.period != 0) {
    const layout_guard::Result r =
        g_layout_guard.Note(device, reinterpret_cast<const u8 *>(device) + kDeltaVertexF,
                            c.vs | uint64_t(device->m_Pending[0]), c.ps | uint64_t(device->m_Pending[1]));
    if (r != layout_guard::Result::kNone) [[unlikely]]
      LayoutGuardReport(r);
  }
  const bool rebase = c.device.load(std::memory_order_relaxed) != device;
  DrawCapture *capture =
      (g_capture_big_next || rebase) && ::ssasr::host50::On(::ssasr::host50::N(23))
          ? g_capture_pool.TakeBig(rebase ? CapturePool::BigNeed::kState : CapturePool::BigNeed::kVertices)
          : g_capture_pool.Take(true);
  capture->call = call;
  capture->call.up_vertices = nullptr;
  capture->call.up_indices = nullptr;
  const auto *bytes = reinterpret_cast<const u8 *>(device);
  if (c.kick_notes || rebase)
    SasrtNoteKickStreams(bytes);
  static int stack_mode = 0;
  if (!stack_mode) [[unlikely]]
    stack_mode = StackHeaderModeNow();
  if (g_draw_hot.stack_fast) {
    u32 w[5];
    std::memcpy(w, bytes + d3d::kDeviceOffsetRenderTargets, 16);
    std::memcpy(w + 4, bytes + d3d::kDeviceOffsetDepthStencil, 4);
    u32 any = 0;
    for (const u32 v : w)
      any |= u32((__builtin_bswap32(v) >> 28) == 7u);
    if (!any)
      capture->stack_headers.count = 0;
    else
      CaptureStackHeaders(bytes, capture->stack_headers);
  } else if (stack_mode == 1 && ::ssasr::host50::On(17))
    capture->stack_headers.count = 0;
  else
    CaptureStackHeaders(bytes, capture->stack_headers);
  const bool staging = StagingOn();
  if (rebase) {
    for (auto &mask : device->m_Pending)
      mask = 0;
    TakeDeltaMarks(device_va);
    NoteGrow(kGrowRebase, capture->state.capacity(), d3d::kDeviceSnapshotSize);
    capture->state.assign(bytes, bytes + d3d::kDeviceSnapshotSize);
    PlaceDeltaShadow(device_va, bytes, staging);
    c.marked = banjo::renut_gpu::g_ab_off_plain != 593;
    c.learn = MarksLearnOn();
    c.learned = c.learn ? g_marks_learned : 0;
    c.verify = DeltasVerifyOn();
    c.kick_notes = SasrtKickNotesOn();
    c.next_delta_prefetch = NextDeltaPrefetchKey() && banjo::renut_gpu::g_ab_off_plain != 601;
    c.blind = ::ssasr::host50::On(45) || (MarksBlindTakeKey() && banjo::renut_gpu::g_ab_off_plain != 596);
    c.groups_compared =
        ::ssasr::host50::On(5) && !(GroupsUncomparedKey() && banjo::renut_gpu::g_ab_off_plain != 597);
    c.fallback_groups = c.groups_compared && FallbackGroupsKey();
    c.out_prefetch = ::ssasr::host50::On(::ssasr::host50::N(16)) &&
                     !(DeltaOutPrefetchOffKey() && banjo::renut_gpu::g_ab_off_plain != 594);
    if (staging) {
      capture->staged = true;
      capture->staged_va = device_va;
    } else {
      std::memcpy(c.shadow, bytes, d3d::kDeviceSnapshotSize);
    }
    c.device.store(device, std::memory_order_relaxed);
    c.vs = c.ps = 0;
    capture->snapshot = SnapshotKind::Rebase;
    ++c.rebases;
    c.bytes += d3d::kDeviceSnapshotSize;
  } else if (c.marked && MarkedDeltasHot(g_draw_hot, device_va)) {
    if (staging)
      MarkedStage(device_va, device, bytes, capture);
    else
      MarkedDelta(device_va, device, bytes, capture);
  } else if (staging) {
    CompareAllStage(device, bytes, capture);
  } else {
    uint64_t vs = c.vs | uint64_t(device->m_Pending[0]);
    uint64_t ps = c.ps | uint64_t(device->m_Pending[1]);
    c.vs = c.ps = 0;
    for (auto &mask : device->m_Pending)
      mask = 0;
    if (c.fallback_groups) {
      const bool neon_groups = NeonCompareOn();
      vs = ChangedGroups(vs, bytes, c.shadow, kDeltaVertexF, neon_groups);
      ps = ChangedGroups(ps, bytes, c.shadow, kDeltaPixelF, neon_groups);
      for (const auto [changed, base] : {std::pair{vs, kDeltaVertexF}, std::pair{ps, kDeltaPixelF}})
        for (uint64_t m = changed; m; m &= m - 1) {
          const u32 at = base + (63 - u32(std::countr_zero(m))) * kDeltaUnitBytes;
          std::memcpy(c.shadow + at, bytes + at, kDeltaUnitBytes);
        }
    }
    std::vector<u8> &out = capture->state;
    const bool small = SmallCapturesOn();
    if (!small && out.size() < kDeltaMaxBytes)
      out.resize(kDeltaMaxBytes);
    u8 *const begin = small ? c.scratch : out.data();
    u8 *to = begin + sizeof(DeltaHeader);
    DeltaHeader h{};
    u32 chunks = 0;
    const auto take = [&](u32 i) {
      const u32 at = DeltaChunkOffset(i), size = DeltaChunkSize(i);
      if (size == kDeltaUnitBytes) {
        std::memcpy(c.shadow + at, bytes + at, kDeltaUnitBytes);
        std::memcpy(to, bytes + at, kDeltaUnitBytes);
      } else if (DeltaCopiesOn()) {
        ShortChunkCopy(c.shadow + at, bytes + at, size);
        ShortChunkCopy(to, bytes + at, size);
      } else {
        std::memcpy(c.shadow + at, bytes + at, size);
        std::memcpy(to, bytes + at, size);
      }
      to += size;
      h.chunks[i / 64] |= uint64_t(1) << (i % 64);
      ++chunks;
    };
    const bool narrow = DeltasNarrowOn();
    if (DeltaMasksOn()) {
      const DeltaRuns &runs = narrow ? kDeltaReadRuns : kDeltaAllRuns;
      for (u32 r = 0; r < runs.count; ++r) {
        const DeltaRun &run = runs.run[r];
        const u32 at = DeltaChunkOffset(run.first);
        uint32_t mask = run.short_chunk ? uint32_t(ShortChunkDiffers(bytes + at, c.shadow + at, DeltaChunkSize(run.first)))
                                        : banjo::renut_gpu::Lines64DifferMask(bytes + at, c.shadow + at, run.count);
        for (; mask; mask &= mask - 1)
          take(run.first + u32(std::countr_zero(mask)));
      }
    } else {
      const DeltaChunkList &list = narrow ? kDeltaReadChunks : kDeltaAllChunks;
      const bool neon = NeonCompareOn();
      for (u32 k = 0; k < list.count; ++k) {
        const u32 i = list.index[k];
        const u32 at = DeltaChunkOffset(i), size = DeltaChunkSize(i);
        const bool differs = size == kDeltaUnitBytes ? banjo::renut_gpu::Line64Differs(bytes + at, c.shadow + at, neon)
                                                     : std::memcmp(bytes + at, c.shadow + at, size) != 0;
        if (differs)
          take(i);
      }
    }
    for (const auto [dirty, base] : {std::pair{vs, kDeltaVertexF}, std::pair{ps, kDeltaPixelF}}) {
      ForEachGroupRun(dirty, [&](u32 first, u32 count) {
        if (DeltaCopiesOn()) {
          const u8 *src = bytes + base + first * kDeltaUnitBytes;
          for (u32 k = 0; k < count; ++k, to += kDeltaUnitBytes, src += kDeltaUnitBytes)
            std::memcpy(to, src, kDeltaUnitBytes);
          return;
        }
        const u32 group_bytes = count * kDeltaUnitBytes;
        std::memcpy(to, bytes + base + first * kDeltaUnitBytes, group_bytes);
        to += group_bytes;
      });
    }
    h.vs = vs;
    h.ps = ps;
    std::memcpy(begin, &h, sizeof(h));
    if (small) {
      NoteGrow(kGrowDelta, out.capacity(), size_t(to - begin));
      out.assign(begin, to);
    }
    capture->snapshot = SnapshotKind::Delta;
    capture->delta_bytes = u32(to - begin);
    ++c.deltas;
    c.bytes += uint64_t(to - begin);
    c.chunks += chunks;
    c.groups += uint64_t(std::popcount(vs) + std::popcount(ps));
  }
  if (c.verify)
    capture->verify.assign(bytes, bytes + d3d::kDeviceSnapshotSize);
  return capture;
}

}

std::string TwinQueueCensus() {
  return fmt::format("; held {}: queued with its twin {}, alone before another draw {} ({} tessellated), alone before "
                     "other work {}",
                     g_twin_holds.load(std::memory_order_relaxed), g_twin_pairs_queued.load(std::memory_order_relaxed),
                     g_twin_flush_draw.load(std::memory_order_relaxed),
                     g_twin_flush_draw_tess.load(std::memory_order_relaxed),
                     g_twin_flush_hook.load(std::memory_order_relaxed));
}

void SnapshotDeltasNewFrame() {
  RefreshDrawHot();
  if (!DeltasOn())
    return;
  std::lock_guard lock(g_delta.mutex);
  g_delta.device.store(nullptr, std::memory_order_relaxed);
}

void NoteDrawBindingsChanged() { g_draw_hot.binding_gen.fetch_add(1, std::memory_order_release); }

void ForgetSnapshotDeltas(const void *device) {
  if (!DeltasOn())
    return;
  if (g_delta.device.load(std::memory_order_relaxed) != device)
    return;
  std::lock_guard lock(g_delta.mutex);
  g_delta.device.store(nullptr, std::memory_order_relaxed);
  g_layout_guard.Restart(device);
}

std::string SnapshotDeltaReport() {
  if (!DeltasOn())
    return {};
  uint64_t deltas, rebases, bytes, chunks, groups, whole, narrowed, narrowed_bytes, narrowed_prefix, cross;
  {
    std::lock_guard lock(g_delta.mutex);
    whole = g_delta.whole;
    g_delta.whole = 0;
    cross = g_delta.cross;
    g_delta.cross = 0;
    narrowed = g_delta.narrowed;
    narrowed_bytes = g_delta.narrowed_bytes;
    narrowed_prefix = g_delta.narrowed_prefix_bytes;
    g_delta.narrowed = g_delta.narrowed_bytes = g_delta.narrowed_prefix_bytes = 0;
    deltas = g_delta.deltas;
    rebases = g_delta.rebases;
    bytes = g_delta.bytes;
    chunks = g_delta.chunks;
    groups = g_delta.groups;
    g_delta.deltas = g_delta.rebases = g_delta.bytes = g_delta.chunks = g_delta.groups = 0;
  }
  bytes += g_staged_bytes.exchange(0, std::memory_order_relaxed);
  chunks += g_staged_chunks.exchange(0, std::memory_order_relaxed);
  groups += g_staged_groups.exchange(0, std::memory_order_relaxed);
  const uint64_t staged_done = g_staged_deltas.exchange(0, std::memory_order_relaxed);
  const uint64_t draws = deltas + rebases;
  if (!draws)
    return {};
  const double per_delta = double(std::max<uint64_t>(deltas, 1));
  std::string line = fmt::format(
      "device snapshots (banjo_renut_snapshot_deltas): {} draws, {:.0f} bytes kept a draw on average (the whole device "
      "is {}); {:.1f} chunks and {:.1f} constant groups a delta; {} whole copies (the frames' first draws); {} "
      "Begin*Vertices draws as whole copies ({} of them narrowed to their shaders' float constants, {:.0f} bytes a "
      "copy, {:.0f} with the prefixes alone; banjo_renut_deferred_narrow; {} checked on the render thread, {} drawn "
      "with other shaders since the start); their vertex data {} draws, {:.0f} KB (#52's census)",
      draws, double(bytes) / double(draws), d3d::kDeviceSnapshotSize, double(chunks) / per_delta,
      double(groups) / per_delta, rebases, whole, narrowed,
      narrowed ? double(narrowed_bytes) / double(narrowed) : 0.0,
      narrowed ? double(narrowed_prefix) / double(narrowed) : 0.0,
      g_narrow_checked.exchange(0, std::memory_order_relaxed),
      g_narrow_differ.load(std::memory_order_relaxed),
      g_deferred_vertex_draws.exchange(0, std::memory_order_relaxed),
      double(g_deferred_vertex_bytes.exchange(0, std::memory_order_relaxed)) / 1024.0);
  if (DeferredChainOn())
    line += fmt::format("; Begin*Vertices deltas in the chain (banjo_renut_deferred_chain), {} draws of another device "
                        "made whole while one waited", cross);
  line += DrawerCensus();
  line += WordCensusReport();
  if (MaterialKeyOn() || MaterialClassesOn())
    line += MaterialCensusReport();
  if (const uint64_t wd = g_word_fields_deltas.exchange(0, std::memory_order_relaxed))
    line += fmt::format("; fields by changed words (renut_chain_word_fields) {} deltas, {} with fewer fields than their "
                        "chunks", wd, g_word_fields_narrowed.exchange(0, std::memory_order_relaxed));
  if (const uint64_t checked = g_immediate_key_checked.exchange(0, std::memory_order_relaxed))
    line += fmt::format("; packet keys kept a delta at a time checked {}, differ {}", checked,
                        g_immediate_key_differ.load(std::memory_order_relaxed));
  if (StagingOn())
    line += fmt::format("; {} deltas staged and finished on the submit worker", staged_done);
  if (render_thread::SetterLogOn())
    line += fmt::format("; setter log: {} chunks rebuilt from {} entries, {} draws overflowed{}",
                        g_log_chunks.exchange(0, std::memory_order_relaxed),
                        g_log_entries.exchange(0, std::memory_order_relaxed),
                        g_log_overflows.exchange(0, std::memory_order_relaxed),
                        g_setter_log_failed.load(std::memory_order_relaxed) ? " (OFF: a rebuilt chunk differed)" : "");
  line += render_thread::SubmitWorkerReport();
  if (::ssasr::host50::CensusOn()) {
    line += GrowReport();
    line += N18Report();
  } else {
    line += fmt::format("; capture pool: {} made, {} deleted, {:.1f} MB held",
                        g_pool_new.exchange(0, std::memory_order_relaxed),
                        g_pool_deleted.exchange(0, std::memory_order_relaxed),
                        double(g_capture_pool.HeldBytesNow()) / 1048576.0);
  }
  line += fmt::format("; whole copies measured against the chain's device {}, chain draws resumed after them {} "
                      "(renut_chain_resume, A/B 541)",
                      g_resume_wholes.exchange(0, std::memory_order_relaxed),
                      g_resume_chains.exchange(0, std::memory_order_relaxed));
  if (DeltasVerifyOn())
    line += fmt::format(" (verify: {} checked, {} differ)", g_resume_verified.exchange(0, std::memory_order_relaxed),
                        g_resume_differ.load(std::memory_order_relaxed));
  if (DeltasVerifyOn()) {
    line += fmt::format("; verify: {} draws checked, {} differ", g_delta_verified.exchange(0, std::memory_order_relaxed),
                        g_delta_differ.exchange(0, std::memory_order_relaxed));
  }
  return line;
}

[[gnu::hot]] void PrefetchDeltaLines(u32 device_va) {
  const u8 *device = GuestPtr<const u8>(device_va);
  if (!device)
    return;
  if (g_delta.marked && MarkedDeltasHot(g_draw_hot, device_va))
    return;
  const DeltaRuns &runs = DeltasNarrowOn() ? kDeltaReadRuns : kDeltaAllRuns;
  if (DeltaCopiesOn()) {
    if (g_delta.device.load(std::memory_order_relaxed) != reinterpret_cast<const d3d::Device *>(device))
      return;
    for (u32 r = 0; r < runs.count; ++r) {
      const u32 at = DeltaChunkOffset(runs.run[r].first);
      for (u32 k = 0; k < runs.run[r].count; k += 4)
        __builtin_prefetch(device + at + k * kDeltaUnitBytes);
    }
    return;
  }
  const bool shadow = !StagingOn();
  for (u32 r = 0; r < runs.count; ++r) {
    const u32 at = DeltaChunkOffset(runs.run[r].first);
    for (u32 k = 0; k < runs.run[r].count; ++k) {
      __builtin_prefetch(device + at + k * kDeltaUnitBytes);
      if (shadow)
        __builtin_prefetch(g_delta.shadow + at + k * kDeltaUnitBytes);
    }
  }
}

REXCVAR_DEFINE_INT32(renut_ring_backlog_cap, 0, "Renut",
                     "Renut's renderer: the game thread waits at a draw (at most 2 ms) while more than this many items "
                     "are queued for the render thread, so the draws' captures are still in the cache when read. 0: "
                     "no cap. In-run A/B 518")
    .range(0, 16384)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
[[gnu::cold, gnu::noinline]] void WaitForBacklog(uint64_t cap) {
  const auto start = std::chrono::steady_clock::now();
  const auto until = start + std::chrono::milliseconds(2);
  do {
    RunReadyCallbacks();
    std::this_thread::yield();
  } while (render_thread::Backlog() > cap / 2 && std::chrono::steady_clock::now() < until);
  render_thread::NoteBacklogWait(uint64_t(
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count()));
}
uint64_t g_backlog_cap = ~uint64_t(0);
[[gnu::hot]] void QueueDraw(u32 device_va, const DrawCall &call, u32 up_vertex_bytes, u32 up_index_bytes) {
  {
    uint64_t cap = g_backlog_cap;
    if (cap == ~uint64_t(0)) [[unlikely]]
      cap = g_backlog_cap = uint64_t(REXCVAR_GET(renut_ring_backlog_cap));
    static u32 tick = 0;
    if (cap && (++tick & 31u) == 0 && banjo::renut_gpu::g_ab_off_plain != 518 && render_thread::Backlog() > cap)
      WaitForBacklog(cap);
  }
  struct HbScope {
    bool on;
    uint64_t t0;
    ~HbScope() {
      if (on) {
        ::renut::gpu::host_batch::Add(::renut::gpu::host_batch::kImmediateDraws);
        ::renut::gpu::host_batch::Add(::renut::gpu::host_batch::kImmediateTicks, ::renut::gpu::host_batch::Ticks() - t0);
      }
    }
  } hb_scope{::renut::gpu::host_batch::CensusOn(),
             ::renut::gpu::host_batch::CensusOn() ? ::renut::gpu::host_batch::Ticks() : 0};
  NoteDrawer(device_va);
  namespace h50 = ::ssasr::host50;
  struct H50Scope {
    uint64_t t0;
    ~H50Scope() {
      if (t0) {
        h50::Add(h50::kDrawCalls);
        h50::Add(h50::kDrawTicks, h50::Ticks() - t0);
      }
    }
  } h50_scope{h50::CensusOn() ? h50::Ticks() : 0};
  const bool deltas = DeltasOn();
  const DrawHot &hot = DrawHotNow();
  if (hot.on ? deltas && !(g_delta.marked && hot.marked && DeltaMarksSink(device_va)) && hot.delta_prefetch
             : deltas && DeltaPrefetchOn() && !(g_delta.marked && MarkedDeltasOn(device_va)))
    PrefetchDeltaLines(device_va);
  if (!((hot.on ? hot.fast15 : h50::On(15) && HookFastPathsOn()) && RecordedVerticesNoneFor(device_va) &&
        DeferredOf(device_va).load(std::memory_order_relaxed) == 0))
    FlushDeferredVertices(device_va);
  RunReadyCallbacks();
  std::unique_lock<ChainMutex> chain;
  if (deltas)
    chain = std::unique_lock<ChainMutex>(g_delta.mutex);
  const bool cross = deltas && g_delta.deferred_device && g_delta.deferred_device != device_va;
  if (cross)
    ++g_delta.cross;
  const uint64_t capture_t0 = h50::CensusOn() ? h50::Ticks() : 0;
  if (deltas)
    g_capture_big_next = !cross && call.up_vertices && up_vertex_bytes + up_index_bytes >= 2048;
  DrawCapture *capture = deltas && !cross ? CaptureDelta(device_va, call) : Capture(device_va, call);
  if (deltas)
    g_capture_big_next = false;
  if (capture_t0)
    h50::Add(h50::kCaptureTicks, h50::Ticks() - capture_t0);
  if (!capture)
    return;
  if (call.up_vertices) {
    NoteGrow(kGrowUpVertices, capture->vertices.capacity(), up_vertex_bytes);
    GrowWithRoom(capture->vertices, up_vertex_bytes, 1024);
    capture->vertices.assign(call.up_vertices, call.up_vertices + up_vertex_bytes);
  }
  if (call.up_indices) {
    NoteGrow(kGrowUpIndices, capture->indices.capacity(), up_index_bytes);
    GrowWithRoom(capture->indices, up_index_bytes, 1024);
    capture->indices.assign(call.up_indices, call.up_indices + up_index_bytes);
  }
  if (const auto *guest_device = GuestPtr<const u8>(device_va)) {
    u32 vs_word;
    std::memcpy(&vs_word, guest_device + d3d::kDeviceOffsetVertexShader, 4);
    static u32 cached_vs = 0, cached_id = 0, cached_gen = ~0u;
    const u32 vs = __builtin_bswap32(vs_word);
    if (hot.on) {
      DrawHot &h = g_draw_hot;
      if (h.h9) {
        const u32 gen = h.binding_gen.load(std::memory_order_relaxed);
        if (vs != h.cached_vs || gen != h.cached_gen) {
          std::atomic_thread_fence(std::memory_order_acquire);
          h.cached_id = LastBindingOf(vs);
          h.cached_vs = vs;
          h.cached_gen = gen;
        }
        capture->binding = h.cached_id;
      } else {
        capture->binding = LastBindingOf(vs);
      }
    } else if (::ssasr::host50::On(::ssasr::host50::H(9))) {
      const u32 gen = g_last_binding_gen.load(std::memory_order_relaxed);
      if (vs != cached_vs || gen != cached_gen) {
        std::atomic_thread_fence(std::memory_order_acquire);
        cached_id = LastBindingOf(vs);
        cached_vs = vs;
        cached_gen = gen;
      }
      capture->binding = cached_id;
    } else {
      capture->binding = LastBindingOf(vs);
    }
  }
  if (deltas && !cross && TakeTwinCapture(device_va, call, capture))
    return;
  if (::ssasr::host50::On(::ssasr::host50::N(15)))
    QueueWholeOrDelta(capture);
  else
    QueueCapture(capture);
  if (deltas && g_delta.next_delta_prefetch)
    g_capture_pool.PrefetchNextStateForWrite(256);
}

void QueueDeferredDraw(u32 device_va, const DrawCall &call, const u8 *scratch, u32 bytes,
                       const u8 *index_scratch, u32 index_bytes) {
  NoteDrawer(device_va);
  FlushDeferredVertices(device_va);
  RunReadyCallbacks();
  if (DeltasOn() && DeferredChainOn() && scratch && banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) != 543) {
    std::unique_lock<ChainMutex> chain(g_delta.mutex);
    if (g_delta.deferred_device && g_delta.deferred_device != device_va) {
      ++g_delta.cross;
    } else {
      {
        std::lock_guard lock(g_deferred_mutex);
        auto it = g_deferred.find(device_va);
        if (it != g_deferred.end()) {
          it->second.capture->staged = false;
          g_capture_pool.Give(it->second.capture);
          g_deferred.erase(it);
          DeferredOf(device_va).fetch_sub(1, std::memory_order_acq_rel);
          g_deferred_count.store(g_deferred.size(), std::memory_order_release);
          g_delta.device.store(nullptr, std::memory_order_relaxed);
        }
      }
      g_capture_big_next = true;
      g_capture_full_check = true;
      DrawCapture *capture = CaptureDelta(device_va, call);
      g_capture_big_next = false;
      g_capture_full_check = false;
      if (!capture)
        return;
      std::lock_guard lock(g_deferred_mutex);
      if (!g_deferred.count(device_va))
        DeferredOf(device_va).fetch_add(1, std::memory_order_acq_rel);
      g_deferred[device_va] = {capture, scratch, bytes, index_scratch, index_bytes};
      g_deferred_count.store(g_deferred.size(), std::memory_order_release);
      g_delta.deferred_device = device_va;
      return;
    }
  }
  DrawCapture *capture = nullptr;
  {
    std::unique_lock<ChainMutex> chain;
    if (DeltasOn())
      chain = std::unique_lock<ChainMutex>(g_delta.mutex);
    capture = CaptureDeferred(device_va, call);
    if (DeltasOn())
      ++g_delta.whole;
  }
  if (!capture)
    return;
  if (!scratch) {
    g_capture_pool.Give(capture);
    return;
  }
  std::lock_guard lock(g_deferred_mutex);
  if (!g_deferred.count(device_va))
    DeferredOf(device_va).fetch_add(1, std::memory_order_acq_rel);
  DeferredDraw &slot = g_deferred[device_va];
  g_capture_pool.Give(slot.capture);
  slot = {capture, scratch, bytes, index_scratch, index_bytes};
  g_deferred_count.store(g_deferred.size(), std::memory_order_release);
}

void FlushDeferredVertices(u32 device_va) {
  FlushRecordedVertices(device_va);
  static std::atomic<int8_t> local_latch{0};
  const bool local = ::rex::LatchedFlag(local_latch, [&] { return bool(REXCVAR_GET(blur_renut_flush_fast_local)); });
  if (HookFastPathsOn() && (local ? DeferredOf(device_va).load(std::memory_order_relaxed) == 0
                                  : g_deferred_count.load(std::memory_order_relaxed) == 0))
    return;
  std::unique_lock<ChainMutex> chain;
  if (DeltasOn() && DeferredChainOn())
    chain = std::unique_lock<ChainMutex>(g_delta.mutex);
  DeferredDraw deferred;
  {
    std::lock_guard lock(g_deferred_mutex);
    auto it = g_deferred.find(device_va);
    if (it == g_deferred.end())
      return;
    deferred = std::move(it->second);
    g_deferred.erase(it);
    DeferredOf(device_va).fetch_sub(1, std::memory_order_acq_rel);
    g_deferred_count.store(g_deferred.size(), std::memory_order_release);
  }
  NoteGrow(kGrowDeferred, deferred.capture->vertices.capacity(), deferred.bytes);
  GrowWithRoom(deferred.capture->vertices, deferred.bytes, 8192);
  deferred.capture->vertices.assign(deferred.scratch, deferred.scratch + deferred.bytes);
  if (deferred.index_scratch && deferred.index_bytes)
    deferred.capture->indices.assign(deferred.index_scratch, deferred.index_scratch + deferred.index_bytes);
  g_deferred_vertex_bytes.store(g_deferred_vertex_bytes.load(std::memory_order_relaxed) + deferred.bytes +
                                    deferred.index_bytes,
                                std::memory_order_relaxed);
  g_deferred_vertex_draws.store(g_deferred_vertex_draws.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  QueueCapture(deferred.capture);
  if (chain.owns_lock() && g_delta.deferred_device == device_va)
    g_delta.deferred_device = 0;
}

void QueueClear(u32 device_va, u32 flags, const ClearRect *rect, const float color[4], float depth,
                u32 stencil) {
  FlushDeferredVertices(device_va);
  RunReadyCallbacks();
  const auto *device = GuestPtr<const u8>(device_va);
  if (!device)
    return;
  DrawCapture *args = g_capture_pool.Take();
  ReadResolveTargets(device, args->resolve_targets);
  ReadClearViewport(device, args->clear_viewport);
  args->has_rect = rect != nullptr;
  args->rect = rect ? *rect : ClearRect{};
  std::memcpy(args->color, color, sizeof(args->color));
  args->flags = flags;
  args->depth = depth;
  args->stencil = stencil;
  CaptureStackHeaders(device, args->stack_headers);
  render_thread::Queue([args] {
    SetReplayStackHeaders(args->stack_headers.count ? &args->stack_headers : nullptr);
    ClearTargetsLocked(args->resolve_targets, args->clear_viewport, args->flags,
                       args->has_rect ? &args->rect : nullptr, args->color, args->depth, args->stencil);
    SetReplayStackHeaders(nullptr);
    g_capture_pool.Give(args, true);
  });
}

REXCVAR_DEFINE_BOOL(gracemeria_resolve_halves_merge, true, "Gracemeria/Renderer",
                    "Renut's renderer: two resolves of adjacent halves of a target into the matching halves of one "
                    "texture, one right after the other, go as one resolve (exact; the colour hand-over can take it). "
                    "Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
namespace {
DrawCapture *g_half_held = nullptr;
uint64_t g_half_merged = 0, g_half_alone = 0;
std::chrono::steady_clock::time_point g_half_report{};

void RunResolveCapture(DrawCapture *args) {
  SetReplayStackHeaders(args->stack_headers.count ? &args->stack_headers : nullptr);
  ResolveTargetsLocked(args->resolve_targets, args->flags, args->has_rect ? &args->rect : nullptr,
                       args->dest_texture_va, args->has_dest_format ? &args->dest_format : nullptr,
                       args->dest_x, args->dest_y, args->dest_level, args->dest_slice,
                       args->has_color ? args->color : nullptr, args->depth, args->stencil);
  SetReplayStackHeaders(nullptr);
  g_capture_pool.Give(args, true);
}

void FlushHeldHalf(bool lock_held) {
  DrawCapture *const held = g_half_held;
  g_half_held = nullptr;
  render_thread::g_before_item = nullptr;
  if (!held)
    return;
  ++g_half_alone;
  if (lock_held) {
    RunResolveCapture(held);
  } else {
    std::lock_guard lock(State().mutex);
    RunResolveCapture(held);
  }
}

bool HalfFromOrigin(const DrawCapture &a) {
  if (!(a.has_rect && a.has_dest_format && a.rect.x1 == 0 && a.rect.y1 == 0 && a.rect.x2 > 0 && a.rect.y2 > 0 &&
        a.dest_texture_va && (a.flags == 0 || a.flags == 0x200) && a.dest_x == 0 && a.dest_y == 0 &&
        a.dest_level == 0 && a.dest_slice == 0))
    return false;
  u32 w = 0, h = 0, d = 0;
  TextureFetch::FromHeader(a.dest_format).Size(w, h, d);
  return w == 2 * u32(a.rect.x2) && h == u32(a.rect.y2);
}

bool OtherHalf(const DrawCapture &l, const DrawCapture &r) {
  if (!(r.has_rect && r.flags == l.flags && r.dest_texture_va == l.dest_texture_va && r.rect.x1 == l.rect.x2 &&
        r.rect.y1 == 0 && r.rect.y2 == l.rect.y2 && r.rect.x2 > r.rect.x1 && r.dest_x == l.rect.x2 && r.dest_y == 0 &&
        r.dest_level == 0 && r.dest_slice == 0 && r.has_dest_format == l.has_dest_format &&
        r.has_color == l.has_color && r.depth == l.depth && r.stencil == l.stencil &&
        r.stack_headers.count == l.stack_headers.count))
    return false;
  if (std::memcmp(r.resolve_targets, l.resolve_targets, sizeof(l.resolve_targets)) != 0)
    return false;
  if (l.has_dest_format && std::memcmp(&r.dest_format, &l.dest_format, sizeof(l.dest_format)) != 0)
    return false;
  if (l.has_color && std::memcmp(r.color, l.color, sizeof(l.color)) != 0)
    return false;
  for (u32 i = 0; i < l.stack_headers.count && i < 5; ++i)
    if (r.stack_headers.va[i] != l.stack_headers.va[i] ||
        std::memcmp(&r.stack_headers.desc[i], &l.stack_headers.desc[i], sizeof(l.stack_headers.desc[i])) != 0)
      return false;
  return true;
}

void RunQueuedResolve(DrawCapture *args) {
  static const bool on = REXCVAR_GET(gracemeria_resolve_halves_merge);
  bool merged = false;
  if (DrawCapture *const held = g_half_held) {
    g_half_held = nullptr;
    render_thread::g_before_item = nullptr;
    if (OtherHalf(*held, *args)) {
      args->rect.x1 = 0;
      args->dest_x = 0;
      merged = true;
      ++g_half_merged;
      g_capture_pool.Give(held, true);
    } else {
      ++g_half_alone;
      RunResolveCapture(held);
    }
  }
  if (on && !merged && HalfFromOrigin(*args)) {
    g_half_held = args;
    render_thread::g_before_item = &FlushHeldHalf;
    return;
  }
  RunResolveCapture(args);
  if (on && (g_half_merged || g_half_alone)) {
    const auto now = std::chrono::steady_clock::now();
    if (g_half_report.time_since_epoch().count() == 0) {
      g_half_report = now;
    } else if (now - g_half_report >= std::chrono::seconds(10)) {
      RGPU_INFO("[gracemeria] resolve halves (gracemeria_resolve_halves_merge), 10 s: {} pairs resolved as one, {} "
                "held resolves drawn alone",
                g_half_merged, g_half_alone);
      g_half_merged = g_half_alone = 0;
      g_half_report = now;
    }
  }
}
}

void QueueResolve(u32 device_va, u32 flags, const ClearRect *source_rect, u32 dest_texture_va,
                  i32 dest_x, i32 dest_y, u32 dest_level, u32 dest_slice,
                  const float clear_color[4], float clear_depth, u32 clear_stencil) {
  FlushDeferredVertices(device_va);
  RunReadyCallbacks();
  const auto *device = GuestPtr<const u8>(device_va);
  if (!device)
    return;
  DrawCapture *args = g_capture_pool.Take();
  ReadResolveTargets(device, args->resolve_targets);
  args->has_rect = source_rect != nullptr;
  args->rect = source_rect ? *source_rect : ClearRect{};
  args->has_color = clear_color != nullptr;
  if (clear_color)
    std::memcpy(args->color, clear_color, sizeof(args->color));
  const auto *header = GuestPtr<const d3d::BaseTexture>(dest_texture_va);
  args->has_dest_format = header != nullptr;
  if (header)
    args->dest_format = header->Format;
  args->flags = flags;
  args->dest_texture_va = dest_texture_va;
  args->dest_x = dest_x;
  args->dest_y = dest_y;
  args->dest_level = dest_level;
  args->dest_slice = dest_slice;
  args->depth = clear_depth;
  args->stencil = clear_stencil;
  CaptureStackHeaders(device, args->stack_headers);
  render_thread::QueueResolveWork([args] { RunQueuedResolve(args); });
}

}
