#include "profiler/profiler.h"

#include <rex/cvar.h>
#include <rex/platform.h>
#include <rex/system/wait_registry.h>

#include <array>
#include <atomic>
#include <chrono>
#include <mutex>

#include "renut_engine/perf/frame_stats.h"

#if REX_PLATFORM_SWITCH
#include <switch.h>

#include "profiler/switch_cpu_profiler.h"
#include "profiler/switch_stall_watch.h"
#endif

REXCVAR_DEFINE_BOOL(banjo_show_profiler, false, "Nuts&Bolts/Profiler",
    "Show the CPU/GPU profiler window (Unleashed's F1 profiler; F5 toggles it on PC).");
REXCVAR_DEFINE_BOOL(banjo_show_fps, false, "Nuts&Bolts/Profiler",
    "Show the FPS counter (frames per second) in the top-left corner, in the game menu's style (F1 toggles it on "
    "PC). Off by default; changes at once.");
REXCVAR_DEFINE_BOOL(banjo_cpu_profiler, false, "Nuts&Bolts/Profiler",
    "[Switch] Sampling CPU profiler: pauses each thread every 2 ms to read where it is; every 30 s writes the "
    "hottest code of each thread to logs/rex/ac6_profiler.log (name it with tools/switch-cpu-profile.py).")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_slow_frame_profile_ms, 0, "Nuts&Bolts/Profiler",
    "[Switch] With banjo_cpu_profiler: frames whose game-thread work took at least this many ms get a report of "
    "their own (0 = off).")
    .range(0, 1000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_stall_watch_seconds, 1, "Nuts&Bolts/Profiler",
    "[Switch] Stall watchdog: after this many seconds without a game frame, write what every thread is doing to "
    "logs/rex/ac6_profiler.log, and count frames over 100 ms (0 = off).")
    .range(0, 60)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_stall_watch_critsec_owner, true, "Nuts&Bolts/Profiler",
    "[Switch] With banjo_stall_watch_waits: a dump shows, for a wait on an event inside a guest critical section "
    "(RtlEnterCriticalSection's slow path), the section's lock count, recursion and owner by thread name (each blocking "
    "wait also notes its object's address and the thread's KTHREAD).")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_stall_watch_waits, true, "Nuts&Bolts/Profiler",
    "[Switch] With the stall watchdog: each dump lists the guest threads blocked in a wait, on what and for how long, "
    "and whether that object was set after the wait began (each blocking wait and each set or release is noted).")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_stall_watch_quiet_seconds, 0, "Nuts&Bolts/Profiler",
    "[Switch] With the stall watchdog: dump when no file has been read for this many seconds, even while frames still "
    "come (two dumps at most until reads resume; 0 = off). A file named stall_dump in logs/rex/ also dumps (on demand).")
    .range(0, 3600)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace banjo::profiler {
namespace {

constexpr size_t kSeries = static_cast<size_t>(Series::kCount);

struct Value {
  std::atomic<double> ms{0.0};
  std::atomic<bool> set{false};
};
std::array<Value, kSeries> g_values;

void Store(Series s, double ms) {
  auto& v = g_values[static_cast<size_t>(s)];
  v.ms.store(ms, std::memory_order_relaxed);
  v.set.store(true, std::memory_order_relaxed);
}

using Clock = std::chrono::steady_clock;
Clock::time_point g_lastFrame{};
Clock::time_point g_lastPresent{};
std::atomic<bool> g_mainRegistered{false};

std::mutex g_infoMutex;
std::string g_api = "ReXGlue Xenos emulation";
std::string g_device;

}

const char* SeriesName(Series s) {
  switch (s) {
    case Series::kApplication: return "Application";
    case Series::kTick: return "Update (appMainTickPreDraw)";
    case Series::kDraw: return "Draw (appMainDraw)";
    case Series::kLimiterWait: return "Frame Limiter Wait";
    case Series::kGpuFrame: return "GPU Frame";
    case Series::kPresent: return "Present";
    case Series::kRenderThread: return "Render thread (Renut)";
    default: return "?";
  }
}

double Current(Series s) { return g_values[static_cast<size_t>(s)].ms.load(std::memory_order_relaxed); }
bool HasValue(Series s) { return g_values[static_cast<size_t>(s)].set.load(std::memory_order_relaxed); }

void RecordTick(double ms) { Store(Series::kTick, ms); }
void RecordDraw(double ms) { Store(Series::kDraw, ms); }
void RecordLimiterWait(double ms) {
  Store(Series::kLimiterWait, ms);
  if (ms > 0.0)
    renut::frame_stats::OnGameThreadWait(ms, 3);
}
void SetGpuFrameMs(double ms) { Store(Series::kGpuFrame, ms); }
void SetRenderThreadMs(double ms) { Store(Series::kRenderThread, ms); }

void RecordHostPresent() {
  const auto now = Clock::now();
  if (g_lastPresent != Clock::time_point{}) {
    Store(Series::kPresent, std::chrono::duration<double, std::milli>(now - g_lastPresent).count());
  }
  g_lastPresent = now;
}

static std::atomic<int64_t> g_presentBoundaryNs{0};
void FrameBoundaryAtSwap() {
  const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
  const int64_t present = g_presentBoundaryNs.load(std::memory_order_relaxed);
  if (present != 0 && now - present < 1'000'000'000)
    return;
  FrameBoundary();
  g_presentBoundaryNs.store(0, std::memory_order_relaxed);
}

void FrameBoundary() {
  const auto now = Clock::now();
  g_presentBoundaryNs.store(std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count(),
                            std::memory_order_relaxed);
  if (g_lastFrame != Clock::time_point{}) {
    Store(Series::kApplication, std::chrono::duration<double, std::milli>(now - g_lastFrame).count());
  }
  g_lastFrame = now;

#if REX_PLATFORM_SWITCH
  if (!g_mainRegistered.exchange(true, std::memory_order_relaxed)) {
    os::switch_cpu_profiler::RegisterCurrentThread("main");
  }
  os::switch_cpu_profiler::FrameWorkEnd();
  os::switch_stall_watch::OnFrame();
  os::switch_cpu_profiler::FrameWorkStart();
#endif
}

void SetRendererInfo(const char* api, const char* device) {
  std::lock_guard<std::mutex> lock(g_infoMutex);
  g_api = api ? api : "";
  g_device = device ? device : "";
}

std::string RendererApi() {
  std::lock_guard<std::mutex> lock(g_infoMutex);
  return g_api;
}

std::string RendererDevice() {
  std::lock_guard<std::mutex> lock(g_infoMutex);
  return g_device;
}

std::string ThreadCpuUsage() {
  std::string out;
#if REX_PLATFORM_SWITCH
  os::switch_cpu_profiler::AppendThreadCpuUsage(out);
#endif
  return out;
}

ProcessCpuUsage QueryProcessCpuUsage() {
  ProcessCpuUsage out;
#if REX_PLATFORM_SWITCH
  static std::mutex s_cpu_mutex;
  static uint64_t s_last_thread_ticks = 0;
  static uint64_t s_last_wall_ticks = 0;
  static ProcessCpuUsage s_cached{};
  std::lock_guard<std::mutex> lock(s_cpu_mutex);
  const uint64_t wall = armGetSystemTick();
  const uint64_t freq = armGetSystemTickFreq();
  if (s_last_wall_ticks == 0 || wall - s_last_wall_ticks >= freq) {
    const uint64_t ticks = os::switch_cpu_profiler::TotalThreadTicks();
    if (s_last_wall_ticks != 0 && wall > s_last_wall_ticks && ticks >= s_last_thread_ticks) {
      const double pct = 100.0 * double(ticks - s_last_thread_ticks) / double(wall - s_last_wall_ticks);
      s_cached.valid = true;
      s_cached.pct_one_core = pct;
      s_cached.pct_four_cores = pct / 4.0;
    }
    s_last_thread_ticks = ticks;
    s_last_wall_ticks = wall;
  }
  out = s_cached;
#endif
  return out;
}

void Start() {
#if REX_PLATFORM_SWITCH
  os::switch_cpu_profiler::SetSlowFrameThreshold(
      static_cast<uint32_t>(REXCVAR_GET(banjo_slow_frame_profile_ms)));
  os::switch_cpu_profiler::Start(REXCVAR_GET(banjo_cpu_profiler));
  rex::system::waitreg::g_objects_on.store(REXCVAR_GET(banjo_stall_watch_critsec_owner),
                                           std::memory_order_relaxed);
  os::switch_stall_watch::Start(static_cast<double>(REXCVAR_GET(banjo_stall_watch_seconds)),
                                static_cast<double>(REXCVAR_GET(banjo_stall_watch_quiet_seconds)),
                                REXCVAR_GET(banjo_stall_watch_waits));
#endif
}

}

#if REX_PLATFORM_SWITCH
extern "C" {
void RexSwitchAppThreadCreated(u32 handle) {
  os::switch_cpu_profiler::RegisterThread(handle, "thread");
}
void RexSwitchAppThreadNamed(u32 handle, const char* name) {
  os::switch_cpu_profiler::RegisterThread(handle, name);
}
void RexSwitchAppThreadClosed(u32 handle) {
  os::switch_cpu_profiler::UnregisterThread(handle);
}
}
#endif
