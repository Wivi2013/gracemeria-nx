#include "renut_engine/frame_cap_grid.h"
#include "renut_engine/display_sync.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/frame_latency.h>
#include <rex/logging.h>
#include <rex/platform.h>

#include "me/me_platform_compat.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/perf/frame_stats.h"

#if REX_PLATFORM_SWITCH
#include <switch.h>
#endif

void RenutCountShownFrame();
__attribute__((weak)) void RenutCountShownFrame() {}

REXCVAR_DEFINE_BOOL(banjo_display_sync, false, "Banjo/Enhancements",
                    "OFF by default (2026-10-19): in Ryujinx every run with the thread active stalled or hung (runs 65, "
                    "67, 68), the runs without it did not; to be tried on the console with configs/"
                    "banjo_display_sync_on.toml. Latency batch 3 (2026-10-19, the Switch): a thread follows the display's refresh (its vsync "
                    "event); the frame limiter (frame_cap) releases each frame at a refresh plus a phase instead of on "
                    "its own timer, whose phase to the display slid (an image finished just after a refresh waited "
                    "almost a whole refresh more; now and then one was shown three refreshes and the next one). A frame "
                    "that ends late is released at once, as before. The [display] line every 10 s gives present -> "
                    "display and input -> display (renut_engine/display_sync.cpp)");
REXCVAR_DEFINE_BOOL(banjo_display_phase_auto, true, "Banjo/Enhancements",
                    "banjo_display_sync: the phase found by measurement: as late after the refresh as the frames' "
                    "images still reach the display at the refresh they reached before (0.25 ms later every 90 frames "
                    "in time, 2 ms earlier at one that is not, and no later than that for a minute)");
REXCVAR_DEFINE_INT32(banjo_display_phase_max_us, 12000, "Banjo/Enhancements",
                     "banjo_display_phase_auto: the latest it puts the release after the refresh (microseconds)")
    .range(0, 16000);
REXCVAR_DEFINE_INT32(banjo_display_phase_us, 0, "Banjo/Enhancements",
                     "banjo_display_sync with banjo_display_phase_auto off: the release this long after the refresh "
                     "(microseconds)")
    .range(0, 16000);

REXCVAR_DEFINE_BOOL(pacman_renut_queue_drain, true, "PacMan/Renderer",
                    "With pacman_renut_double_buffer (two swapchain images): when every new image misses its refresh for "
                    "a second (the display queue stuck one image deep: each image waits for the one the display gives "
                    "back at that same refresh), the game's next frame is released one refresh later, once; the queue "
                    "empties and every image after it is shown a refresh sooner (about 17 ms less input lag). Again at "
                    "the earliest 5 s later, doubled up to 5 minutes while the queue keeps filling again soon after "
                    "with few images in time. "
                    "Also keeps late input from pushing the frames back into it (1 ms more margin a late image)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DECLARE(bool, pacman_renut_double_buffer);
REXCVAR_DEFINE_BOOL(pacman_vblank_display_sync, false, "PacMan/Renderer",
                    "OFF BY DEFAULT in the base (slower in a game under the refresh rate: blur-nx at 18-21 fps lost 15-18 % "
                    "of its frame rate with no latency gain; pacman-nx turns it on). "
                    "The display's refresh starts the game's frames, as the 360's vertical blank paces a game: the game "
                    "waits at its Swap until the refresh plus the phase (banjo_display_phase_auto). Off: the game runs "
                    "until the render thread holds it back, with frames queued behind each other (about 3 refreshes of "
                    "input lag in the first console run). Needs banjo_display_sync; a numeric frame_cap uses the limiter")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if REX_PLATFORM_SWITCH
namespace {
ViDisplay g_win_display;
ViLayer g_win_layer;
NWindow g_win;
std::atomic<bool> g_win_ready{false};
}

extern "C" {
NWindow *nwindowGetDefault(void) { return &g_win; }

void __nx_win_init(void) {
  Result rc = viInitialize(ViServiceType_Default);
  if (R_SUCCEEDED(rc)) {
    rc = viOpenDisplay("Default", &g_win_display);
    if (R_SUCCEEDED(rc)) {
      rc = viCreateLayer(&g_win_display, &g_win_layer);
      if (R_SUCCEEDED(rc)) {
        rc = viSetLayerScalingMode(&g_win_layer, ViScalingMode_FitToLayer);
        if (R_SUCCEEDED(rc))
          rc = nwindowCreateFromLayer(&g_win, &g_win_layer);
        if (R_SUCCEEDED(rc)) {
          nwindowSetDimensions(&g_win, 1280, 720);
          g_win_ready.store(true, std::memory_order_release);
          return;
        }
        viCloseLayer(&g_win_layer);
      }
      viCloseDisplay(&g_win_display);
    }
    viExit();
  }
  diagAbortWithResult(0x2559);
}

void __nx_win_exit(void) {
  g_win_ready.store(false, std::memory_order_release);
  nwindowClose(&g_win);
  viCloseLayer(&g_win_layer);
  viCloseDisplay(&g_win_display);
  viExit();
}
}
#endif

int BlurFrameCapNow();

namespace banjo::display_sync {
namespace {
std::atomic<uint64_t> g_refresh_count{0};
std::mutex g_refresh_mutex;
std::condition_variable g_refresh_cv;

uint64_t NowNs() {
  return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                      std::chrono::steady_clock::now().time_since_epoch())
                      .count());
}

constexpr int kVsyncThreadPriority = 0x2C;
constexpr int kVsyncThreadCore = 2;
constexpr uint64_t kGridStaleNs = 100'000'000ull;
constexpr uint32_t kGoodFrames = 90;
constexpr uint64_t kPhaseStepNs = 250'000ull;
constexpr uint64_t kPhaseBackNs = 2'000'000ull;
constexpr uint64_t kHoldNs = 60'000'000'000ull;
constexpr uint32_t kFloorFrames = 32;

std::atomic<bool> g_running{false};
std::atomic<uint64_t> g_last_vsync{0};
std::atomic<uint64_t> g_period{0};
std::atomic<uint64_t> g_phase{0};

struct Release {
  uint64_t swap = 0;
  uint64_t at = 0;
  uint64_t anchor = 0;
};
constexpr uint32_t kReleases = 64;
Release g_releases[kReleases];

struct Shown {
  uint64_t swap = 0;
  uint64_t present_index = 0;
  uint64_t present_ns = 0;
  uint64_t input_ns = 0;
  uint64_t anchor = 0;
};
constexpr uint32_t kShown = 8;
std::mutex g_mutex;
Shown g_shown[kShown];
uint32_t g_shown_head = 0, g_shown_count = 0;

struct Sum {
  uint64_t n = 0;
  double total = 0, max = 0;
  void Add(double ms) {
    ++n;
    total += ms;
    max = std::max(max, ms);
  }
  double Mean() const { return n ? total / double(n) : 0.0; }
};
Sum g_present_display, g_input_display, g_release_display;
uint64_t g_refreshes = 0, g_superseded = 0, g_misses = 0, g_misses_total = 0, g_phase_ups = 0;
uint64_t g_refreshes_with_image = 0;
std::atomic<uint64_t> g_fence_test_max_ns{0}, g_release_wait_max_ns{0}, g_release_clamped{0};

uint32_t g_floor[kFloorFrames];
uint32_t g_floor_next = 0, g_floor_count = 0;
uint32_t g_good = 0;
uint64_t g_ceiling = 0, g_hold_until = 0;

double Ms(uint64_t from, uint64_t to) { return to > from ? double(to - from) / 1e6 : 0.0; }

std::atomic<bool> g_hold{false};
std::atomic<uint32_t> g_guard_us{0};
constexpr uint32_t kDrainAfter = 60;
constexpr uint64_t kDrainGapNs = 5'000'000'000ull, kDrainGapMaxNs = 300'000'000'000ull;
constexpr uint32_t kDrainWorkedImages = 30;
uint32_t g_in_time_since_drain = 0;
constexpr uint32_t kGuardStepUs = 1000, kGuardBackUs = 250, kGuardGood = 180, kGuardMaxUs = 8000;
uint64_t g_presented_at_vsync = 0;
uint32_t g_late_run = 0, g_guard_good = 0;
uint64_t g_last_drain = 0, g_drain_gap = kDrainGapNs;
uint64_t g_late_images = 0, g_drains = 0;

void QueueDrainAtRefresh(int ready, uint64_t now) {
  static const bool on = QueueDrainOn();
  if (!on || ready < 0)
    return;
  if (ready == 0) {
    ++g_late_images;
    g_guard_good = 0;
    g_guard_us.store(std::min(g_guard_us.load(std::memory_order_relaxed) + kGuardStepUs, kGuardMaxUs),
                     std::memory_order_relaxed);
    const bool worked = g_in_time_since_drain >= kDrainWorkedImages;
    if (++g_late_run >= kDrainAfter && (!g_last_drain || now - g_last_drain >= (worked ? kDrainGapNs : g_drain_gap))) {
      g_drain_gap = !worked && g_last_drain && now - g_last_drain < 2 * g_drain_gap
                        ? std::min(g_drain_gap * 2, kDrainGapMaxNs)
                        : kDrainGapNs;
      g_last_drain = now;
      g_in_time_since_drain = 0;
      g_hold.store(true, std::memory_order_release);
      ++g_drains;
      g_late_run = 0;
    }
    return;
  }
  g_late_run = 0;
  ++g_in_time_since_drain;
  if (++g_guard_good >= kGuardGood) {
    g_guard_good = 0;
    const uint32_t guard = g_guard_us.load(std::memory_order_relaxed);
    g_guard_us.store(guard > kGuardBackUs ? guard - kGuardBackUs : 0, std::memory_order_relaxed);
  }
}

std::atomic<bool> g_pacing{false};
std::mutex g_tick_mutex;
std::condition_variable g_tick_cv;
std::atomic<uint64_t> g_ticks{0}, g_ticks_skipped{0};
uint64_t g_ticks_reported = 0;
constexpr uint32_t kPacingGoodImages = 180;
constexpr uint64_t kPacingHoldNs = 300'000'000'000ull;

void PacingPhaseAtRefresh(int ready, uint64_t now) {
  if (!REXCVAR_GET(banjo_display_phase_auto))
    return;
  const uint64_t max = uint64_t(REXCVAR_GET(banjo_display_phase_max_us)) * 1000;
  std::lock_guard lock(g_mutex);
  if (g_hold_until && now > g_hold_until)
    g_hold_until = 0;
  if (!g_hold_until)
    g_ceiling = max;
  const uint64_t phase = g_phase.load(std::memory_order_relaxed);
  if (ready == 0) {
    ++g_misses;
    ++g_misses_total;
    const uint64_t back = phase > kPhaseBackNs ? phase - kPhaseBackNs : 0;
    g_phase.store(back, std::memory_order_relaxed);
    g_ceiling = back;
    g_hold_until = now + kPacingHoldNs;
    g_good = 0;
  } else if (ready == 1 && ++g_good >= kPacingGoodImages) {
    g_good = 0;
    const uint64_t up = std::min(phase + kPhaseStepNs, g_ceiling);
    if (up > phase) {
      g_phase.store(up, std::memory_order_relaxed);
      ++g_phase_ups;
    }
  }
}

void PhaseFrame(uint32_t refreshes, uint64_t now) {
  if (!REXCVAR_GET(banjo_display_phase_auto))
    return;
  const uint64_t max = uint64_t(REXCVAR_GET(banjo_display_phase_max_us)) * 1000;
  if (g_hold_until && now > g_hold_until) {
    g_hold_until = 0;
    g_ceiling = max;
  }
  if (!g_hold_until)
    g_ceiling = max;
  uint32_t floor = refreshes;
  for (uint32_t i = 0; i < g_floor_count; ++i)
    floor = std::min(floor, g_floor[i]);
  g_floor[g_floor_next] = refreshes;
  g_floor_next = (g_floor_next + 1) % kFloorFrames;
  g_floor_count = std::min(g_floor_count + 1, kFloorFrames);
  const uint64_t phase = g_phase.load(std::memory_order_relaxed);
  if (refreshes > floor && g_floor_count > 1) {
    ++g_misses;
    ++g_misses_total;
    const uint64_t back = phase > kPhaseBackNs ? phase - kPhaseBackNs : 0;
    g_phase.store(back, std::memory_order_relaxed);
    g_ceiling = back;
    g_hold_until = now + kHoldNs;
    g_good = 0;
    g_floor_count = 0;
    g_floor_next = 0;
    return;
  }
  if (++g_good >= kGoodFrames) {
    g_good = 0;
    const uint64_t up = std::min(phase + kPhaseStepNs, g_ceiling);
    if (up > phase) {
      g_phase.store(up, std::memory_order_relaxed);
      ++g_phase_ups;
    }
  }
}

void AtRefresh(uint64_t now, uint64_t period) {
  uint64_t indices[kShown];
  uint32_t count = 0;
  {
    std::lock_guard lock(g_mutex);
    ++g_refreshes;
    for (uint32_t k = 0; k < g_shown_count; ++k)
      indices[count++] = g_shown[(g_shown_head + k) % kShown].present_index;
  }
  uint64_t done_index = 0;
  for (uint32_t k = 0; k < count; ++k) {
    const uint64_t t0 = NowNs();
    const int done = renut::gpu::Video::PresentDone(indices[k]);
    const uint64_t took = NowNs() - t0;
    if (took > g_fence_test_max_ns.load(std::memory_order_relaxed))
      g_fence_test_max_ns.store(took, std::memory_order_relaxed);
    if (done == 0)
      break;
    done_index = indices[k];
  }
  if (!done_index)
    return;
  std::lock_guard lock(g_mutex);
  int newest = -1;
  for (uint32_t k = 0; k < g_shown_count; ++k) {
    if (g_shown[(g_shown_head + k) % kShown].present_index == done_index) {
      newest = int(k);
      break;
    }
  }
  if (newest < 0)
    return;
  ++g_refreshes_with_image;
  RenutCountShownFrame();
  g_superseded += uint64_t(newest);
  const Shown s = g_shown[(g_shown_head + uint32_t(newest)) % kShown];
  g_shown_head = (g_shown_head + uint32_t(newest) + 1) % kShown;
  g_shown_count -= uint32_t(newest) + 1;
  g_present_display.Add(Ms(s.present_ns, now));
  if (s.input_ns)
    g_input_display.Add(Ms(s.input_ns, now));
  if (s.anchor && period) {
    g_release_display.Add(Ms(s.anchor, now));
    const double refreshes = double(now - s.anchor) / double(period);
    PhaseFrame(uint32_t(std::lround(refreshes)), now);
  }
}

void Run() {
#if REX_PLATFORM_SWITCH
  const bool priority_ok = RexSwitchSetCurrentThreadPriorityOk(kVsyncThreadPriority);
  const bool core_ok = RexSwitchPinCurrentThreadToCore(kVsyncThreadCore);
  ViDisplay own{};
  ViDisplay *display = g_win_ready.load(std::memory_order_acquire) ? &g_win_display : nullptr;
  Event vsync{};
  if (!display) {
    const Result rc = viOpenDefaultDisplay(&own);
    if (R_FAILED(rc)) {
      REXLOG_WARN("[display] cannot open the display (0x{:X}): the frame limiter keeps its own timer "
                  "(banjo_display_sync)", rc);
      return;
    }
    display = &own;
  }
  if (const Result rc = viGetDisplayVsyncEvent(display, &vsync); R_FAILED(rc)) {
    REXLOG_WARN("[display] no vsync event from the display (0x{:X}): the frame limiter keeps its own timer "
                "(banjo_display_sync)", rc);
    if (display == &own)
      viCloseDisplay(&own);
    return;
  }
  g_phase.store(REXCVAR_GET(banjo_display_phase_auto) ? 0 : uint64_t(REXCVAR_GET(banjo_display_phase_us)) * 1000,
                std::memory_order_relaxed);
  REXLOG_INFO("[display] the frame limiter follows the display's refresh (banjo_display_sync), the phase {} "
              "(thread at priority 0x{:X}{}, core {}{})",
              REXCVAR_GET(banjo_display_phase_auto)
                  ? fmt::format("found by measurement, at most {} us (banjo_display_phase_auto)",
                                REXCVAR_GET(banjo_display_phase_max_us))
                  : fmt::format("{} us (banjo_display_phase_us)", REXCVAR_GET(banjo_display_phase_us)),
              kVsyncThreadPriority, priority_ok ? "" : " NOT accepted", kVsyncThreadCore, core_ok ? "" : " NOT accepted");
  g_running.store(true, std::memory_order_release);
  uint64_t last = 0;
  double period = 1e9 / 60.0;
  for (;;) {
    if (R_FAILED(eventWait(&vsync, 100'000'000ull)))
      continue;
    eventClear(&vsync);
    const uint64_t now = NowNs();
    if (last) {
      const uint64_t gap = now - last;
      if (gap < 8'000'000ull)
        continue;
      const double refreshes = std::max(1.0, std::round(double(gap) / period));
      if (refreshes <= 4.0)
        period += (double(gap) / refreshes - period) / 64.0;
    }
    last = now;
    g_period.store(uint64_t(period), std::memory_order_relaxed);
    g_last_vsync.store(now, std::memory_order_release);
    {
      std::lock_guard lock(g_refresh_mutex);
      g_refresh_count.fetch_add(1, std::memory_order_release);
    }
    g_refresh_cv.notify_all();
    const uint64_t presented = renut::gpu::Video::PresentCount();
    const bool new_image = presented != g_presented_at_vsync;
    g_presented_at_vsync = presented;
    const int ready = new_image ? renut::gpu::Video::PresentDone(presented) : -1;
    QueueDrainAtRefresh(ready, now);
    AtRefresh(now, uint64_t(period));
    if (g_pacing.load(std::memory_order_relaxed)) {
      PacingPhaseAtRefresh(ready, now);
      if (TakeHold()) {
        g_ticks_skipped.fetch_add(1, std::memory_order_relaxed);
        continue;
      }
      if (const uint64_t phase = g_phase.load(std::memory_order_relaxed))
        svcSleepThread(int64_t(phase));
      {
        std::lock_guard lock(g_tick_mutex);
        g_ticks.fetch_add(1, std::memory_order_relaxed);
      }
      g_tick_cv.notify_one();
    }
  }
#endif
}

}

bool FramePacingOn() {
  return REXCVAR_GET(pacman_vblank_display_sync) && REXCVAR_GET(banjo_display_sync);
}

void WaitForFrameStart() {
  g_pacing.store(true, std::memory_order_relaxed);
  Start();
  if (!g_running.load(std::memory_order_acquire))
    return;
  static uint64_t seen = 0;
  std::unique_lock lock(g_tick_mutex);
  constexpr uint64_t kResyncTicks = 3;
  if (g_ticks.load(std::memory_order_relaxed) - seen >= kResyncTicks)
    seen = g_ticks.load(std::memory_order_relaxed);
  const auto waiting = std::chrono::steady_clock::now();
  g_tick_cv.wait_for(lock, std::chrono::milliseconds(50),
                     [] { return g_ticks.load(std::memory_order_relaxed) != seen; });
  seen = g_ticks.load(std::memory_order_relaxed);
  lock.unlock();
  renut::frame_stats::OnGameThreadWait(
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - waiting).count(), 2);
}

bool QueueDrainOn() {
  return REXCVAR_GET(pacman_renut_queue_drain) && REXCVAR_GET(pacman_renut_double_buffer) &&
         REXCVAR_GET(banjo_display_sync);
}

bool TakeHold() {
  if (!g_hold.load(std::memory_order_relaxed))
    return false;
  return g_hold.exchange(false, std::memory_order_acquire);
}

uint32_t LateInputGuardUs() {
  return g_guard_us.load(std::memory_order_relaxed);
}

uint64_t WaitRefresh(uint64_t seen, uint64_t timeout_ns) {
  std::unique_lock lock(g_refresh_mutex);
  if (timeout_ns)
    g_refresh_cv.wait_for(lock, std::chrono::nanoseconds(timeout_ns),
                          [&] { return g_refresh_count.load(std::memory_order_acquire) != seen; });
  return g_refresh_count.load(std::memory_order_acquire);
}

void Start() {
#if REX_PLATFORM_SWITCH
  static std::once_flag once;
  std::call_once(once, [] {
    if (REXCVAR_GET(banjo_display_sync)) {
      banjo::renut_gpu::StartLongLivedThread(&Run, 128 * 1024);
      rex::graphics::g_display_refresh_wait = &WaitRefresh;
    }
  });
#endif
}

REXCVAR_DEFINE_BOOL(banjo_display_sync_no_late_snap, true, "Banjo/Enhancements",
                    "Frame cap with the display's refresh (2026-11-23): a frame is never held past its own time (the "
                    "previous release plus the frame) to meet the refresh grid: after a late frame went off the grid, "
                    "the next one waited up to a whole refresh more (Nutty Acres' 1 % lows below the cap)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_display_sync_no_late_snap_multi, false, "Banjo/Enhancements",
                    "Port 677 (prototype-nx, 2026-12-07; OFF: a frame released off the refresh grid can be shown for an "
                    "uneven number of refreshes, a pacing change one game's console run measured only): "
                    "banjo_display_sync_no_late_snap also at caps of two refreshes or more (30 fps at 60 Hz): a frame "
                    "below the cap is never held past the previous release plus the frame to meet the grid")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(display_sync_timed_caps, true, "Banjo/Enhancements",
                    "A frame cap that is no whole number of refreshes (35, 40, 45, 50 and 55 at 60 Hz) is paced by the "
                    "limiter's own timer: one frame every 1 / cap seconds, each shown at the refresh after it. false: by "
                    "the refresh grid, which rounds it (35 and 40 ran at 30, 45 to 55 at 60), as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool TimedCapsOn() {
  static const bool on = REXCVAR_GET(display_sync_timed_caps);
  return on;
}
std::atomic<uint64_t> g_late_snaps_avoided{0};
bool NoLateSnapOn() {
  static const bool on = REXCVAR_GET(banjo_display_sync_no_late_snap);
  return on && banjo::renut_gpu::g_ab_off_plain != 205;
}
uint64_t LateSnapsAvoided() { return g_late_snaps_avoided.load(std::memory_order_relaxed); }

uint64_t NextRelease(uint64_t now, uint64_t previous, uint64_t frame_ns, bool *anchored) {
  *anchored = false;
  if (!g_running.load(std::memory_order_acquire))
    return 0;
  const uint64_t vsync = g_last_vsync.load(std::memory_order_acquire);
  const uint64_t period = g_period.load(std::memory_order_relaxed);
  if (!vsync || !period || now > vsync + kGridStaleNs)
    return 0;
  const uint64_t refreshes = CapRefreshes(frame_ns, period, TimedCapsOn());
  if (!refreshes)
    return 0;
  const uint64_t frame = refreshes * period;
  if (previous && now >= previous + frame)
    return now;
  const uint64_t phase = g_phase.load(std::memory_order_relaxed);
  const uint64_t earliest = std::max(now, previous ? previous + frame - period / 2 : now);
  const int64_t from = int64_t(earliest) - int64_t(vsync + phase);
  const int64_t n = from <= 0 ? -((-from) / int64_t(period)) : (from + int64_t(period) - 1) / int64_t(period);
  const int64_t at = int64_t(vsync + phase) + n * int64_t(period);
  uint64_t release = uint64_t(std::max<int64_t>(at, int64_t(now)));
  static const bool multi = REXCVAR_GET(banjo_display_sync_no_late_snap_multi);
  if (previous && (refreshes == 1 || multi) && release > previous + frame && NoLateSnapOn()) {
    g_late_snaps_avoided.fetch_add(1, std::memory_order_relaxed);
    return std::max(now, previous + frame);
  }
  const uint64_t wait = release - now;
  if (wait > g_release_wait_max_ns.load(std::memory_order_relaxed))
    g_release_wait_max_ns.store(wait, std::memory_order_relaxed);
  if (wait > frame + period) {
    g_release_clamped.fetch_add(1, std::memory_order_relaxed);
    return now;
  }
  *anchored = true;
  return release;
}

REXCVAR_DEFINE_BOOL(street12_present_two_refreshes, false, "Street12/Pacing",
                    "With a numeric frame_cap of two refreshes or more (30 at 60 Hz): each image is presented no sooner "
                    "than half a refresh before its frame's last refresh, so all are shown the same number of refreshes "
                    "after their frame began (even 33.3 ms steps). false: an image goes to the display as soon as it is "
                    "drawn. Off in the base (it holds the render thread up to a frame: for a game fixed at a cap of two "
                    "refreshes); a port with a 30 fps release turns it on")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
std::atomic<uint64_t> g_cadence_holds{0}, g_cadence_hold_ns{0}, g_cadence_late{0};

void HoldPresentForCadence(uint64_t swap) {
  static const bool on = REXCVAR_GET(street12_present_two_refreshes);
  if (!on || !g_running.load(std::memory_order_acquire))
    return;
  const int fps = ::BlurFrameCapNow();
  const uint64_t period = g_period.load(std::memory_order_relaxed);
  if (fps <= 0 || !period)
    return;
  const uint64_t frame_ns = 1'000'000'000ull / uint64_t(fps);
  const uint64_t refreshes = CapRefreshes(frame_ns, period, TimedCapsOn());
  if (refreshes < 2)
    return;
  uint64_t start = 0;
  {
    std::lock_guard lock(g_mutex);
    const Release &r = g_releases[swap % kReleases];
    if (r.swap == swap && r.anchor)
      start = r.at;
  }
  if (!start)
    return;
  const uint64_t target = start + refreshes * period - period / 2;
  uint64_t now = NowNs();
  if (now >= target) {
    if (now > start + refreshes * period)
      g_cadence_late.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  if (target - now > refreshes * period)
    return;
  const uint64_t from = now;
  constexpr uint64_t kTail = 50'000;
  while (now < target) {
    if (target - now > kTail)
      std::this_thread::sleep_for(std::chrono::nanoseconds(target - now - kTail));
    else {
#if defined(__aarch64__)
      __asm__ __volatile__("yield");
#else
      std::this_thread::yield();
#endif
    }
    now = NowNs();
  }
  g_cadence_holds.fetch_add(1, std::memory_order_relaxed);
  g_cadence_hold_ns.fetch_add(now - from, std::memory_order_relaxed);
}

std::string CadenceReport() {
  const uint64_t holds = g_cadence_holds.exchange(0, std::memory_order_relaxed);
  const uint64_t ns = g_cadence_hold_ns.exchange(0, std::memory_order_relaxed);
  const uint64_t late = g_cadence_late.exchange(0, std::memory_order_relaxed);
  if (!holds && !late)
    return {};
  return fmt::format("presents held for the cadence {} (mean {:.1f} ms), {} past the frame's last refresh (street12_present_two_refreshes)",
                     holds, holds ? double(ns) / double(holds) / 1e6 : 0.0, late);
}

void NoteRelease(uint64_t at, bool anchored) {
  if (!g_running.load(std::memory_order_acquire))
    return;
  const uint64_t swap = rex::latency::SwapCount() + 1;
  std::lock_guard lock(g_mutex);
  Release &r = g_releases[swap % kReleases];
  r.swap = swap;
  r.at = at;
  r.anchor = anchored ? at - std::min(at, g_phase.load(std::memory_order_relaxed)) : 0;
}

void NotePresented(uint64_t swap) {
  if (!g_running.load(std::memory_order_acquire)) {
    RenutCountShownFrame();
    return;
  }
  const uint64_t now = NowNs();
  const uint64_t index = renut::gpu::Video::PresentCount();
  const uint64_t input = rex::latency::InputTimeOf(swap);
  std::lock_guard lock(g_mutex);
  const Release &r = g_releases[swap % kReleases];
  Shown s;
  s.swap = swap;
  s.present_index = index;
  s.present_ns = now;
  s.input_ns = input;
  s.anchor = r.swap == swap ? r.anchor : 0;
  if (g_shown_count == kShown) {
    g_shown_head = (g_shown_head + 1) % kShown;
    --g_shown_count;
    ++g_superseded;
  }
  g_shown[(g_shown_head + g_shown_count) % kShown] = s;
  ++g_shown_count;
}

std::string Report() {
  if (!g_running.load(std::memory_order_acquire))
    return {};
  std::lock_guard lock(g_mutex);
  const uint64_t period = g_period.load(std::memory_order_relaxed);
  std::string line = fmt::format(
      "refresh {:.3f} ms, {} refreshes ({} with a new image); present -> display {:.1f} ms (max {:.1f}), input -> "
      "display {:.1f} ms (max {:.1f}), release -> display {:.1f} ms; {} images never shown (a newer one was ready "
      "first); phase {:.2f} ms after the refresh{}, {} misses ({} in all), {} steps later; slowest fence test {:.2f} "
      "ms, longest release wait {:.1f} ms, {} clamped",
      double(period) / 1e6, g_refreshes, g_refreshes_with_image, g_present_display.Mean(), g_present_display.max,
      g_input_display.Mean(), g_input_display.max, g_release_display.Mean(), g_superseded,
      double(g_phase.load(std::memory_order_relaxed)) / 1e6,
      g_hold_until ? fmt::format(" (held at most {:.2f} ms)", double(g_ceiling) / 1e6) : std::string(), g_misses,
      g_misses_total, g_phase_ups, double(g_fence_test_max_ns.exchange(0, std::memory_order_relaxed)) / 1e6,
      double(g_release_wait_max_ns.exchange(0, std::memory_order_relaxed)) / 1e6,
      g_release_clamped.exchange(0, std::memory_order_relaxed));
  line += fmt::format("; frames not held past their time for the grid (banjo_display_sync_no_late_snap) {} since the start",
                      LateSnapsAvoided());
  g_present_display = g_input_display = g_release_display = Sum{};
  g_refreshes = g_refreshes_with_image = g_superseded = g_misses = g_phase_ups = 0;
  static const bool drain_on = QueueDrainOn();
  if (drain_on) {
    line += fmt::format("; double buffering: {} new images not finished at their refresh, {} queue drains in all, late "
                        "input margin +{:.2f} ms (pacman_renut_queue_drain)",
                        g_late_images, g_drains, double(g_guard_us.load(std::memory_order_relaxed)) / 1000.0);
    g_late_images = 0;
  }
  if (g_pacing.load(std::memory_order_relaxed)) {
    const uint64_t ticks = g_ticks.load(std::memory_order_relaxed);
    line += fmt::format("; frames started by the display at the refresh plus the phase: {}, {} refreshes skipped in all "
                        "(pacman_vblank_display_sync)",
                        ticks - g_ticks_reported, g_ticks_skipped.load(std::memory_order_relaxed));
    g_ticks_reported = ticks;
  }
  return line;
}

}
