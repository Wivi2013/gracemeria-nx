#include <rex/trail.h>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ppc/context.h>

#if defined(__SWITCH__)
#include <switch.h>

#include <malloc.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <utility>

#include "threading_switch.h"

extern "C" void RexSwitchPerfSetThreadName(uint32_t handle, const char* name) __attribute__((weak));
#endif

REXCVAR_DEFINE_BOOL(memory_trail, true, "Memory",
                    "Switch: a helper thread on a free core fetches the busiest game threads' memory ahead of them, by the order "
                    "their objects had a frame ago (rex/trail.h; only where the game's rules have `trail` loads). false: none")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_threads, 2, "Memory",
                     "Switch: how many game threads memory_trail follows at a time, the busiest ones (1-6; 512 KB each)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_ahead, 1500, "Memory",
                     "Switch: how many visits ahead memory_trail asks (16-4096)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_lines, 2000, "Memory",
                     "Switch: how many lines memory_trail may have asked for that the game has not come to yet (64-8192): an object brings "
                     "up to fifteen, and the L2 the game has is some 12,000")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_look_us, 100, "Memory",
                     "Switch: memory_trail's sleep between two looks, in microseconds (2-1000; four times as long while its threads "
                     "write nothing)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_cores, 0, "Memory",
                     "Switch: the cores memory_trail's helper may run on, a mask (0: all the game's)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(memory_trail_judge, true, "Memory",
                    "Switch (port 792): memory_trail times its own asks every few minutes, and a thread they do not make faster writes no trail "
                    "until the next look (\"[trail] judged\" in the log). false: it always asks")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_judge_ms, 500, "Memory",
                     "Switch: memory_trail_judge's phases, with the asks and without, in milliseconds (100-10000)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_judge_pairs, 12, "Memory",
                     "Switch: how many pairs of phases memory_trail_judge times in a look (4-64)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_judge_every_s, 300, "Memory",
                     "Switch: seconds between two of memory_trail_judge's looks (10-3600; the first is half a minute after the start)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_judge_gain, 5, "Memory",
                     "Switch: how much less CPU a visit memory_trail_judge wants with the asks, in tenths of a percent (0-200; 5: 0.5 %)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex::trail {

#if defined(__SWITCH__)
namespace {

constexpr int kMostThreads = 64, kMostTrails = 6;

struct GameThread {
  PPCContext* ctx = nullptr;
  Handle handle = 0;
  u64 ticks = 0;
  double share = 0;
  int trail = -1;
  char name[32]{};
};
struct One {
  Follower follower;
  uint32_t* ring = nullptr;
  std::atomic<PPCContext*> ctx{nullptr};
  std::atomic<bool> looked{false};
  std::atomic<bool> follow{false};
  Follower::Counts said;
  Handle handle = 0;
  bool quiet = false;
  PPCContext* judged = nullptr;
  u64 ticks0 = 0, visits0 = 0;
  double cost[2]{-1, -1};
  uint32_t pairs = 0;
  float ratios[Judge::kMostPairs]{};
};

std::mutex g_mutex;
GameThread g_threads[kMostThreads];
One* g_trails[kMostTrails]{};
const uint8_t* g_base = nullptr;
Thread g_helper;
bool g_started = false;
constinit std::atomic<bool> g_game_writes{false};
constinit const Fan* g_fans = nullptr;
constinit uint32_t g_fan_rows = 0;

double Weight(const GameThread& t) {
  return t.share * (t.trail >= 0 && g_trails[t.trail]->follow.load(std::memory_order_relaxed) ? 1.33 : 1.0);
}

void Begin(One& one) {
  std::memset(one.ring, 0, kSize * 4);
  std::destroy_at(&one.follower);
  ::new (static_cast<void*>(&one.follower)) Follower();
  one.follower.ahead = uint32_t(std::clamp(int(REXCVAR_GET(memory_trail_ahead)), 16, 4096));
  one.follower.lines = uint32_t(std::clamp(int(REXCVAR_GET(memory_trail_lines)), 64, 8192));
  one.follower.fans = g_fans;
  one.follower.rows = g_fan_rows;
  one.follower.Start(one.ring);
  one.said = {};
  one.quiet = false;
  one.judged = nullptr;
  one.pairs = 0;
}

void Ask(uint32_t line) {
  const uint32_t ea = line << 6;
  const uint8_t* host = g_base + ea + (ea >= 0xE0000000u ? 0x1000u : 0u);
  __asm__ __volatile__("prfm pldl2keep, [%0]" : : "r"(host));
}

void Choose(u64 passed) {
  std::lock_guard lock(g_mutex);
  const int most = std::clamp(int(REXCVAR_GET(memory_trail_threads)), 1, kMostTrails);
  GameThread* best[kMostTrails]{};
  for (GameThread& t : g_threads) {
    if (!t.ctx) continue;
    u64 ticks = 0;
    if (R_FAILED(svcGetInfo(&ticks, InfoType_ThreadTickCount, t.handle, u64(-1)))) ticks = t.ticks;
    const double now = t.ticks && passed ? double(ticks - t.ticks) / double(passed) : 0;
    t.share = 0.75 * t.share + 0.25 * now;
    t.ticks = ticks;
    if (t.share < 0.03) continue;
    GameThread* in = &t;
    for (int k = 0; k < most && in; ++k)
      if (!best[k] || Weight(*in) > Weight(*best[k])) std::swap(in, best[k]);
  }
  for (GameThread& t : g_threads)
    if (t.ctx && t.trail >= 0) g_trails[t.trail]->follow.store(false, std::memory_order_relaxed);
  for (GameThread* t : best) {
    if (!t) continue;
    if (t->trail < 0) {
      int k = 0;
      while (k < kMostTrails && g_trails[k] && g_trails[k]->ctx.load(std::memory_order_relaxed)) ++k;
      if (k == kMostTrails) continue;
      if (!g_trails[k]) {
        One* one = new (std::nothrow) One;
        uint32_t* ring = one ? static_cast<uint32_t*>(memalign(kSize * 4, kSize * 4)) : nullptr;
        if (!ring) {
          delete one;
          continue;
        }
        one->ring = ring;
        g_trails[k] = one;
      }
      One& one = *g_trails[k];
      Begin(one);
      one.handle = t->handle;
      t->trail = k;
      std::atomic_ref<uint32_t*>(t->ctx->trail).store(one.ring, std::memory_order_release);
      one.ctx.store(t->ctx, std::memory_order_release);
      REXLOG_INFO("[trail] {} ({:.0f} % of a core) gets a trail: its memory is fetched ahead of it by the order of its last round", t->name,
                  100.0 * t->share);
    }
    g_trails[t->trail]->follow.store(true, std::memory_order_relaxed);
  }
  for (One* one : g_trails)
    if (PPCContext* ctx = one && one->quiet ? one->ctx.load(std::memory_order_relaxed) : nullptr)
      if (std::atomic_ref<uint32_t*>(ctx->trail).load(std::memory_order_relaxed))
        std::atomic_ref<uint32_t*>(ctx->trail).store(nullptr, std::memory_order_relaxed);
}

void LookStarts() {
  std::lock_guard lock(g_mutex);
  for (One* one : g_trails) {
    if (!one) continue;
    PPCContext* ctx = one->ctx.load(std::memory_order_relaxed);
    if (one->quiet && ctx) {
      Begin(*one);
      std::atomic_ref<uint32_t*>(ctx->trail).store(one->ring, std::memory_order_release);
    }
    one->judged = nullptr;
    one->pairs = 0;
  }
}

void PhaseEnds(int32_t phase) {
  std::lock_guard lock(g_mutex);
  for (One* one : g_trails) {
    if (!one) continue;
    if (phase >= 0 && !(phase & 1)) one->cost[0] = one->cost[1] = -1;
    PPCContext* ctx = one->ctx.load(std::memory_order_relaxed);
    u64 ticks = 0;
    if (!ctx || one->quiet || !one->follow.load(std::memory_order_relaxed) ||
        R_FAILED(svcGetInfo(&ticks, InfoType_ThreadTickCount, one->handle, u64(-1)))) {
      one->judged = nullptr;
      continue;
    }
    const u64 visits = one->follower.counts.entries;
    if (phase >= 0 && one->judged == ctx) {
      const u64 dv = visits - one->visits0;
      one->cost[Judge::Asking(uint32_t(phase)) ? 1 : 0] = dv >= 1000 ? double(ticks - one->ticks0) / double(dv) : -1;
      if ((phase & 1) && one->cost[0] > 0 && one->cost[1] > 0 && one->pairs < Judge::kMostPairs)
        one->ratios[one->pairs++] = float(one->cost[1] / one->cost[0]);
    }
    one->ticks0 = ticks, one->visits0 = visits, one->judged = ctx;
  }
}

void LookEnds(uint32_t pairs, double gain) {
  std::lock_guard lock(g_mutex);
  for (const GameThread& t : g_threads) {
    if (!t.ctx || t.trail < 0) continue;
    One& one = *g_trails[t.trail];
    if (one.ctx.load(std::memory_order_relaxed) != t.ctx || one.quiet) continue;
    const int keep = Judge::Keep(one.ratios, one.pairs, pairs / 2, gain);
    if (keep < 0) {
      if (one.pairs || one.follow.load(std::memory_order_relaxed))
        REXLOG_INFO("[trail] judged {}: {} pairs of {} timed, too few to say; it goes on asking", t.name, one.pairs, pairs);
      continue;
    }
    REXLOG_INFO("[trail] judged {}: its CPU a visit {:+.1f} % with the asks (the median of {} pairs; wanted: {:.1f} % or less): {}", t.name,
                100.0 * (Judge::Median(one.ratios, one.pairs) - 1.0), one.pairs, -100.0 * gain,
                keep ? "they go on" : "no trail until the next look");
    if (!keep) {
      one.quiet = true;
      std::atomic_ref<uint32_t*>(t.ctx->trail).store(nullptr, std::memory_order_relaxed);
    }
  }
}

void Say() {
  std::lock_guard lock(g_mutex);
  for (const GameThread& t : g_threads) {
    if (!t.ctx || t.trail < 0) continue;
    One& one = *g_trails[t.trail];
    const Follower::Counts c = one.follower.counts, o = one.said;
    one.said = c;
    const double n = double(c.entries - o.entries);
    if (n <= 0) continue;
    REXLOG_INFO("[trail] {}: {:.0f} K visits a second, {:.1f} % as the last time, {:.1f} % found again, {:.1f} % new; {:.0f} K lines asked for a second",
                t.name, n / 30e3, 100.0 * double(c.same - o.same) / n, 100.0 * double(c.found - o.found) / n,
                100.0 * double(c.lost - o.lost) / n, double(c.asked - o.asked) / 30e3);
  }
}

void Main(void*) {
  if (RexSwitchPerfSetThreadName) RexSwitchPerfSetThreadName(threadGetCurHandle(), "trail helper");
  const u64 second = armGetSystemTickFreq(), quiet = second / 2000;
  const s64 sleep = s64(std::clamp(int(REXCVAR_GET(memory_trail_look_us)), 2, 1000)) * 1000;
  u64 worked = armGetSystemTick(), chosen = worked, said = worked;
  const bool judge = REXCVAR_GET(memory_trail_judge);
  const u64 phase_len = u64(std::clamp(int(REXCVAR_GET(memory_trail_judge_ms)), 100, 10000)) * second / 1000;
  const uint32_t pairs = uint32_t(std::clamp(int(REXCVAR_GET(memory_trail_judge_pairs)), 4, int(Judge::kMostPairs)));
  const u64 every = u64(std::clamp(int(REXCVAR_GET(memory_trail_judge_every_s)), 10, 3600));
  const double gain = std::clamp(int(REXCVAR_GET(memory_trail_judge_gain)), 0, 200) / 1000.0;
  constexpr int32_t kIdle = -2;
  int32_t phase = kIdle;
  u64 phase_at = worked, next_look = worked + 30 * second;
  bool asking = true;
  for (;;) {
    uint32_t took = 0;
    bool more = false;
    for (One* one : g_trails) {
      if (!one || !one->follow.load(std::memory_order_relaxed) || one->quiet) continue;
      one->looked.store(true, std::memory_order_seq_cst);
      if (PPCContext* ctx = one->ctx.load(std::memory_order_seq_cst)) {
        const uint32_t* at = std::atomic_ref<uint32_t*>(ctx->trail).load(std::memory_order_acquire);
        if (at) {
          const uint32_t end = uint32_t(at - one->ring) & kMask;
          bool left = false;
          const uint32_t n = asking ? one->follower.Step(end, 1024, 256, Ask, &left)
                                    : one->follower.Step(end, 1024, 256, [](uint32_t) {}, &left);
          for (uint32_t k = 0; k < n; k += 16) __asm__ __volatile__("prfm pstl2keep, [%0]" : : "r"(&one->ring[(end + 256 + k) & kMask]));
          took += n;
          more |= left;
        }
      }
      one->looked.store(false, std::memory_order_release);
    }
    const u64 now = armGetSystemTick();
    if (judge && phase == kIdle && int64_t(now - next_look) >= 0) {
      LookStarts();
      phase = -1, phase_at = now, asking = true;
    } else if (judge && phase != kIdle && now - phase_at >= phase_len) {
      PhaseEnds(phase);
      phase_at = now;
      if (++phase == int32_t(2 * pairs)) {
        LookEnds(pairs, gain);
        phase = kIdle, next_look = now + every * second, asking = true;
      } else {
        asking = Judge::Asking(uint32_t(phase));
      }
    }
    if (took || more) worked = now;
    if (more) continue;
    if (now - chosen >= second) {
      if (phase == kIdle) Choose(now - chosen);
      chosen = now;
      if (now - said >= 30 * second) {
        Say();
        said = now;
      }
    }
    const u64 still = now - worked;
    svcSleepThread(still < quiet ? sleep : still < 100 * quiet ? 4 * sleep : std::max<s64>(4 * sleep, 1000000));
  }
}

}

void ThreadStarts(PPCContext* ctx, const char* name, const uint8_t* base) {
  if (!g_game_writes.load(std::memory_order_relaxed) || !REXCVAR_GET(memory_trail)) return;
  std::lock_guard lock(g_mutex);
  g_base = base;
  for (GameThread& t : g_threads) {
    if (t.ctx) continue;
    t = {};
    t.ctx = ctx;
    t.handle = threadGetCurHandle();
    std::strncpy(t.name, name ? name : "?", sizeof(t.name) - 1);
    break;
  }
  if (g_started) return;
  g_started = true;
  if (R_FAILED(threadCreate(&g_helper, Main, nullptr, nullptr, 0x10000, 0x3B, -2))) {
    REXLOG_WARN("[trail] no helper thread: the game runs without it");
    return;
  }
  const unsigned cores = unsigned(REXCVAR_GET(memory_trail_cores)) & RexSwitchProcessCoreMask();
  svcSetThreadCoreMask(g_helper.handle, -1, cores ? cores : RexSwitchAppCoreMask());
  threadStart(&g_helper);
}

void GameWrites(const Fan* fans, uint32_t rows) {
  g_fans = fans, g_fan_rows = fans ? std::min(rows, 4 * Fan::kMost) : 0;
  g_game_writes.store(true, std::memory_order_relaxed);
}

void ThreadEnds(PPCContext* ctx) {
  std::lock_guard lock(g_mutex);
  for (GameThread& t : g_threads) {
    if (t.ctx != ctx) continue;
    std::atomic_ref<uint32_t*>(ctx->trail).store(nullptr, std::memory_order_release);
    if (t.trail >= 0) {
      One& one = *g_trails[t.trail];
      one.ctx.store(nullptr, std::memory_order_seq_cst);
      one.follow.store(false, std::memory_order_relaxed);
      while (one.looked.load(std::memory_order_seq_cst)) svcSleepThread(50000);
    }
    t = {};
  }
}

#else

void ThreadStarts(PPCContext*, const char*, const uint8_t*) {}
void ThreadEnds(PPCContext*) {}
void GameWrites(const Fan*, uint32_t) {}

#endif

}
