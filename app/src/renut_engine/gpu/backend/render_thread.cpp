#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/ssasr_host50.h"
#include "renut_engine/gpu/stage_census.h"
#include "renut_engine/gpu/host_batch.h"
#include "renut_engine/gpu/sasrt_gpu_round.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>
#include <fmt/format.h>
#include <string>
#include <rex/frame_latency.h>
#include <vector>

#include "renut_engine/perf/frame_stats.h"
#include "renut_engine/gpu/guest/guest_memory.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/ultimate.h"
#include "renut_engine/display_sync.h"

#include <rex/cvar.h>
#include <rex/kernel/guest_block_hook.h>

REXCVAR_DEFINE_INT32(rr6_frames_ahead, 1, "Banjo/Enhancements",
                     "How many frames the game may run ahead of Renut's render thread. 0: the game waits at its Swap "
                     "until the render thread has done the frame. 1: one frame ahead. 2 (blur-nx #37, near-exact): two "
                     "frames ahead (the game may rewrite data the render thread has yet to read)")
    .range(0, int32_t(renut::gpu::render_thread::kMaxFramesAhead))
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(rr6_diag_render_delay_ms, 0, "Banjo/Enhancements",
                     "Diagnostic: each frame's work on the render thread waits this long first, so the PC lags behind "
                     "the game as a console does")
    .range(0, 500)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_done_notify_waiters, true, "Banjo/Enhancements",
                    "Renut's render thread signals its work done (frames, fences, drains) only when a thread waits for "
                    "it: a signal is a kernel call on the Switch even with nobody waiting, and it made one after every "
                    "batch of work. Off: after every batch, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(blur_renut_render_address_wait, true, "Banjo/Renut",
                    "blur-nx (the Renut audit's #11, exact; the Switch): with the lock-free ring, the render thread sleeps "
                    "on an address (svcWaitForAddress) and a push wakes it with svcSignalToAddress, without g_mutex on "
                    "either side (Blur's Game Master: 0.88 % in notify_one waking it). false: g_work_cv, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(blur_renut_done_lockfree, true, "Banjo/Renut",
                    "blur-nx (the Renut audit's #12, exact): the lock-free ring's batch end counts its items and reads "
                    "the done waiters as atomics, taking g_mutex only to wake one (with banjo_renut_done_notify_waiters). "
                    "false: g_mutex at every batch end, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_render_hold_state_lock, true, "Renut",
                    "Renut's render thread keeps State().mutex from one queued draw to the next when the next is "
                    "already published and takes it too (at most 8 in a row), instead of letting it go and taking it "
                    "again between them. Never while it waits for an item. false: each item takes it alone, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_prefetch_next, true, "Banjo/Enhancements",
                    "Renut's render thread asks for the next draw's capture (written on the game thread's core) to be "
                    "brought into its cache while it does the draw before it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_renut_ring_spin_us, 0, "Banjo/Renut",
                     "Experiment: microseconds Renut's render thread looks for new work before it sleeps on an empty "
                     "ring (0: sleeps at once)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(prototype_submit_spin_us, 0, "Banjo/Renut",
                     "Port 675 (prototype-nx, 2026-12-06; off: a console A/B decides): the submit worker looks at its "
                     "empty ring this many microseconds before it sleeps, so the drawing thread's next push finds it "
                     "awake (no wake-up kernel call on the thread that limits the frame). The same items in the same "
                     "order. 0: sleeps at once, as before")
    .range(0, 2000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_renut_wake_batch, 16, "Banjo/Enhancements",
                     "Renut's render thread, when it has caught up and sleeps, is woken by the game's draws only once "
                     "this many are queued (each wake is a kernel call on both threads; the fourth console run woke it "
                     "for almost every draw). Every other item (frames, fences, resources), every wait for it and a "
                     "2 ms timer still wake it at once. 1 or less: every draw wakes it, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_batch_clock, true, "Banjo/Enhancements",
                    "Renut's render thread reads the clock once per batch of work instead of once per item (about "
                    "1,800 items a frame in City Escape); its busy time per frame is the same sum")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(dishonored_renut_lockfree_queue, true, "Banjo/Enhancements",
                    "From dishonored-nx (sa2-nx's): Renut's render thread takes its work from a lock-free ring (one "
                    "compare-and-swap a push) instead of a vector under the queue's mutex, which every draw of the game "
                    "thread took and the render thread took back (two lock round trips a draw on two cores, and the "
                    "wake decision under the lock). Same order, same wakes. Off: the mutex and the vector")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(ssasr_submit_worker, false, "Banjo/Renut",
                    "Every push from a thread other than the render thread goes to a submit ring, in the order of the "
                    "pushes, and a submit worker thread (not the render thread) hands it on to the render thread's "
                    "ring, finishing a staged draw capture first (queued.cpp: the shadow compare, the delta and the "
                    "shadow's upkeep), so the game thread only copies the chunks a draw marked. Exact: the same captures "
                    "in the same order. Needs dishonored_renut_lockfree_queue")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(ssasr_setter_log, false, "Banjo/Renut",
                    "With ssasr_submit_worker: the drawing device's setter writes are logged, and the submit worker "
                    "rebuilds the chunks only the setters wrote from its shadow and the log instead of the game thread "
                    "copying them from the device at the draw (the thread batch F1). Exact; checked at the sparse mark "
                    "check (a difference turns it off for the run)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(ssasr_draw_runs, false, "Banjo/Renut",
                    "With ssasr_submit_worker: the drawing thread's staged draws go to the submit ring in runs of up to "
                    "six, one slot each, claimed at the run's first draw (its place in the order) and published when "
                    "full, before any other push, before a wait for the render thread and before the thread blocks in "
                    "the kernel (the thread batch F3). The same items in the same order. renut-ultimate (2026-11-27): Beautiful Katamari's PC renderer presented no frame with it on (the submit worker and the setter log alone ran right): checked in ssasr-nx only")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(ssasr_submit_worker_core, 2, "Banjo/Renut",
                     "The submit worker's core (ssasr_submit_worker; -1: not pinned). The render thread is on core 1 "
                     "(banjo_ring_core) and the game thread on core 0")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#if defined(__SWITCH__)
extern "C" bool RexSwitchWaitIfEqual(volatile uint32_t* word, uint32_t value, int64_t ns);
extern "C" void RexSwitchWakeAddress(volatile uint32_t* word, int32_t count);
#endif

namespace renut::gpu {
void SettleExportsForFence();
}

namespace renut::gpu::render_thread {

void (*g_before_item)(bool lock_held) = nullptr;

namespace {
const char g_resolve_tag = 0;

using Clock = std::chrono::steady_clock;

using Work = std::unique_ptr<std::function<void()>>;
inline Work MakeWork(std::function<void()> &&f) {
  return f ? std::make_unique<std::function<void()>>(std::move(f)) : Work();
}
struct Item {
  Work work;
  bool locked = true;
  bool submit_draw = false;
  uint16_t prefetch1_lines = 0;
  const void *prefetch[2] = {};
  void (*plain)(void *) = nullptr;
  void *arg = nullptr;
};

REXCVAR_DEFINE_BOOL(renut_ring_prefetch_whole_delta, false, "Renut",
                    "Renut's renderer: the render thread prefetches the next draw's whole capture delta (its length "
                    "given with the item, 24 lines at most), not its first six lines. Prefetches only. In-run A/B 519 "
                    "(off by default: no gain on the console)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
[[gnu::always_inline]] inline bool WholeDeltaPrefetchOn() {
  static const bool on = REXCVAR_GET(renut_ring_prefetch_whole_delta);
  return on && banjo::renut_gpu::g_ab_off_plain != 519;
}
REXCVAR_DEFINE_BOOL(renut_ring_run_delta_lines, false, "Renut",
                    "Renut's renderer, with renut_ring_draw_runs: a run keeps each draw's delta length, and the next "
                    "draw's whole delta (24 lines at most) is prefetched a draw ahead, not its first four lines; a "
                    "run's first draw and single items get their lines past six too (519's loop). Prefetches only. "
                    "In-run A/B 584")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
[[gnu::always_inline]] inline bool RunDeltaLinesOn() {
  static const bool on = REXCVAR_GET(renut_ring_run_delta_lines);
  return on && banjo::renut_gpu::g_ab_off_plain != 584;
}
REXCVAR_DEFINE_BOOL(pgr3_ring_prefetch_l2, true, "PGR3/Renderer",
                    "Renut's render thread asks for the next queued draw's lines into the L2 cache, not the L1. Prefetches only. "
                    "In-run A/B 430")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
[[gnu::always_inline]] inline bool RingPrefetchL2On() {
  return ::banjo::renut_gpu::DrawSwitchValue(::banjo::renut_gpu::kDsPgr3RingL2, [] {
    static const bool on = REXCVAR_GET(pgr3_ring_prefetch_l2);
    return on && banjo::renut_gpu::g_ab_off_plain != 430;
  });
}
inline void PrefetchNextL2(const void *capture, const void *delta, uint32_t delta_lines) {
  if (const auto *a = static_cast<const char *>(capture)) {
    __builtin_prefetch(a, 0, 2);
    __builtin_prefetch(a + 64, 0, 2);
    __builtin_prefetch(a + 128, 0, 2);
  }
  if (const auto *b = static_cast<const char *>(delta))
    for (uint32_t line = 0; line < delta_lines; ++line)
      __builtin_prefetch(b + 64 * line, 0, 2);
}
inline void PrefetchItem(const Item &item) {
  if (RingPrefetchL2On()) {
    PrefetchNextL2(item.prefetch[0], item.prefetch[1], 6);
    return;
  }
  if (const auto *a = static_cast<const char *>(item.prefetch[0])) {
    __builtin_prefetch(a);
    __builtin_prefetch(a + 64);
    __builtin_prefetch(a + 128);
  }
  if (const auto *b = static_cast<const char *>(item.prefetch[1])) {
    __builtin_prefetch(b);
    __builtin_prefetch(b + 64);
    __builtin_prefetch(b + 128);
    __builtin_prefetch(b + 192);
    if (sasrt::gpu_round::On(sasrt::gpu_round::kRt2RingPrefetch)) {
      __builtin_prefetch(b + 256);
      __builtin_prefetch(b + 320);
    }
    if (item.prefetch1_lines > 6 && (WholeDeltaPrefetchOn() || RunDeltaLinesOn())) {
      const uint32_t lines = item.prefetch1_lines < 24 ? item.prefetch1_lines : 24u;
      for (uint32_t line = 6; line < lines; ++line)
        __builtin_prefetch(b + 64 * line);
    }
  }
}

std::mutex g_mutex;
std::condition_variable g_work_cv;
bool g_render_waiting = false;
std::condition_variable g_done_cv;
std::atomic<int> g_done_waiters{0};
bool DoneNotifyAll() {
  static const bool on = REXCVAR_GET(banjo_renut_done_notify_waiters);
  return !on;
}
std::atomic<uint32_t> g_wake_word{0};
std::atomic<bool> g_stop_flag{false};
bool AddressWakeOn() {
#if defined(__SWITCH__)
  static const bool on = REXCVAR_GET(blur_renut_render_address_wait);
  return on;
#else
  return false;
#endif
}
void WakeRenderAddress() {
#if defined(__SWITCH__)
  g_wake_word.fetch_add(1, std::memory_order_seq_cst);
  RexSwitchWakeAddress(reinterpret_cast<volatile uint32_t *>(&g_wake_word), 1);
#endif
}
size_t WakeBatch() {
  static const size_t n = size_t(std::max(1, int(REXCVAR_GET(banjo_renut_wake_batch))));
  return n;
}
std::vector<Item> g_queue;

struct alignas(64) PushConfig {
  bool lockfree = false;
  bool notify_idle = true;
  bool submit = false;
  size_t wake_batch = 16;
};
PushConfig g_push_config;
bool &g_lockfree = g_push_config.lockfree;
bool LockfreeOn() {
  return g_lockfree;
}
bool &g_notify_idle = g_push_config.notify_idle;
size_t &g_wake_batch = g_push_config.wake_batch;
constexpr uint64_t kRingSlots = uint64_t(1) << 14;
constexpr uint64_t kRingAhead = 8;
#if defined(__aarch64__)
constexpr bool kStoreBarrierPublish = true;
#else
constexpr bool kStoreBarrierPublish = false;
#endif
struct alignas(64) RingSlot {
  std::atomic<uint64_t> seq{0};
  Item item;
};
static_assert(sizeof(RingSlot) == 64, "a ring slot is one cache line (L123)");
RingSlot *g_ring = nullptr;
struct alignas(64) EnqueueLine {
  std::atomic<uint64_t> pos{0};
  std::atomic<uint64_t> next_wake_check{0};
};
EnqueueLine g_enqueue_line;
std::atomic<uint64_t> &g_enqueue = g_enqueue_line.pos;
alignas(64) std::atomic<uint64_t> g_dequeue{0};
struct alignas(64) WaitingLine {
  std::atomic<bool> flag{false};
};
WaitingLine g_waiting_line;
std::atomic<bool> &g_waiting = g_waiting_line.flag;
std::atomic<bool> g_accepting{false};
inline bool RingReady(uint64_t pos) {
  return g_ring[pos & (kRingSlots - 1)].seq.load(std::memory_order_acquire) == pos + 1;
}
inline bool RingReadyHint(uint64_t pos) {
  if (banjo::renut_gpu::g_ab_off_plain == 249) [[unlikely]]
    return RingReady(pos);
  return g_ring[pos & (kRingSlots - 1)].seq.load(std::memory_order_relaxed) == pos + 1;
}
inline bool RingReadySc(uint64_t pos) {
  return g_ring[pos & (kRingSlots - 1)].seq.load(std::memory_order_seq_cst) == pos + 1;
}

REXCVAR_DEFINE_BOOL(renut_ring_draw_runs, true, "Renut",
                    "Renut's renderer: the drawing thread's draws go to the render ring in runs of up to six a slot, "
                    "run as one item by the render thread (claimed at the run's first draw: the same order). In-run "
                    "A/B 530")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_ring_draw_runs_12, true, "Renut",
                    "Renut's renderer, with renut_ring_draw_runs: runs of up to twelve draws, not six. In-run A/B 531")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
constexpr uint32_t kRingRunDraws = 12;
inline int8_t g_ring_runs_12 = -1;
inline uint32_t RingRunLimit() {
  int8_t twelve = g_ring_runs_12;
  if (twelve < 0) [[unlikely]]
    twelve = g_ring_runs_12 = REXCVAR_GET(renut_ring_draw_runs_12) ? 1 : 0;
  return twelve && banjo::renut_gpu::g_ab_off_plain != 531 ? 12u : 6u;
}
constexpr uint64_t kRunClosed = 1u << 7, kRunCount = 0x7Fu;
struct alignas(64) RingDrawRun {
  std::atomic<uint64_t> state{0};
  void (*fn)(void *) = nullptr;
  struct {
    void *arg;
    const void *prefetch1;
  } draw[kRingRunDraws] = {};
  uint8_t lines[kRingRunDraws] = {};
};
static_assert(sizeof(RingDrawRun) == 256, "a ring draw run is four lines");
RingDrawRun *g_ring_runs = nullptr;
std::atomic<uint64_t> g_open_run{0};
std::atomic<uintptr_t> g_ring_run_owner{0};
struct alignas(64) RingRunState {
  uint64_t pos = UINT64_MAX;
  uint32_t count = 0;
  uint32_t limit = UINT32_MAX;
};
constexpr uintptr_t kRunStates = 64;
RingRunState g_ring_run_states[kRunStates];
REXCVAR_DEFINE_INT32(renut_ring_run_owner_turns, 2048, "Renut",
                     "Renut's renderer, with renut_ring_draw_runs: after how many draws pushed by other threads, none of the "
                     "drawing thread's among them, the next thread to draw becomes the drawing thread (0: never, the first one "
                     "for good). The same draws in the same order")
    .range(0, 1 << 20)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
inline uint32_t RunOwnerTurns() {
  static const uint32_t v = [] {
    const int32_t turns = REXCVAR_GET(renut_ring_run_owner_turns);
    return turns > 0 ? uint32_t(turns) : UINT32_MAX;
  }();
  return v;
}
std::atomic<uint32_t> g_ring_run_others{0};
std::atomic<uint64_t> g_ring_run_turns{0};
std::atomic<uint64_t> g_ring_runs_done{0}, g_ring_run_draws{0}, g_ring_run_closes[4];
inline int8_t g_ring_draw_runs_on = -1;
inline bool RingDrawRunsOn() {
  int8_t on = g_ring_draw_runs_on;
  if (on < 0) [[unlikely]]
    on = g_ring_draw_runs_on = REXCVAR_GET(renut_ring_draw_runs) ? 1 : 0;
  return on && banjo::renut_gpu::g_ab_off_plain != 530;
}
bool CloseRingRun(uint64_t pos, int who, bool wake);
std::once_flag g_start_once;
std::atomic<bool> g_started{false};
std::thread::id g_thread_id;
bool g_running = false;
bool g_stopping = false;
uint64_t g_items_queued = 0;
std::atomic<uint64_t> g_items_done{0};
uint64_t g_frames_queued = 0;
uint64_t g_frames_done = 0;
std::atomic<uint64_t> g_fences_done{0};
uint64_t g_callbacks_reached = 0;
uint64_t g_callbacks_run = 0;
struct PendingFence {
  u32 completion_va;
  u32 fence;
  uint64_t after_callback;
  uint64_t after_reads = 0;
};
std::vector<PendingFence> g_pending_fences;
uint64_t g_reads_wanted = 0, g_reads_done = 0;
struct PendingMark {
  uint64_t after_reads;
  uint64_t callback;
};
std::deque<PendingMark> g_pending_marks;
void TellMarkLocked(const PendingMark &m) {
  if (m.callback) {
    g_callbacks_reached = std::max(g_callbacks_reached, m.callback);
    g_fences_done.fetch_add(1, std::memory_order_release);
  } else {
    ++g_frames_done;
  }
}
void MarkLocked(uint64_t callback) {
  if (g_pending_marks.empty() && g_reads_done >= g_reads_wanted)
    TellMarkLocked({0, callback});
  else
    g_pending_marks.push_back({g_reads_wanted, callback});
}

void WriteFence(u32 completion_va, u32 fence) {
  if (auto *word = GuestPtr<be_u32>(completion_va))
    *word = fence;
  g_fences_done.fetch_add(1, std::memory_order_release);
}

Clock::duration g_busy{};
Clock::time_point g_item_start{};
Clock::duration g_waited{};
thread_local bool t_render_thread = false;
#if defined(__SWITCH__) && defined(__aarch64__)
inline uintptr_t ThreadRegion() {
  uintptr_t tp;
  __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(tp));
  return tp;
}
std::atomic<uintptr_t> g_render_region{0}, g_submit_region{0};
#endif

void Execute(Item &item) {
  if (g_before_item && item.prefetch[0] != &g_resolve_tag) [[unlikely]]
    g_before_item(false);
  ::renut::gpu::census::Scope census_scope(::renut::gpu::census::kRunItem);
  if (item.plain) {
    if (item.locked) {
      std::lock_guard lock(State().mutex);
      item.plain(item.arg);
    } else {
      item.plain(item.arg);
    }
    return;
  }
  if (item.locked) {
    std::lock_guard lock(State().mutex);
    (*item.work)();
  } else {
    (*item.work)();
  }
}

constexpr size_t kRingRun = 256;
uint64_t g_backlog_sum = 0, g_backlog_runs = 0, g_backlog_max = 0;
std::atomic<uint64_t> g_backlog_waits{0}, g_backlog_wait_us{0};
void RunRing() {
  static const bool batch_clock = REXCVAR_GET(banjo_renut_batch_clock);
  static const bool prefetch = REXCVAR_GET(banjo_renut_prefetch_next);
  static const int spin_us = REXCVAR_GET(banjo_renut_ring_spin_us);
  uint64_t pos = g_dequeue.load(std::memory_order_relaxed);
  for (;;) {
    if (g_ring_runs && !RingReady(pos))
      CloseRingRun(pos, 3, false);
    if (spin_us > 0 && !RingReady(pos)) {
      const Clock::time_point until = Clock::now() + std::chrono::microseconds(spin_us);
      while (!RingReady(pos) && Clock::now() < until) {
#if defined(__aarch64__)
        __asm__ volatile("yield");
#endif
      }
    }
    if (!RingReady(pos)) {
      g_waiting.store(true, std::memory_order_seq_cst);
      bool stopping = false;
      if (AddressWakeOn()) {
        const int64_t slice_ns = WakeBatch() > 1 ? 2'000'000 : 100'000'000;
        for (;;) {
          const uint32_t word = g_wake_word.load(std::memory_order_seq_cst);
          if (g_ring_runs)
            CloseRingRun(pos, 3, false);
          if (RingReadySc(pos) || g_stop_flag.load(std::memory_order_acquire))
            break;
#if defined(__SWITCH__)
          RexSwitchWaitIfEqual(reinterpret_cast<volatile uint32_t *>(&g_wake_word), word, slice_ns);
#else
          (void)word;
          (void)slice_ns;
#endif
        }
        stopping = g_stop_flag.load(std::memory_order_acquire);
      } else if (!RingReadySc(pos)) {
        std::unique_lock lock(g_mutex);
        g_render_waiting = true;
        if (WakeBatch() > 1 || g_ring_runs) {
          while (!RingReady(pos) && !g_stopping) {
            g_work_cv.wait_for(lock, std::chrono::milliseconds(2));
            if (g_ring_runs)
              CloseRingRun(pos, 3, false);
          }
        } else {
          g_work_cv.wait(lock, [pos] { return RingReady(pos) || g_stopping; });
        }
        g_render_waiting = false;
        stopping = g_stopping;
      }
      g_waiting.store(false, std::memory_order_relaxed);
      if (!RingReady(pos)) {
        if (stopping)
          break;
        continue;
      }
    }
    const Clock::time_point start = Clock::now();
    if (batch_clock)
      g_item_start = start;
    {
      const uint64_t ahead = g_enqueue.load(std::memory_order_relaxed) - pos;
      g_backlog_sum += ahead;
      ++g_backlog_runs;
      g_backlog_max = std::max(g_backlog_max, ahead);
    }
    size_t n = 0;
    Clock::time_point item_start = start;
    static const bool hold_on = REXCVAR_GET(renut_render_hold_state_lock);
    constexpr uint32_t kHoldItems = 8;
    std::unique_lock<std::mutex> held;
    uint32_t held_items = 0;
    do {
      RingSlot &slot = g_ring[pos & (kRingSlots - 1)];
      if (prefetch && RingReadyHint(pos + 1))
        PrefetchItem(g_ring[(pos + 1) & (kRingSlots - 1)].item);
      if (prefetch && banjo::renut_gpu::g_ab_off_plain != 249)
        __builtin_prefetch(&g_ring[(pos + 2) & (kRingSlots - 1)]);
      if (!batch_clock)
        g_item_start = item_start;
      if (held.owns_lock()) {
        if (g_before_item) [[unlikely]]
          g_before_item(true);
        ::renut::gpu::census::Scope census_scope(::renut::gpu::census::kRunItem);
        slot.item.plain(slot.item.arg);
        ++held_items;
      } else {
        Execute(slot.item);
      }
      slot.item.prefetch1_lines = 0;
      if (slot.item.plain)
        slot.item.plain = nullptr;
      else
        slot.item.work = nullptr;
      slot.seq.store(pos + kRingSlots, std::memory_order_release);
      ++pos;
      g_dequeue.store(pos, std::memory_order_relaxed);
      ++n;
      if (!batch_clock) {
        const Clock::time_point end = Clock::now();
        g_busy += end - item_start;
        item_start = end;
      }
      if (hold_on && banjo::renut_gpu::g_ab_off_plain != 250 && n < kRingRun && held_items < kHoldItems &&
          RingReady(pos)) {
        const Item &next = g_ring[pos & (kRingSlots - 1)].item;
        if (next.plain && next.locked) {
          if (!held.owns_lock()) {
            held = std::unique_lock<std::mutex>(State().mutex);
            held_items = 0;
          }
          continue;
        }
      }
      if (held.owns_lock())
        held.unlock();
      held_items = 0;
    } while (n < kRingRun && RingReady(pos));
    if (held.owns_lock())
      held.unlock();
    if (batch_clock)
      g_busy += Clock::now() - start;
    bool wake;
    static const bool lockfree = REXCVAR_GET(blur_renut_done_lockfree);
    if (lockfree && !DoneNotifyAll()) {
      g_items_done.fetch_add(n, std::memory_order_seq_cst);
      wake = g_done_waiters.load(std::memory_order_seq_cst) > 0;
      if (wake) {
        std::lock_guard lock(g_mutex);
      }
    } else {
      std::lock_guard lock(g_mutex);
      g_items_done += n;
      wake = g_done_waiters > 0 || DoneNotifyAll();
    }
    if (wake)
      g_done_cv.notify_all();
  }
  {
    std::lock_guard lock(g_mutex);
    g_running = false;
  }
  g_accepting.store(false, std::memory_order_release);
  g_done_cv.notify_all();
}

void Run() {
  {
    std::lock_guard lock(g_mutex);
    g_thread_id = std::this_thread::get_id();
  }
#if defined(_WIN32)
  SetThreadDescription(GetCurrentThread(), L"renut render");
#endif
  banjo::renut_gpu::OnRenderThreadStart();
  t_render_thread = true;
#if defined(__SWITCH__) && defined(__aarch64__)
  g_render_region.store(ThreadRegion(), std::memory_order_relaxed);
#endif
  if (LockfreeOn()) {
    RunRing();
    return;
  }
  std::vector<Item> batch;
  for (;;) {
    {
      std::unique_lock lock(g_mutex);
      g_render_waiting = true;
      if (WakeBatch() > 1) {
        while (g_queue.empty() && !g_stopping)
          g_work_cv.wait_for(lock, std::chrono::milliseconds(2));
      } else {
        g_work_cv.wait(lock, [] { return !g_queue.empty() || g_stopping; });
      }
      g_render_waiting = false;
      if (g_queue.empty())
        break;
      batch.swap(g_queue);
    }
    Clock::time_point start = Clock::now();
    static const bool batch_clock = REXCVAR_GET(banjo_renut_batch_clock);
    if (batch_clock) {
      g_item_start = start;
      static const bool prefetch = REXCVAR_GET(banjo_renut_prefetch_next);
      const size_t n = batch.size();
      for (size_t i = 0; i < n; ++i) {
        if (prefetch && i + 1 < n)
          PrefetchItem(batch[i + 1]);
        Execute(batch[i]);
      }
      g_busy += Clock::now() - start;
    } else {
      for (Item &item : batch) {
        g_item_start = start;
        Execute(item);
        const Clock::time_point end = Clock::now();
        g_busy += end - start;
        start = end;
      }
    }
    bool wake;
    {
      std::lock_guard lock(g_mutex);
      g_items_done += batch.size();
      wake = g_done_waiters > 0 || DoneNotifyAll();
    }
    if (wake)
      g_done_cv.notify_all();
    batch.clear();
  }
  {
    std::lock_guard lock(g_mutex);
    g_running = false;
  }
  g_done_cv.notify_all();
}

void StartSubmitWorker();

void Start() {
  std::call_once(g_start_once, [] {
    banjo::renut_gpu::LatchUltimateSwitches();
    InstallLateInput();
    std::lock_guard lock(g_mutex);
    g_running = true;
    g_lockfree = REXCVAR_GET(dishonored_renut_lockfree_queue);
    g_notify_idle = banjo::renut_gpu::QueueNotifyIdleOn();
    g_wake_batch = WakeBatch();
    if (LockfreeOn()) {
      g_ring = new RingSlot[kRingSlots];
      for (uint64_t i = 0; i < kRingSlots; ++i)
        g_ring[i].seq.store(i, std::memory_order_relaxed);
      if (REXCVAR_GET(renut_ring_draw_runs))
        g_ring_runs = new RingDrawRun[kRingSlots];
      StartSubmitWorker();
      g_accepting.store(true, std::memory_order_release);
    }
    banjo::renut_gpu::StartLongLivedThread(Run, 1024 * 1024);
    RGPU_INFO("Render thread started");
  });
  g_started.store(true, std::memory_order_release);
}

void WakeSubmitForWait();

void WakeForWaitLocked() {
  if (LockfreeOn()) {
    WakeSubmitForWait();
    if (AddressWakeOn()) {
      if (g_waiting.load(std::memory_order_seq_cst) && g_ring && RingReady(g_dequeue.load(std::memory_order_relaxed)))
        WakeRenderAddress();
      return;
    }
    if (g_render_waiting && g_ring && RingReady(g_dequeue.load(std::memory_order_relaxed)))
      g_work_cv.notify_one();
    return;
  }
  if (g_render_waiting && !g_queue.empty())
    g_work_cv.notify_one();
}

std::atomic<void (*)()> g_before_push{nullptr};
std::atomic<void (*)()> g_before_push2{nullptr};

REXCVAR_DEFINE_BOOL(renut_push_hot_line, true, "Renut",
                    "Renut's renderer: the draw push's switches read from one cache line, and the tile twin hook "
                    "called only when a draw is held. Off: as before. In-run A/B 611")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
struct alignas(64) PushHot {
  bool on = false;
  bool plain = false;
  bool runs = false;
  bool hook1 = false;
  bool hook2 = false;
  uint32_t run_limit = 12;
  const std::atomic<bool> *hook2_armed = nullptr;
};
PushHot g_push_hot;
[[gnu::always_inline]] inline void BeforePush() {
  const PushHot &ph = g_push_hot;
  if (ph.on) {
    if (!ph.hook1 && !(ph.hook2 && (!ph.hook2_armed || ph.hook2_armed->load(std::memory_order_relaxed)))) [[likely]]
      return;
  } else if (!(g_before_push2.load(std::memory_order_relaxed) || g_before_push.load(std::memory_order_relaxed))) [[likely]]
    return;
  if (t_render_thread)
    return;
  if (void (*hook)() = g_before_push2.load(std::memory_order_relaxed)) [[unlikely]]
    hook();
  if (void (*hook)() = g_before_push.load(std::memory_order_relaxed)) [[unlikely]]
    hook();
}

template <typename Fill>
bool PushRingWith(Fill &&fill, bool draw);

[[gnu::hot]] bool PushRing(Item &&item, bool draw) {
  return PushRingWith([&item](Item &slot_item) { slot_item = std::move(item); }, draw);
}

struct alignas(64) SubSlot {
  std::atomic<uint64_t> seq{0};
  Item item;
  void (*pre)(void *) = nullptr;
};
static_assert(sizeof(SubSlot) == 64, "a submit slot is one cache line");
constexpr uint64_t kSubSlots = uint64_t(1) << 12;
SubSlot *g_sub_ring = nullptr;
EnqueueLine g_sub_enqueue_line;
std::atomic<uint64_t> &g_sub_enqueue = g_sub_enqueue_line.pos;
alignas(64) std::atomic<uint64_t> g_sub_dequeue{0};
alignas(64) std::atomic<uint64_t> g_sub_forwarded{0};
WaitingLine g_sub_waiting_line;
std::atomic<bool> &g_sub_waiting = g_sub_waiting_line.flag;
alignas(64) std::atomic<uint32_t> g_sub_wake_word{0};
std::atomic<bool> g_sub_stop{false};
std::mutex g_sub_mutex;
std::condition_variable g_sub_cv;
std::atomic<uint64_t> g_sub_pre_count{0}, g_sub_sleeps{0}, g_sub_wakes{0}, g_sub_full{0};
thread_local bool t_submit_worker = false;

inline bool SubReady(uint64_t pos) {
  return g_sub_ring[pos & (kSubSlots - 1)].seq.load(std::memory_order_acquire) == pos + 1;
}
inline bool SubReadySc(uint64_t pos) {
  return g_sub_ring[pos & (kSubSlots - 1)].seq.load(std::memory_order_seq_cst) == pos + 1;
}
[[gnu::always_inline]] inline bool SubmitRouted() {
  if (!g_push_config.submit) [[likely]]
    return false;
#if defined(__SWITCH__) && defined(__aarch64__)
  const uintptr_t me = ThreadRegion();
  return me != g_render_region.load(std::memory_order_relaxed) && me != g_submit_region.load(std::memory_order_relaxed);
#else
  return !t_render_thread && !t_submit_worker;
#endif
}
void WakeSubmit() {
  g_sub_wakes.fetch_add(1, std::memory_order_relaxed);
#if defined(__SWITCH__)
  if (AddressWakeOn()) {
    g_sub_wake_word.fetch_add(1, std::memory_order_seq_cst);
    RexSwitchWakeAddress(reinterpret_cast<volatile uint32_t *>(&g_sub_wake_word), 1);
    return;
  }
#endif
  {
    std::lock_guard lock(g_sub_mutex);
  }
  g_sub_cv.notify_one();
}

[[gnu::hot]] SubSlot *SubmitClaim(uint64_t &pos) {
  pos = g_sub_enqueue.load(std::memory_order_relaxed);
  SubSlot *slot;
  for (;;) {
    slot = &g_sub_ring[pos & (kSubSlots - 1)];
    const uint64_t seq = slot->seq.load(std::memory_order_acquire);
    const int64_t diff = int64_t(seq - pos);
    if (diff == 0) {
      if (g_sub_enqueue.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed))
        break;
    } else if (diff < 0) {
      g_sub_full.fetch_add(1, std::memory_order_relaxed);
      if (g_sub_waiting.load(std::memory_order_seq_cst))
        WakeSubmit();
      std::this_thread::yield();
      pos = g_sub_enqueue.load(std::memory_order_relaxed);
    } else {
      pos = g_sub_enqueue.load(std::memory_order_relaxed);
    }
  }
  __builtin_prefetch(&g_sub_ring[(pos + kRingAhead) & (kSubSlots - 1)], 1);
  return slot;
}
void SubmitPublish(SubSlot *slot, uint64_t pos);

#ifndef RENUT_SUBMIT_RUN_DRAWS
#define RENUT_SUBMIT_RUN_DRAWS 6
#endif
constexpr u32 kRunDraws = RENUT_SUBMIT_RUN_DRAWS;
static_assert(kRunDraws == 6 || kRunDraws == 14, "RENUT_SUBMIT_RUN_DRAWS: 6 (two lines a run) or 14 (four)");
struct alignas(64) DrawRun {
  void (*fn)(void *) = nullptr;
  void (*pre)(void *) = nullptr;
  u32 count = 0;
  u32 pad = 0;
  struct {
    void *arg;
    const void *prefetch1;
  } draw[kRunDraws] = {};
};
static_assert(sizeof(DrawRun) == (kRunDraws == 6 ? 128 : 256), "a draw run is two lines, or four");
constexpr uint64_t kRuns = kSubSlots;
DrawRun *g_runs = nullptr;
std::atomic<uintptr_t> g_run_owner{0};
thread_local bool t_run_owner = false;
uint64_t g_run_next = 0;
SubSlot *g_run_slot = nullptr;
uint64_t g_run_pos = 0;
alignas(64) std::atomic<uint64_t> g_runs_done{0};
std::atomic<uint64_t> g_runs_published{0}, g_run_draws{0};
void RunMarker(void *) {}

[[gnu::always_inline]] inline bool RunOwnerIsMe() {
#if defined(__SWITCH__) && defined(__aarch64__)
  const uintptr_t owner = g_run_owner.load(std::memory_order_relaxed);
  return owner && owner == ThreadRegion();
#else
  return t_run_owner;
#endif
}

void FlushRun() {
  SubSlot *const slot = g_run_slot;
  if (!slot)
    return;
  g_run_slot = nullptr;
  DrawRun &run = g_runs[g_run_next % kRuns];
  ++g_run_next;
  slot->item.locked = true;
  slot->item.plain = nullptr;
  slot->item.arg = &run;
  slot->item.prefetch[0] = run.draw[0].arg;
  slot->item.prefetch[1] = run.draw[0].prefetch1;
  slot->item.submit_draw = true;
  slot->pre = &RunMarker;
  g_runs_published.fetch_add(1, std::memory_order_relaxed);
  g_run_draws.fetch_add(run.count, std::memory_order_relaxed);
  SubmitPublish(slot, g_run_pos);
}
[[gnu::always_inline]] inline void FlushRunIfOwner() {
  if (g_runs && g_run_slot && RunOwnerIsMe())
    FlushRun();
}
void FlushRunBeforeBlock() {
  FlushRunIfOwner();
}

template <typename Fill>
[[gnu::hot]] bool SubmitPushWith(Fill &&fill, bool draw, void (*pre)(void *)) {
  FlushRunIfOwner();
  uint64_t pos;
  SubSlot *slot = SubmitClaim(pos);
  fill(slot->item);
  slot->item.submit_draw = draw;
  slot->pre = pre;
  SubmitPublish(slot, pos);
  return true;
}

[[gnu::hot]] void SubmitPublish(SubSlot *slot, uint64_t pos) {
  slot->seq.store(pos + 1, std::memory_order_seq_cst);
  std::atomic<uint64_t> &next = g_sub_enqueue_line.next_wake_check;
  bool wake;
  if (g_done_waiters.load(std::memory_order_relaxed) == 0) {
    const uint64_t next_check = next.load(std::memory_order_relaxed);
    if (pos < next_check && next_check - pos <= g_wake_batch) {
      wake = false;
    } else if (!g_sub_waiting.load(std::memory_order_seq_cst)) {
      wake = false;
      next.store(pos + g_wake_batch, std::memory_order_relaxed);
    } else {
      const uint64_t done = g_sub_dequeue.load(std::memory_order_relaxed);
      wake = pos + 1 - done >= g_wake_batch;
      next.store(wake ? pos + 1 : done + g_wake_batch - 1, std::memory_order_relaxed);
    }
  } else {
    wake = g_sub_waiting.load(std::memory_order_seq_cst);
  }
  if (wake)
    WakeSubmit();
}

[[gnu::hot]] RingSlot *ClaimRingSlot(uint64_t &pos) {
  pos = g_enqueue.load(std::memory_order_relaxed);
  RingSlot *slot;
  for (;;) {
    slot = &g_ring[pos & (kRingSlots - 1)];
    const uint64_t seq = slot->seq.load(std::memory_order_acquire);
    const int64_t diff = int64_t(seq - pos);
    if (diff == 0) {
      if (g_enqueue.compare_exchange_weak(pos, pos + 1, std::memory_order_seq_cst, std::memory_order_relaxed))
        break;
    } else if (diff < 0) {
      if (t_render_thread) {
        static std::atomic<bool> logged{false};
        if (!logged.exchange(true))
          RGPU_WARN("Render thread queue full ({} items): the render thread's own item ran at once "
                    "(dishonored_renut_lockfree_queue)", kRingSlots);
        return nullptr;
      }
      if (g_waiting.load(std::memory_order_seq_cst)) {
        if (AddressWakeOn()) {
          WakeRenderAddress();
        } else {
          {
            std::lock_guard lock(g_mutex);
          }
          g_work_cv.notify_one();
        }
      }
      std::this_thread::yield();
      pos = g_enqueue.load(std::memory_order_relaxed);
    } else {
      pos = g_enqueue.load(std::memory_order_relaxed);
    }
  }
  __builtin_prefetch(&g_ring[(pos + kRingAhead) & (kRingSlots - 1)], 1);
  if (sizeof(RingSlot) > 64 && ::ssasr::host50::On(::ssasr::host50::N(5)))
    __builtin_prefetch(reinterpret_cast<const char *>(&g_ring[(pos + kRingAhead) & (kRingSlots - 1)]) + 64, 1);
  return slot;
}
[[gnu::hot]] void PublishRingSlot(RingSlot *slot, uint64_t pos, bool draw) {
  const bool store_barrier = kStoreBarrierPublish && ::ssasr::host50::On(::ssasr::host50::N(20));
  if (store_barrier) {
#if defined(__aarch64__)
    __asm__ volatile("dmb ishst" ::: "memory");
#endif
    slot->seq.store(pos + 1, std::memory_order_relaxed);
  } else {
    slot->seq.store(pos + 1, std::memory_order_seq_cst);
  }
  const auto waiting_after_publish = [store_barrier] {
    if (store_barrier)
      std::atomic_thread_fence(std::memory_order_seq_cst);
    return g_waiting.load(std::memory_order_seq_cst);
  };
  const bool as_draw = draw || (g_wake_batch > 1 && ::renut::gpu::host_batch::On(::renut::gpu::host_batch::kWakeBatchAll));
  bool wake;
  if (as_draw && g_notify_idle && ::ssasr::host50::On(::ssasr::host50::N(4))) {
    std::atomic<uint64_t> &next = g_enqueue_line.next_wake_check;
    const uint64_t next_check = next.load(std::memory_order_relaxed);
    if (pos < next_check && next_check - pos <= g_wake_batch) {
      wake = false;
    } else if (!waiting_after_publish()) {
      wake = false;
      next.store(pos + g_wake_batch, std::memory_order_relaxed);
    } else {
      const uint64_t done = g_dequeue.load(std::memory_order_relaxed);
      wake = pos + 1 - done >= g_wake_batch;
      next.store(wake ? pos + 1 : done + g_wake_batch - 1, std::memory_order_relaxed);
    }
  } else {
    wake = (waiting_after_publish() &&
            (!as_draw || pos + 1 - g_dequeue.load(std::memory_order_relaxed) >= g_wake_batch)) ||
           !g_notify_idle;
  }
  if (wake) {
    const bool hb_census = ::renut::gpu::host_batch::CensusOn();
    const uint64_t t0 = hb_census ? ::renut::gpu::host_batch::Ticks() : 0;
    if (AddressWakeOn()) {
      WakeRenderAddress();
    } else {
      {
        std::lock_guard lock(g_mutex);
      }
      g_work_cv.notify_one();
    }
    if (hb_census) {
      ::renut::gpu::host_batch::Add(draw ? ::renut::gpu::host_batch::kWakesDraw : ::renut::gpu::host_batch::kWakesOther);
      ::renut::gpu::host_batch::Add(::renut::gpu::host_batch::kWakeTicks, ::renut::gpu::host_batch::Ticks() - t0);
    }
  }
}

inline uintptr_t ThreadKey() {
#if defined(__SWITCH__) && defined(__aarch64__)
  return ThreadRegion();
#else
  alignas(64) static thread_local char key;
  return reinterpret_cast<uintptr_t>(&key);
#endif
}
inline bool RingRunOwnerIsMe() {
  return (g_ring_run_owner.load(std::memory_order_relaxed) & ~(kRunStates - 1)) == ThreadKey();
}
void RunRingDraws(void *arg) {
  const RingDrawRun &run = *static_cast<const RingDrawRun *>(arg);
  const uint32_t n = uint32_t(run.state.load(std::memory_order_relaxed) & kRunCount);
  if (banjo::renut_gpu::g_ab_off_plain != 556 && ::banjo::renut_gpu::DrawRound3KeepsOn()) {
    const char *const lines = reinterpret_cast<const char *>(&run);
    if (n > 3)
      __builtin_prefetch(lines + 64);
    if (n > 7)
      __builtin_prefetch(lines + 128);
    if (n > 11)
      __builtin_prefetch(lines + 192);
  }
  const bool next_prefetch = banjo::renut_gpu::g_ab_off_plain != 577;
  const bool delta_lines = RunDeltaLinesOn();
  for (uint32_t i = 0; i < n; ++i) {
    if (next_prefetch && i + 1 < n && RingPrefetchL2On()) {
      PrefetchNextL2(run.draw[i + 1].arg, run.draw[i + 1].prefetch1, 6);
    } else if (next_prefetch && i + 1 < n) {
      if (const auto *a = static_cast<const char *>(run.draw[i + 1].arg)) {
        __builtin_prefetch(a);
        __builtin_prefetch(a + 64);
        __builtin_prefetch(a + 128);
      }
      if (const auto *b = static_cast<const char *>(run.draw[i + 1].prefetch1)) {
        __builtin_prefetch(b);
        __builtin_prefetch(b + 64);
        __builtin_prefetch(b + 128);
        __builtin_prefetch(b + 192);
        if (delta_lines) {
          const uint32_t lines = run.lines[i + 1] < 24 ? run.lines[i + 1] : 24u;
          for (uint32_t line = 4; line < lines; ++line)
            __builtin_prefetch(b + 64 * line);
        }
      }
    }
    run.fn(run.draw[i].arg);
  }
}
void RunRingNothing(void *) {}
void PublishRingRun(uint64_t pos, uint32_t count, bool wake) {
  RingSlot *slot = &g_ring[pos & (kRingSlots - 1)];
  RingDrawRun &run = g_ring_runs[pos & (kRingSlots - 1)];
  Item &item = slot->item;
  item.locked = true;
  item.prefetch1_lines = count ? run.lines[0] : 0;
  item.plain = count ? &RunRingDraws : &RunRingNothing;
  item.arg = &run;
  item.prefetch[0] = count ? run.draw[0].arg : nullptr;
  item.prefetch[1] = count ? run.draw[0].prefetch1 : nullptr;
  g_ring_runs_done.fetch_add(1, std::memory_order_relaxed);
  g_ring_run_draws.fetch_add(count, std::memory_order_relaxed);
  if (wake)
    PublishRingSlot(slot, pos, true);
  else
    slot->seq.store(pos + 1, std::memory_order_release);
}
bool CloseRingRun(uint64_t pos, int who, bool wake) {
  RingDrawRun &run = g_ring_runs[pos & (kRingSlots - 1)];
  uint64_t s = run.state.load(std::memory_order_acquire);
  for (;;) {
    if ((s >> 8) != pos + 1 || (s & kRunClosed))
      return false;
    if (run.state.compare_exchange_weak(s, s | kRunClosed, std::memory_order_acq_rel, std::memory_order_acquire))
      break;
  }
  uint64_t open = pos + 1;
  g_open_run.compare_exchange_strong(open, 0, std::memory_order_acq_rel);
  g_ring_run_closes[who].fetch_add(1, std::memory_order_relaxed);
  PublishRingRun(pos, uint32_t(s & kRunCount), wake);
  return true;
}
[[gnu::always_inline]] inline void CloseEarlierRun(uint64_t pos) {
  if (!g_ring_runs) [[likely]]
    return;
  const uint64_t open = g_open_run.load(std::memory_order_seq_cst);
  if (open && open - 1 < pos)
    CloseRingRun(open - 1, RingRunOwnerIsMe() ? 1 : 2, true);
}
bool RegisterOpenRun(uint64_t pos) {
  for (;;) {
    uint64_t open = g_open_run.load(std::memory_order_acquire);
    if (open) [[unlikely]] {
      CloseRingRun(open - 1, 2, true);
      g_open_run.compare_exchange_strong(open, 0, std::memory_order_acq_rel);
      open = 0;
    }
    if (g_open_run.compare_exchange_strong(open, pos + 1, std::memory_order_seq_cst))
      return g_enqueue.load(std::memory_order_seq_cst) == pos + 1;
  }
}
bool RingRunAppend(void (*fn)(void *), void *arg, const void *prefetch1, uint16_t prefetch1_lines) {
  const uintptr_t me = ThreadKey();
  uintptr_t owner = g_ring_run_owner.load(std::memory_order_relaxed);
  if ((owner & ~(kRunStates - 1)) != me) [[unlikely]] {
    const uint32_t turns = RunOwnerTurns();
    if (owner && (turns == UINT32_MAX || g_ring_run_others.fetch_add(1, std::memory_order_relaxed) + 1 < turns))
      return false;
    const uintptr_t next = me | (owner ? ((owner & (kRunStates - 1)) + 1) & (kRunStates - 1) : 0);
    if (!g_ring_run_owner.compare_exchange_strong(owner, next, std::memory_order_acq_rel))
      return false;
    g_ring_run_states[next & (kRunStates - 1)] = {};
    g_ring_run_others.store(0, std::memory_order_relaxed);
    g_ring_run_turns.fetch_add(1, std::memory_order_relaxed);
    owner = next;
  }
  RingRunState &mine = g_ring_run_states[owner & (kRunStates - 1)];
  for (int attempt = 0; attempt < 3; ++attempt) {
    if (mine.pos == UINT64_MAX) {
      uint64_t pos;
      RingSlot *slot = ClaimRingSlot(pos);
      if (!slot)
        return false;
      RingDrawRun &fresh = g_ring_runs[pos & (kRingSlots - 1)];
      fresh.fn = fn;
      fresh.state.store((pos + 1) << 8, std::memory_order_release);
      mine.limit = RegisterOpenRun(pos) ? UINT32_MAX : 1u;
      mine.pos = pos;
      mine.count = 0;
      if (g_ring_run_others.load(std::memory_order_relaxed)) [[unlikely]]
        g_ring_run_others.store(0, std::memory_order_relaxed);
    }
    RingDrawRun &run = g_ring_runs[mine.pos & (kRingSlots - 1)];
    if (run.fn != fn) {
      CloseRingRun(mine.pos, 1, true);
      mine.pos = UINT64_MAX;
      continue;
    }
    const uint32_t k = mine.count;
    uint64_t expect = ((mine.pos + 1) << 8) | k;
    if (run.state.load(std::memory_order_acquire) != expect) [[unlikely]] {
      mine.pos = UINT64_MAX;
      continue;
    }
    run.draw[k].arg = arg;
    run.draw[k].prefetch1 = prefetch1;
    run.lines[k] = uint8_t(prefetch1_lines < 255u ? prefetch1_lines : 255u);
    if (run.state.compare_exchange_strong(expect, expect + 1, std::memory_order_acq_rel, std::memory_order_relaxed)) {
      if (++mine.count >= std::min(mine.limit, g_push_hot.on ? g_push_hot.run_limit : RingRunLimit())) {
        CloseRingRun(mine.pos, 0, true);
        mine.pos = UINT64_MAX;
      }
      return true;
    }
    mine.pos = UINT64_MAX;
  }
  return false;
}

template <typename Fill>
[[gnu::hot]] bool PushRingWith(Fill &&fill, bool draw) {
  if (SubmitRouted())
    return SubmitPushWith(fill, draw, nullptr);
  uint64_t pos;
  RingSlot *const slot = ClaimRingSlot(pos);
  if (!slot)
    return false;
  CloseEarlierRun(pos);
  fill(slot->item);
  PublishRingSlot(slot, pos, draw);
  return true;
}

void PushItem(Item &&item, bool draw) {
  if (g_accepting.load(std::memory_order_acquire) && PushRing(std::move(item), draw))
    return;
  Execute(item);
}

void Push(std::function<void()> work, bool locked, const void *prefetch0 = nullptr,
          const void *prefetch1 = nullptr, bool draw = false) {
  BeforePush();
  if (!g_started.load(std::memory_order_acquire)) [[unlikely]]
    Start();
  if (LockfreeOn()) {
    Item item{MakeWork(std::move(work)), locked, false, 0, {prefetch0, prefetch1}};
    if (g_accepting.load(std::memory_order_acquire) && PushRing(std::move(item), draw))
      return;
    Execute(item);
    return;
  }
  {
    std::unique_lock lock(g_mutex);
    if (g_running && !g_stopping) {
      g_queue.push_back({MakeWork(std::move(work)), locked, false, 0, {prefetch0, prefetch1}});
      ++g_items_queued;
      const bool wake = (g_render_waiting && (!draw || g_queue.size() >= WakeBatch())) ||
                        !banjo::renut_gpu::QueueNotifyIdleOn();
      lock.unlock();
      if (wake)
        g_work_cv.notify_one();
      return;
    }
  }
  Item item{MakeWork(std::move(work)), locked, false, 0, {}};
  Execute(item);
}

void SubmitRun() {
#if defined(__SWITCH__) && defined(__aarch64__)
  g_submit_region.store(ThreadRegion(), std::memory_order_relaxed);
#endif
  t_submit_worker = true;
  banjo::renut_gpu::OnSubmitWorkerStart(REXCVAR_GET(ssasr_submit_worker_core));
  uint64_t pos = g_sub_dequeue.load(std::memory_order_relaxed);
  static const int spin_us = REXCVAR_GET(prototype_submit_spin_us);
  for (;;) {
    if (spin_us > 0 && !SubReady(pos)) {
      const Clock::time_point until = Clock::now() + std::chrono::microseconds(spin_us);
      do {
        for (int i = 0; i < 32 && !SubReady(pos); ++i) {
#if defined(__aarch64__)
          __asm__ volatile("yield");
#endif
        }
      } while (!SubReady(pos) && !g_sub_stop.load(std::memory_order_acquire) && Clock::now() < until);
    }
    if (!SubReady(pos)) {
      g_sub_waiting.store(true, std::memory_order_seq_cst);
      g_sub_sleeps.fetch_add(1, std::memory_order_relaxed);
#if defined(__SWITCH__)
      if (AddressWakeOn()) {
        for (;;) {
          const uint32_t word = g_sub_wake_word.load(std::memory_order_seq_cst);
          if (SubReadySc(pos) || g_sub_stop.load(std::memory_order_acquire))
            break;
          RexSwitchWaitIfEqual(reinterpret_cast<volatile uint32_t *>(&g_sub_wake_word), word, 2'000'000);
        }
      } else
#endif
      {
        std::unique_lock lock(g_sub_mutex);
        while (!SubReadySc(pos) && !g_sub_stop.load(std::memory_order_acquire))
          g_sub_cv.wait_for(lock, std::chrono::milliseconds(2));
      }
      g_sub_waiting.store(false, std::memory_order_relaxed);
      if (!SubReady(pos)) {
        if (g_sub_stop.load(std::memory_order_acquire))
          break;
        continue;
      }
    }
    do {
      SubSlot &slot = g_sub_ring[pos & (kSubSlots - 1)];
      Item item = std::move(slot.item);
      void (*const pre)(void *) = slot.pre;
      slot.item.plain = nullptr;
      slot.item.arg = nullptr;
      slot.pre = nullptr;
      slot.seq.store(pos + kSubSlots, std::memory_order_release);
      ++pos;
      g_sub_dequeue.store(pos, std::memory_order_relaxed);
      if (pre == &RunMarker) {
        DrawRun *const run = static_cast<DrawRun *>(item.arg);
        for (u32 k = 0; k < run->count; ++k) {
          void *const arg = run->draw[k].arg;
          if (run->pre) {
            run->pre(arg);
            g_sub_pre_count.fetch_add(1, std::memory_order_relaxed);
          }
          Item each;
          each.locked = true;
          each.prefetch[0] = arg;
          each.prefetch[1] = run->draw[k].prefetch1;
          each.plain = run->fn;
          each.arg = arg;
          const bool draw_each = g_done_waiters.load(std::memory_order_seq_cst) == 0;
          if (!(g_accepting.load(std::memory_order_acquire) && PushRing(std::move(each), draw_each)))
            Execute(each);
        }
        run->count = 0;
        g_runs_done.fetch_add(1, std::memory_order_release);
        g_sub_forwarded.store(pos, std::memory_order_release);
        continue;
      }
      if (pre) {
        pre(item.arg);
        g_sub_pre_count.fetch_add(1, std::memory_order_relaxed);
      }
      const bool draw = item.submit_draw && g_done_waiters.load(std::memory_order_seq_cst) == 0;
      item.submit_draw = false;
      if (!(g_accepting.load(std::memory_order_acquire) && PushRing(std::move(item), draw)))
        Execute(item);
      g_sub_forwarded.store(pos, std::memory_order_release);
    } while (SubReady(pos));
    if (g_done_waiters.load(std::memory_order_seq_cst) > 0 && g_waiting.load(std::memory_order_seq_cst) &&
        RingReady(g_dequeue.load(std::memory_order_relaxed))) {
      if (AddressWakeOn()) {
        WakeRenderAddress();
      } else {
        {
          std::lock_guard lock(g_mutex);
        }
        g_work_cv.notify_one();
      }
    }
  }
}

void StartSubmitWorker() {
  if (!LockfreeOn() || !REXCVAR_GET(ssasr_submit_worker))
    return;
  g_sub_ring = new SubSlot[kSubSlots];
  for (uint64_t i = 0; i < kSubSlots; ++i)
    g_sub_ring[i].seq.store(i, std::memory_order_relaxed);
  if (REXCVAR_GET(ssasr_draw_runs)) {
    g_runs = new DrawRun[kRuns];
    rex::kernel::SetGuestBlockHook(&FlushRunBeforeBlock);
  }
  banjo::renut_gpu::StartLongLivedThread(SubmitRun, 256 * 1024);
  g_push_config.submit = true;
  RGPU_INFO("Submit worker started (ssasr_submit_worker): the game's pushes go through it to the render thread{}",
            g_runs ? fmt::format("; staged draws in runs of up to {} (ssasr_draw_runs)", kRunDraws) : std::string());
}

void WakeSubmitForWait() {
  if (g_push_config.submit && g_sub_waiting.load(std::memory_order_seq_cst) &&
      SubReady(g_sub_dequeue.load(std::memory_order_relaxed)))
    WakeSubmit();
}

void DrainSubmit() {
  if (!g_push_config.submit || !SubmitRouted())
    return;
  const uint64_t target = g_sub_enqueue.load(std::memory_order_acquire);
  while (g_sub_forwarded.load(std::memory_order_acquire) < target) {
    if (g_sub_waiting.load(std::memory_order_seq_cst))
      WakeSubmit();
    std::this_thread::yield();
  }
}

}

bool SubmitWorkerOn() {
  static const bool on = REXCVAR_GET(ssasr_submit_worker) && REXCVAR_GET(dishonored_renut_lockfree_queue);
  return on;
}

bool SetterLogOn() {
  static const bool on = SubmitWorkerOn() && REXCVAR_GET(ssasr_setter_log);
  return on;
}

void QueuePrefetchedPlainPre(const void *prefetch0, const void *prefetch1, void (*fn)(void *), void *arg,
                             void (*pre)(void *)) {
  if (!g_started.load(std::memory_order_acquire)) [[unlikely]]
    Start();
  if (g_runs && pre && prefetch0 == arg && SubmitRouted() && g_accepting.load(std::memory_order_acquire)) {
    if (!RunOwnerIsMe()) {
      uintptr_t none = 0;
#if defined(__SWITCH__) && defined(__aarch64__)
      g_run_owner.compare_exchange_strong(none, ThreadRegion(), std::memory_order_relaxed);
#else
      if (g_run_owner.compare_exchange_strong(none, 1, std::memory_order_relaxed))
        t_run_owner = true;
#endif
    }
    if (RunOwnerIsMe()) {
      BeforePush();
      if (g_run_slot) {
        const DrawRun &open = g_runs[g_run_next % kRuns];
        if (open.fn != fn || open.pre != pre)
          FlushRun();
      }
      if (!g_run_slot) {
        while (g_run_next - g_runs_done.load(std::memory_order_acquire) >= kRuns) {
          if (g_sub_waiting.load(std::memory_order_seq_cst))
            WakeSubmit();
          std::this_thread::yield();
        }
        DrawRun &fresh = g_runs[g_run_next % kRuns];
        fresh.fn = fn;
        fresh.pre = pre;
        fresh.count = 0;
        g_run_slot = SubmitClaim(g_run_pos);
      }
      DrawRun &run = g_runs[g_run_next % kRuns];
      run.draw[run.count].arg = arg;
      run.draw[run.count].prefetch1 = prefetch1;
      if (++run.count == kRunDraws)
        FlushRun();
      return;
    }
  }
  if (!pre || !SubmitRouted() || !g_accepting.load(std::memory_order_acquire)) {
    if (pre)
      pre(arg);
    QueuePrefetchedPlain(prefetch0, prefetch1, fn, arg);
    return;
  }
  BeforePush();
  const auto fill = [&](Item &slot_item) {
    slot_item.locked = true;
    slot_item.prefetch[0] = prefetch0;
    slot_item.prefetch[1] = prefetch1;
    slot_item.plain = fn;
    slot_item.arg = arg;
  };
  SubmitPushWith(fill, true, pre);
}

std::string SubmitWorkerReport() {
  if (!g_push_config.submit)
    return std::string();
  return fmt::format("; submit worker: {} items handed on, {} captures finished, {} sleeps, {} wakes, {} full waits{}",
                     g_sub_forwarded.load(std::memory_order_relaxed), g_sub_pre_count.load(std::memory_order_relaxed),
                     g_sub_sleeps.load(std::memory_order_relaxed), g_sub_wakes.load(std::memory_order_relaxed),
                     g_sub_full.load(std::memory_order_relaxed),
                     g_runs ? fmt::format("; draw runs: {} published, {} draws in them",
                                          g_runs_published.load(std::memory_order_relaxed),
                                          g_run_draws.load(std::memory_order_relaxed))
                            : std::string());
}

void SetBeforePushHook(void (*hook)()) {
  g_push_hot.hook1 = hook != nullptr;
  g_before_push.store(hook, std::memory_order_relaxed);
}

void SetBeforePushHook2(void (*hook)(), const std::atomic<bool> *armed) {
  g_push_hot.hook2_armed = armed;
  g_push_hot.hook2 = hook != nullptr;
  g_before_push2.store(hook, std::memory_order_relaxed);
}

void RefreshPushHot() {
  static const bool key = REXCVAR_GET(renut_push_hot_line);
  PushHot &h = g_push_hot;
  h.plain = ::ssasr::host50::On(1) && LockfreeOn();
  h.runs = RingDrawRunsOn();
  h.run_limit = RingRunLimit();
  h.on = key && g_started.load(std::memory_order_acquire) && banjo::renut_gpu::g_ab_off_plain != 611;
}

void RunBeforePushHook(int which) {
  if (void (*hook)() = (which == 2 ? g_before_push2 : g_before_push).load(std::memory_order_relaxed))
    hook();
}

void Queue(std::function<void()> work) {
  Push(std::move(work), true);
}

void QueueUnlocked(std::function<void()> work) {
  Push(std::move(work), false);
}

void QueueResolveWork(std::function<void()> work) {
  Push(std::move(work), true, &g_resolve_tag);
}

void QueuePrefetched(const void *prefetch0, const void *prefetch1, std::function<void()> work) {
  Push(std::move(work), true, prefetch0, prefetch1, true);
}

[[gnu::hot]] void QueuePrefetchedPlain(const void *prefetch0, const void *prefetch1, void (*fn)(void *), void *arg,
                                      uint32_t prefetch1_bytes) {
  const uint16_t prefetch1_lines = uint16_t(prefetch1_bytes ? (prefetch1_bytes < 65535u * 64u ? (prefetch1_bytes + 63u) / 64u : 65535u) : 0u);
  namespace h50 = ::ssasr::host50;
  if (h50::CensusOn()) {
    h50::Add(h50::kPushes);
    if (h50::On(1) && LockfreeOn())
      h50::Add(h50::kPlainPushes);
  }
  const PushHot &ph = g_push_hot;
  if (ph.on ? !ph.plain : (!h50::On(1) || !LockfreeOn())) {
    Push([fn, arg] { fn(arg); }, true, prefetch0, prefetch1, true);
    return;
  }
  BeforePush();
  if (!g_started.load(std::memory_order_acquire)) [[unlikely]]
    Start();
  if (g_ring_runs && prefetch0 == arg && g_accepting.load(std::memory_order_acquire) && !SubmitRouted() &&
      (ph.on ? ph.runs : RingDrawRunsOn()) && RingRunAppend(fn, arg, prefetch1, prefetch1_lines))
    return;
  if (h50::On(h50::H(12)) && g_accepting.load(std::memory_order_acquire)) {
    const auto fill = [&](Item &slot_item) {
      slot_item.locked = true;
      slot_item.prefetch[0] = prefetch0;
      slot_item.prefetch[1] = prefetch1;
      slot_item.prefetch1_lines = prefetch1_lines;
      slot_item.plain = fn;
      slot_item.arg = arg;
    };
    if (PushRingWith(fill, true))
      return;
  }
  Item item;
  item.locked = true;
  item.prefetch[0] = prefetch0;
  item.prefetch[1] = prefetch1;
  item.prefetch1_lines = prefetch1_lines;
  item.plain = fn;
  item.arg = arg;
  PushItem(std::move(item), true);
}

REXCVAR_DEFINE_BOOL(renut_kick_copies_off_thread, false, "Renut",
                    "Renut's renderer, deko3d: a kick's vertex fetch copies are made by a helper thread on the command "
                    "stage's core instead of the render thread; the kick's submit waits for them, and so does anything "
                    "that tells the game the GPU has moved on (fences, drains, frames). Exact. In-run A/B 526")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
}
namespace banjo::renut_gpu::record {
void OnKickCopierStart();
}
namespace renut::gpu::render_thread {
namespace {
class KickCopier {
public:
  uint64_t Enqueue(std::vector<KickCopy> &&copies) {
    if (copies.empty())
      return 0;
    std::lock_guard lock(mutex_);
    Start();
    queue_.push_back({std::move(copies), ++last_ticket_});
    last_.store(last_ticket_, std::memory_order_release);
    cv_.notify_one();
    return last_ticket_;
  }
  void Wait(uint64_t ticket) {
    if (!ticket || done_.load(std::memory_order_acquire) >= std::min(ticket, last_.load(std::memory_order_acquire)))
      return;
    std::unique_lock lock(mutex_);
    ticket = std::min(ticket, last_ticket_);
    while (!queue_.empty() && queue_.front().ticket <= ticket) {
      Job job = std::move(queue_.front());
      queue_.pop_front();
      busy_.push_back(job.ticket);
      lock.unlock();
      Copy(job.copies);
      lock.lock();
      Finished(job.ticket);
      ++taken_over_;
    }
    if (done_.load(std::memory_order_relaxed) < ticket) {
      render_thread::WaitScope wait;
      done_cv_.wait(lock, [&] { return done_.load(std::memory_order_relaxed) >= ticket; });
    }
  }
  uint64_t Last() const { return last_.load(std::memory_order_acquire); }
  uint64_t TakeTakenOver() {
    std::lock_guard lock(mutex_);
    return std::exchange(taken_over_, 0);
  }
  static KickCopier &Instance() {
    static KickCopier copier;
    return copier;
  }

private:
  struct Job {
    std::vector<KickCopy> copies;
    uint64_t ticket;
  };
  static void Copy(const std::vector<KickCopy> &copies) {
    for (const KickCopy &c : copies) {
      if (c.readable)
        std::memcpy(c.dst, c.src, c.readable);
      if (c.readable < c.size)
        std::memset(c.dst + c.readable, 0, c.size - c.readable);
#if defined(__aarch64__)
      const uintptr_t end = uintptr_t(c.dst) + c.size;
      for (uintptr_t p = uintptr_t(c.dst) & ~uintptr_t(63); p < end; p += 64)
        asm volatile("dc cvac, %0" ::"r"(p) : "memory");
#endif
    }
#if defined(__aarch64__)
    asm volatile("dsb ish" ::: "memory");
#endif
  }
  void Finished(uint64_t ticket) {
    busy_.erase(std::find(busy_.begin(), busy_.end(), ticket));
    uint64_t d = queue_.empty() ? last_ticket_ : queue_.front().ticket - 1;
    for (const uint64_t b : busy_)
      d = std::min(d, b - 1);
    if (d > done_.load(std::memory_order_relaxed))
      done_.store(d, std::memory_order_release);
    done_cv_.notify_all();
  }
  void Start() {
    if (started_)
      return;
    started_ = true;
    banjo::renut_gpu::StartLongLivedThread([] { Instance().Run(); }, 64 * 1024);
  }
  void Run() {
    banjo::renut_gpu::record::OnKickCopierStart();
    std::unique_lock lock(mutex_);
    for (;;) {
      cv_.wait(lock, [this] { return !queue_.empty(); });
      Job job = std::move(queue_.front());
      queue_.pop_front();
      busy_.push_back(job.ticket);
      lock.unlock();
      Copy(job.copies);
      lock.lock();
      Finished(job.ticket);
    }
  }

  std::mutex mutex_;
  std::condition_variable cv_, done_cv_;
  std::deque<Job> queue_;
  std::vector<uint64_t> busy_;
  uint64_t last_ticket_ = 0, taken_over_ = 0;
  std::atomic<uint64_t> last_{0}, done_{0};
  bool started_ = false;
};
}

bool KickCopierOn() {
#if defined(PLUME_DEKO3D) && defined(__aarch64__)
  static const bool on = REXCVAR_GET(renut_kick_copies_off_thread);
  return on && banjo::renut_gpu::g_ab_off_plain != 526;
#else
  return false;
#endif
}
uint64_t KickCopiesEnqueue(std::vector<KickCopy> &&copies) {
  return KickCopier::Instance().Enqueue(std::move(copies));
}
void KickCopiesWait(uint64_t ticket) { KickCopier::Instance().Wait(ticket); }
uint64_t KickCopiesLastTicket() { return KickCopier::Instance().Last(); }
uint64_t KickCopiesTakenOver() { return KickCopier::Instance().TakeTakenOver(); }

void QueueFenceCompletion(u32 completion_va, u32 fence, uint64_t after_callback) {
  QueueUnlocked([completion_va, fence, after_callback] {
    ::renut::gpu::SettleExportsForFence();
    KickCopiesWait(UINT64_MAX);
    bool wake;
    {
      std::lock_guard lock(g_mutex);
      if (g_pending_fences.empty() && after_callback <= g_callbacks_run && g_reads_done >= g_reads_wanted)
        WriteFence(completion_va, fence);
      else
        g_pending_fences.push_back({completion_va, fence, after_callback, g_reads_wanted});
      wake = g_done_waiters > 0 || DoneNotifyAll();
    }
    if (wake)
      g_done_cv.notify_all();
  });
}

void QueueCallbackMarker(uint64_t seq) {
  QueueUnlocked([seq] {
    KickCopiesWait(UINT64_MAX);
    bool wake;
    {
      std::lock_guard lock(g_mutex);
      MarkLocked(seq);
      wake = g_done_waiters > 0 || DoneNotifyAll();
    }
    if (wake)
      g_done_cv.notify_all();
  });
}

uint64_t CallbacksReached() {
  std::lock_guard lock(g_mutex);
  return g_callbacks_reached;
}

void WritePendingFencesLocked() {
  size_t written = 0;
  for (; written < g_pending_fences.size(); ++written) {
    const PendingFence &p = g_pending_fences[written];
    if (p.after_callback > g_callbacks_run || p.after_reads > g_reads_done)
      break;
    WriteFence(p.completion_va, p.fence);
  }
  g_pending_fences.erase(g_pending_fences.begin(), g_pending_fences.begin() + written);
}

void CallbacksRun(uint64_t seq) {
  bool wake;
  {
    std::lock_guard lock(g_mutex);
    g_callbacks_run = std::max(g_callbacks_run, seq);
    WritePendingFencesLocked();
    wake = g_done_waiters > 0 || DoneNotifyAll();
  }
  if (wake)
    g_done_cv.notify_all();
}

void NoteDeferredReads(uint64_t seq) {
  std::lock_guard lock(g_mutex);
  g_reads_wanted = std::max(g_reads_wanted, seq);
}
void DeferredReadsDone(uint64_t seq) {
  bool wake;
  {
    std::lock_guard lock(g_mutex);
    g_reads_done = std::max(g_reads_done, seq);
    while (!g_pending_marks.empty() && g_pending_marks.front().after_reads <= g_reads_done) {
      TellMarkLocked(g_pending_marks.front());
      g_pending_marks.pop_front();
    }
    WritePendingFencesLocked();
    wake = g_done_waiters > 0 || DoneNotifyAll();
  }
  if (wake)
    g_done_cv.notify_all();
}

namespace {
bool WaitForFenceProgressFrom(const uint64_t *seen_before, std::chrono::milliseconds timeout) {
  BeforePush();
  FlushRunIfOwner();
  std::unique_lock lock(g_mutex);
  if (!g_running || g_stopping)
    return false;
  const uint64_t seen = seen_before ? *seen_before : g_fences_done.load(std::memory_order_relaxed);
  if (g_fences_done.load(std::memory_order_relaxed) != seen)
    return true;
  WakeForWaitLocked();
  ++g_done_waiters;
  g_done_cv.wait_for(lock, timeout, [seen] {
    return g_fences_done.load(std::memory_order_relaxed) != seen || !g_running || g_stopping;
  });
  --g_done_waiters;
  return g_running && !g_stopping;
}
}

bool WaitForFenceProgress(std::chrono::milliseconds timeout) {
  return WaitForFenceProgressFrom(nullptr, timeout);
}

uint64_t FenceProgress() {
  return g_fences_done.load(std::memory_order_acquire);
}

bool WaitForFenceProgress(uint64_t seen, std::chrono::milliseconds timeout) {
  return WaitForFenceProgressFrom(&seen, timeout);
}

namespace {
constexpr uint32_t kSlackFrames = 16;
constexpr uint64_t kLateInputMarginUs = 2000;
constexpr uint64_t kLateInputCeilingUs = 60000;
std::atomic<uint64_t> g_frame_interval_us{0};
uint64_t g_last_queue_us = 0;
uint64_t g_slack_us[kSlackFrames] = {};
uint32_t g_slack_next = 0;
uint32_t g_slack_count = 0;
std::atomic<uint32_t> g_applied_delay_us{0};
std::atomic<uint64_t> g_delay_total_us{0}, g_delay_frames{0};

uint32_t LateInputDelay() {
  if (!banjo::renut_gpu::LateInputOn() || g_slack_count < kSlackFrames) {
    g_applied_delay_us.store(0, std::memory_order_relaxed);
    return 0;
  }
  uint64_t least = UINT64_MAX;
  for (uint64_t s : g_slack_us)
    least = std::min(least, s);
  const uint64_t interval = g_frame_interval_us.load(std::memory_order_relaxed);
  const uint64_t ceiling = std::min(kLateInputCeilingUs, interval * 4 / 5);
  const uint64_t margin = kLateInputMarginUs + banjo::display_sync::LateInputGuardUs();
  const uint64_t delay = least > margin ? std::min(least - margin, ceiling) : 0;
  g_applied_delay_us.store(uint32_t(delay), std::memory_order_relaxed);
  g_delay_total_us.fetch_add(delay, std::memory_order_relaxed);
  g_delay_frames.fetch_add(1, std::memory_order_relaxed);
  return uint32_t(delay);
}
}

void InstallLateInput() {
  rex::latency::SetFrameReadDelayFunction(&LateInputDelay);
}

uint64_t Backlog() {
  return g_enqueue.load(std::memory_order_relaxed) - g_dequeue.load(std::memory_order_relaxed);
}
void NoteBacklogWait(uint64_t us) {
  g_backlog_waits.fetch_add(1, std::memory_order_relaxed);
  g_backlog_wait_us.fetch_add(us, std::memory_order_relaxed);
}

std::string LateInputReport() {
  const uint64_t frames = g_delay_frames.exchange(0, std::memory_order_relaxed);
  const uint64_t total = g_delay_total_us.exchange(0, std::memory_order_relaxed);
  const uint64_t runs = std::exchange(g_backlog_runs, 0), sum = std::exchange(g_backlog_sum, 0),
                 most = std::exchange(g_backlog_max, 0);
  const uint64_t waits = g_backlog_waits.exchange(0, std::memory_order_relaxed),
                 wait_us = g_backlog_wait_us.exchange(0, std::memory_order_relaxed);
  const std::string backlog = fmt::format("; ring backlog at a run's start: {:.0f} items on average, {} at most ({} runs); "
                                          "the game threads waited for it {} times, {:.1f} ms in all (A/B 518)",
                                          runs ? double(sum) / double(runs) : 0.0, most, runs, waits,
                                          double(wait_us) / 1000.0);
  std::string runs_line;
  if (g_ring_runs) {
    const uint64_t done = g_ring_runs_done.exchange(0, std::memory_order_relaxed),
                   draws = g_ring_run_draws.exchange(0, std::memory_order_relaxed);
    uint64_t by[4];
    for (int i = 0; i < 4; ++i)
      by[i] = g_ring_run_closes[i].exchange(0, std::memory_order_relaxed);
    runs_line = fmt::format("; ring draw runs (A/B 530): {} runs of {} draws ({:.2f} a run), closed full {}, by the "
                            "drawing thread before a push {}, by another thread {}, by the render thread {}; the drawing "
                            "thread changed {} times so far",
                            done, draws, done ? double(draws) / double(done) : 0.0, by[0], by[1], by[2], by[3],
                            g_ring_run_turns.load(std::memory_order_relaxed));
  }
  return (frames ? fmt::format("late input: the first controller read of a frame delayed {:.1f} ms on average ({} "
                               "frames)",
                               double(total) / 1000.0 / double(frames), frames)
                 : std::string("late input: no delay")) +
         backlog + runs_line;
}

uint64_t QueueFrame(std::function<void()> work) {
  {
    std::lock_guard lock(g_mutex);
    ++g_frames_queued;
  }
  QueueUnlocked([work = std::move(work)] {
    if (static const int32_t delay = REXCVAR_GET(rr6_diag_render_delay_ms); delay > 0)
      std::this_thread::sleep_for(std::chrono::milliseconds(delay));
    work();
    const Clock::duration so_far = Clock::now() - g_item_start;
    const double busy_ms =
        std::chrono::duration<double, std::milli>(g_busy + so_far - g_waited).count();
    g_busy = -so_far;
    g_waited = {};
    frame_stats::OnRenderThreadFrame(busy_ms);
    KickCopiesWait(UINT64_MAX);
    bool wake;
    {
      std::lock_guard lock(g_mutex);
      MarkLocked(0);
      wake = g_done_waiters > 0 || DoneNotifyAll();
    }
    if (wake)
      g_done_cv.notify_all();
  });
  const auto waiting = std::chrono::steady_clock::now();
  std::unique_lock lock(g_mutex);
  WakeForWaitLocked();
  ++g_done_waiters;
  g_done_cv.wait(lock, [] {
    static const uint64_t ahead = std::min<uint64_t>(uint64_t(REXCVAR_GET(rr6_frames_ahead)), kMaxFramesAhead);
    return !g_running || g_stopping || g_frames_queued - g_frames_done <= ahead;
  });
  --g_done_waiters;
  const uint64_t done = g_frames_done;
  lock.unlock();
  const auto waited = std::chrono::steady_clock::now() - waiting;
  frame_stats::OnGameThreadWait(std::chrono::duration<double, std::milli>(waited).count(), 1);
  {
    const uint64_t at = uint64_t(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
    if (g_last_queue_us && at > g_last_queue_us) {
      const uint64_t gap = std::min<uint64_t>(at - g_last_queue_us, 1'000'000);
      const uint64_t avg = g_frame_interval_us.load(std::memory_order_relaxed);
      g_frame_interval_us.store(avg ? avg + (int64_t(gap) - int64_t(avg)) / 16 : gap, std::memory_order_relaxed);
    }
    g_last_queue_us = at;
  }
  g_slack_us[g_slack_next] =
      uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(waited).count()) +
      g_applied_delay_us.exchange(0, std::memory_order_relaxed);
  g_slack_next = (g_slack_next + 1) % kSlackFrames;
  g_slack_count = std::min(g_slack_count + 1, kSlackFrames);
  return done;
}

uint64_t FramesDone() {
  std::lock_guard lock(g_mutex);
  return g_frames_done;
}

void Drain() {
  BeforePush();
  FlushRunIfOwner();
  DrainSubmit();
  std::unique_lock lock(g_mutex);
  if (!g_running || std::this_thread::get_id() == g_thread_id)
    return;
  const uint64_t target = LockfreeOn() ? g_enqueue.load(std::memory_order_acquire) : g_items_queued;
  WakeForWaitLocked();
  ++g_done_waiters;
  g_done_cv.wait(lock, [target] { return !g_running || (g_items_done >= target && g_reads_done >= g_reads_wanted); });
  --g_done_waiters;
  lock.unlock();
  KickCopiesWait(UINT64_MAX);
}

WaitScope::WaitScope() : start_(Clock::now()), counted_(t_render_thread) {}

WaitScope::~WaitScope() {
  if (counted_)
    g_waited += Clock::now() - start_;
}

void Stop() {
  {
    std::lock_guard lock(g_mutex);
    if (!g_running || g_stopping)
      return;
    g_stopping = true;
    g_stop_flag.store(true, std::memory_order_release);
  }
  g_accepting.store(false, std::memory_order_release);
  if (AddressWakeOn())
    WakeRenderAddress();
  g_work_cv.notify_all();
  g_done_cv.notify_all();
  if (g_push_config.submit) {
    g_sub_stop.store(true, std::memory_order_release);
    WakeSubmit();
  }
}

}
