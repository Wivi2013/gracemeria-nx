#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/hook.h>
#include <rex/ppc.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <thread>

#include "cutscene_clock.h"
#include "profiler/profiler.h"
#include "renut_engine/display_sync.h"
#include "renut_engine/limiter_spin.h"
#include <rex/audio/played_clock.h>
#include <rex/system/gracemeria_movie.h>

REXCVAR_DEFINE_BOOL(renut_limiter_spin_hint, false, "Nuts&Bolts/Performance",
                    "The frame limiter's last 50 us before a release spin on the CPU's yield hint, not 400 us of kernel yields "
                    "(65,000 syscalls a second at a 30 fps cap). false: as before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_native_reverb, false, "Katamari/Not built", "N&B's native XAudio reverb (not in this port)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_native_reverb_verify, false, "Katamari/Not built", "Verify mode of the above (not in this port)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_native_xaudio_src, false, "Katamari/Not built", "N&B's native XAudio SRC (not in this port)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_native_xaudio_src_verify, false, "Katamari/Not built", "Verify mode of the above (not in this port)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(disable_msaa, false, "Katamari/Graphics",
                    "Not read in this port (N&B's key): msaa_level sets the samples (4, 2 or 1)");

REXCVAR_DEFINE_STRING(frame_cap, "30", "Katamari/Performance",
                      "Frame rate cap of missions (flight): 30 (the default), a number of frames a second, Game (the game's own "
                      "presentation interval: none in AC6) or Off (no cap). Menus always run at 60 and cutscenes at 30")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

static std::atomic<int> g_game_interval_fps{0};
void renutSetPresentationInterval(uint32_t interval) {
  const int fps = interval == 2 ? 30 : interval == 4 ? 20 : interval == 8 ? 15 : 0;
  static std::atomic<bool> logged{false};
  if (g_game_interval_fps.exchange(fps, std::memory_order_relaxed) != fps || fps ||
      !logged.exchange(true, std::memory_order_relaxed))
    REXLOG_INFO("[renut] the game's presentation interval {:08X}: frame_cap \"Game\" paces {}", interval,
                fps ? std::to_string(fps) + " frames a second" : std::string("as \"Off\" (the display's refresh)"));
}
namespace {
int FrameCapSetting() {
  const std::string &v = REXCVAR_GET(frame_cap);
  if (v == "Game" || v == "game")
    return -1;
  return v.empty() || v == "Off" ? 0 : std::atoi(v.c_str());
}
}

static std::atomic<int> g_frame_cap_live{-1};
void BlurSetFrameCapLive(int fps) {
  g_frame_cap_live.store(fps == -2 ? -2 : fps < 0 ? 0 : fps, std::memory_order_relaxed);
}
int BlurFrameCapNow() {
  const int live = g_frame_cap_live.load(std::memory_order_relaxed);
  if (live >= 0)
    return live;
  const int setting = live == -2 ? -1 : FrameCapSetting();
  return setting < 0 ? g_game_interval_fps.load(std::memory_order_relaxed) : setting;
}

REXCVAR_DEFINE_BOOL(gracemeria_diag_demo_calls, false, "Gracemeria/Diagnostics",
                    "Diagnostic: logs a line a second with the calls of AC6's cutscene task (sub_82194F40)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
namespace {
std::atomic<int64_t> g_demo_frame_ms{0};
int64_t SteadyMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
}
REX_EXTERN(__imp__sub_82194F40);
REX_HOOK_RAW(sub_82194F40) {
  const int64_t now = SteadyMs();
  g_demo_frame_ms.store(now, std::memory_order_relaxed);
  static const bool diag = REXCVAR_GET(gracemeria_diag_demo_calls);
  if (diag) [[unlikely]] {
    static std::atomic<uint32_t> calls{0};
    static std::atomic<int64_t> second{0};
    calls.fetch_add(1, std::memory_order_relaxed);
    int64_t last = second.load(std::memory_order_relaxed);
    if (now / 1000 != last && second.compare_exchange_strong(last, now / 1000))
      REXLOG_INFO("[gracemeria] cutscene task calls (1 s): {}", calls.exchange(0));
  }
  __imp__sub_82194F40(ctx, base);
}

// The cutscene's own step: AC6 passes it a fixed 1/29.97 s a drawn frame, whatever the frame took, so the picture fell
// behind the voices and subtitles with each late frame. It draws nothing: run it again for the time that was lost.
static std::atomic<uint32_t> g_drawn_frames{0};
REX_EXTERN(__imp__sub_82186528);
REX_HOOK_RAW(sub_82186528) {
  constexpr uint32_t kEnded = 4, kVoiceStarted = 0x1370D;
  static gracemeria::CutsceneClock clock;
  static uint32_t frames = 0, extra = 0;
  static int64_t started_ms = 0;
  const auto scene = ctx.r3;
  const uint8_t *const object = base + scene.u32;
  const bool voice = object[kVoiceStarted] != 0;
  const auto now = std::chrono::steady_clock::now().time_since_epoch();
  const int steps = clock.Steps(std::chrono::duration_cast<std::chrono::microseconds>(now).count(), rex::audio::PlayedUs(),
                                g_drawn_frames.load(std::memory_order_relaxed), voice);
  if (!voice) {
    frames = extra = 0;
    started_ms = SteadyMs();
  }
  const auto ended = [&] { return (object[kEnded] | object[kEnded + 1] | object[kEnded + 2] | object[kEnded + 3]) != 0; };
  const bool was_ended = ended();
  __imp__sub_82186528(ctx, base);
  ++frames;
  for (int i = 1; i < steps && !ended(); ++i, ++extra) {
    ctx.r3 = scene;
    __imp__sub_82186528(ctx, base);
  }
  if (!was_ended && ended()) {
    REXLOG_INFO("[gracemeria] cutscene scene ended: {} frames drawn in {} ms, {} extra steps to keep up with the voices",
                frames, SteadyMs() - started_ms, extra);
  }
}

REX_EXTERN(__imp__sub_8219A578);
namespace {
std::atomic<int64_t> g_flight_frame_ms{0};
}
REX_HOOK_RAW(sub_8219A578) {
  g_flight_frame_ms.store(SteadyMs(), std::memory_order_relaxed);
  __imp__sub_8219A578(ctx, base);
}
namespace {
bool InFlight() {
  const bool on = SteadyMs() - g_flight_frame_ms.load(std::memory_order_relaxed) < 500;
  static bool was = false;
  if (on != was) {
    was = on;
    REXLOG_INFO("[gracemeria] {}", on ? "mission (flight): frame_cap applies" : "out of a mission: menus held at 60 fps");
  }
  return on;
}

bool CutscenePlaying() {
  const bool movie = gracemeria::movie::Playing(1500);
  const bool scene = SteadyMs() - g_demo_frame_ms.load(std::memory_order_relaxed) < 500;
  const bool on = movie || scene;
  static bool was = false;
  if (on != was) {
    was = on;
    REXLOG_INFO("[gracemeria] cutscene ({}) {}: frame rate {}", movie ? "movie" : scene ? "in-engine" : "-",
                on ? "playing" : "ended", on ? "held at 30 fps" : "back to frame_cap");
  }
  return on;
}
}


std::atomic<int> g_renut_lsfg_hold_fps{0};

void renutFrameLimit() {
  g_drawn_frames.fetch_add(1, std::memory_order_relaxed);
  using clock = std::chrono::steady_clock;
  static const int configured = FrameCapSetting();
  const int live = g_frame_cap_live.load(std::memory_order_relaxed);
  int fps = live >= 0 ? live
            : (live == -2 || configured < 0) ? g_game_interval_fps.load(std::memory_order_relaxed)
                                             : configured;
  if (!InFlight())
    fps = 60;
  if (const int held = g_renut_lsfg_hold_fps.load(std::memory_order_relaxed); held > 0 && (fps <= 0 || fps > held))
    fps = held;
  if (CutscenePlaying())
    fps = 30;
  if (fps <= 0) {
    static const bool pacing = banjo::display_sync::FramePacingOn();
    if (pacing)
      banjo::display_sync::WaitForFrameStart();
    return;
  }
  static const bool drain = banjo::display_sync::QueueDrainOn();
  const bool hold = drain && banjo::display_sync::TakeHold();
  constexpr uint64_t kRefreshNs = 16'666'667ull;
  banjo::display_sync::Start();
  static clock::time_point next = clock::now();
  static uint64_t previous_release = 0;
  const clock::time_point wait_start = clock::now();
  clock::time_point now = wait_start;
  const auto frame = std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(1.0 / fps));
  const bool spin_hint = renut::limiter::SpinHintOn();
  const auto kTail = renut::limiter::Tail(spin_hint);
  const auto wait_until = [&](clock::time_point target) {
    for (;;) {
      now = clock::now();
      if (now >= target)
        break;
      if (target - now > kTail)
        std::this_thread::sleep_for(target - now - kTail);
      else
        renut::limiter::SpinPause(spin_hint);
    }
  };
  bool anchored = false;
  uint64_t release = banjo::display_sync::NextRelease(
      uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count()), previous_release,
      uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(frame).count()), &anchored);
  if (release && hold)
    release += kRefreshNs;
  if (release) {
    previous_release = release;
    next = clock::time_point(std::chrono::duration_cast<clock::duration>(std::chrono::nanoseconds(release)));
    wait_until(next);
    banjo::display_sync::NoteRelease(release, anchored);
  } else {
    previous_release = 0;
    next += frame;
    if (next <= now)
      next = now;
    else
      wait_until(next);
  }
  banjo::profiler::RecordLimiterWait(std::chrono::duration<double, std::milli>(clock::now() - wait_start).count());
}

REXCVAR_DEFINE_BOOL(banjo_d3d_api_clear, false, "Katamari/Not built", "banjo-nx's PM4 renderer: Clear markers (not in this port)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_d3d_api_resolve, false, "Katamari/Not built", "banjo-nx's PM4 renderer: Resolve markers (not in this port)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_d3d_native_draw_indexed, false, "Katamari/Not built", "banjo-nx's PM4 renderer: native DrawIndexed (not in this port)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_d3d_native_draw_vertices, false, "Katamari/Not built", "banjo-nx's PM4 renderer: native DrawVertices (not in this port)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

std::atomic<uint64_t> g_banjo_game_frames{0};


void RenutSaveConfig() {}
