#include <chrono>
#include <cstdint>
#include <filesystem>
#include <system_error>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>

REXCVAR_DEFINE_INT32(banjo_renderdoc_game_s, 0, "Nuts&Bolts/Graphics",
                     "Diagnostic: this many seconds after the first game frame, ask RenderDoc to capture what the GPU "
                     "is given over the next 3 game frames into capturas/rdc (any renderer, emulated included; 0 = off)");

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <renderdoc_app.h>
#endif

namespace banjo::renderdoc {

#if defined(_WIN32)
static RENDERDOC_API_1_0_0* Api() {
  HMODULE module = GetModuleHandleA("renderdoc.dll");
  if (!module) return nullptr;
  auto get_api = reinterpret_cast<pRENDERDOC_GetAPI>(GetProcAddress(module, "RENDERDOC_GetAPI"));
  RENDERDOC_API_1_0_0* api = nullptr;
  if (!get_api || !get_api(eRENDERDOC_API_Version_1_0_0, reinterpret_cast<void**>(&api))) return nullptr;
  return api;
}
#endif

bool Start(const char* path_template) {
#if defined(_WIN32)
  RENDERDOC_API_1_0_0* api = Api();
  if (!api) return false;
  api->SetLogFilePathTemplate(path_template);
  api->StartFrameCapture(nullptr, nullptr);
  return true;
#else
  (void)path_template;
  return false;
#endif
}

bool End() {
#if defined(_WIN32)
  RENDERDOC_API_1_0_0* api = Api();
  return api && api->EndFrameCapture(nullptr, nullptr);
#else
  return false;
#endif
}

void GameFrame() {
#if defined(_WIN32)
  static const int32_t at = REXCVAR_GET(banjo_renderdoc_game_s);
  if (at <= 0) return;
  static const auto start = std::chrono::steady_clock::now();
  static int phase = 0;
  if (phase == 0) {
    if (std::chrono::steady_clock::now() - start < std::chrono::seconds(at)) return;
    const auto folder = rex::filesystem::GetExecutableFolder() / "capturas" / "rdc";
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    if (!Start((folder / "banjo").string().c_str())) {
      REXLOG_WARN("[renderdoc] game-frame capture requested but RenderDoc is not loaded");
      phase = 4;
      return;
    }
    REXLOG_INFO("[renderdoc] game-frame capture started");
    phase = 1;
  } else if (phase < 4 && ++phase == 4) {
    REXLOG_INFO("[renderdoc] game-frame capture ended: {}", End() ? "ok" : "FAILED");
  }
#endif
}

}
