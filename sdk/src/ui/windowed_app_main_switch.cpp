/**
 * @file        ui/windowed_app_main_switch.cpp
 * @brief       Entry point for windowed applications on Nintendo Switch
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include <cstdio>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ui/windowed_app.h>
#include <rex/ui/windowed_app_context_switch.h>
#include <rex/ui/switch_sysclk.h>

extern "C" {
#include <switch/types.h>

extern "C" int RexSwitchInitSystemCore(void);
extern "C" unsigned RexSwitchProcessCoreMask(void);
extern "C" int RexSwitchSystemCoreMode(void);
extern "C" unsigned RexSwitchAppCoreMask(void);
extern "C" int RexSwitchEnsureForwarderNpdm(void);
extern u32 __nx_applet_exit_mode;

static char g_boot_mark_path[512];
static char g_boot_pending[4096];
static size_t g_boot_pending_len = 0;
static int g_boot_marks_state = 0;
static bool g_boot_mark_first = true;
static std::mutex g_boot_mark_mutex;
static void BootMarkWriteLocked(const char* stage) {
  if (!g_boot_mark_path[0])
    return;
  if (FILE* f = std::fopen(g_boot_mark_path, g_boot_mark_first ? "w" : "a")) {
    std::fprintf(f, "%s\n", stage);
    std::fclose(f);
  }
  g_boot_mark_first = false;
}
extern "C" void RexBootMark(const char* stage) {
  if (!stage)
    return;
  std::lock_guard<std::mutex> lock(g_boot_mark_mutex);
  if (g_boot_marks_state == 2)
    return;
  if (g_boot_marks_state == 1) {
    BootMarkWriteLocked(stage);
    return;
  }
  const size_t n = std::strlen(stage);
  if (g_boot_pending_len + n + 1 < sizeof(g_boot_pending)) {
    std::memcpy(g_boot_pending + g_boot_pending_len, stage, n);
    g_boot_pending_len += n;
    g_boot_pending[g_boot_pending_len++] = '\n';
  }
}
extern "C++" {
REXCVAR_DEFINE_BOOL(renut_boot_marks, false, "Threading",
                    "Port 682 (prototype-nx; Switch): the start's stages (and the first 40 file opens with their "
                    "status) as lines of boot.txt beside the NRO, written at once, so the last stage reached is on "
                    "the card when the process hangs before the log is up. Off: the card is not written")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
static void RexBootMarksDecide() {
  const bool on = REXCVAR_GET(renut_boot_marks);
  std::lock_guard<std::mutex> lock(g_boot_mark_mutex);
  g_boot_marks_state = on ? 1 : 2;
  if (on) {
    for (size_t at = 0; at < g_boot_pending_len;) {
      const char* nl = static_cast<const char*>(std::memchr(g_boot_pending + at, '\n', g_boot_pending_len - at));
      const size_t end = nl ? size_t(nl - g_boot_pending) : g_boot_pending_len;
      g_boot_pending[end] = '\0';
      BootMarkWriteLocked(g_boot_pending + at);
      at = end + 1;
    }
  }
  g_boot_pending_len = 0;
}
}
extern "C" void RexBootMarksDecideNow(void) { RexBootMarksDecide(); }
static void RexBootMarkInit(int argc, char* argv[]) {
  if (argc < 1 || !argv || !argv[0])
    return;
  std::string path = argv[0];
  const size_t slash = path.find_last_of('/');
  if (slash == std::string::npos)
    return;
  path = path.substr(0, slash + 1) + "boot.txt";
  std::snprintf(g_boot_mark_path, sizeof(g_boot_mark_path), "%s", path.c_str());
}
NX_NORETURN void __libnx_exit(int rc);
}

namespace {

[[noreturn]] void ExitProcess(int result) {
  REXLOG_INFO("Switch: exiting process ({})", result);
  rex::FlushLogging();
  RexSwitchClocksOnExit();
  std::fflush(nullptr);
  __nx_applet_exit_mode = 1;
  __libnx_exit(result);
}

}

int main(int argc, char* argv[]) {
  RexBootMarkInit(argc, argv);
  RexBootMark("main");
  auto remaining = rex::cvar::Init(argc, argv);
  rex::cvar::ApplyEnvironment();
  RexBootMark("cvars");
  rex::InitLoggingEarly();
  RexBootMark("logging early");
  {
    const int system_core = RexSwitchInitSystemCore();
    RexSwitchEnsureForwarderNpdm();
    REXLOG_INFO("Switch: process cores 0x{:X}; system core {} (banjo_system_core {}; game threads on 0x{:X})",
                RexSwitchProcessCoreMask(), system_core, RexSwitchSystemCoreMode(), RexSwitchAppCoreMask());
  }

  int result;
  {
    RexBootMark("system core");
    rex::ui::SwitchWindowedAppContext app_context;
    if (!app_context.Initialize()) {
      RexBootMark("app context failed");
      ExitProcess(EXIT_FAILURE);
    }
    RexBootMark("app context");

    std::unique_ptr<rex::ui::WindowedApp> app = rex::ui::GetWindowedAppCreator()(app_context);
    RexBootMark("app created");

    const auto& option_names = app->GetPositionalOptions();
    std::map<std::string, std::string> parsed;
    size_t count = std::min(remaining.size(), option_names.size());
    for (size_t i = 0; i < count; ++i) {
      parsed[option_names[i]] = remaining[i];
    }
    app->SetParsedArguments(std::move(parsed));

    RexBootMark("OnInitialize");
    const bool initialized = app->OnInitialize();
    RexBootMark(initialized ? "initialized: message loop" : "initialization failed");
    if (!initialized) {
      REXLOG_ERROR("Switch: app initialization failed");
    }
    result = initialized ? app_context.RunMainMessageLoop() : EXIT_FAILURE;

    app->InvokeOnDestroy();
  }
  ExitProcess(result);
}
