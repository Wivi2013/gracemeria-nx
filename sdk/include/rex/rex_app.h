/**
 * @file        rex/rex_app.h
 * @brief       ReXApp - base class for recompiled windowed applications
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <thread>

#include <rex/image_info.h>
#include <rex/runtime.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/immediate_drawer.h>
#include <rex/ui/overlay/debug_overlay.h>
#include <rex/ui/window.h>
#include <rex/ui/window_listener.h>
#include <rex/ui/windowed_app.h>

namespace rex {

class LogCaptureSink;

struct PathConfig {
  std::filesystem::path game_data_root;
  std::filesystem::path user_data_root;
  std::filesystem::path update_data_root;
  std::filesystem::path cache_root;
  std::filesystem::path metadata_root;
  std::filesystem::path config_path;
};

namespace ui {
class AchievementNotificationDialog;
class ConsoleDialog;
class SettingsDialog;
}

class ReXApp : public ui::WindowedApp, public ui::WindowListener, public ui::WindowInputListener {
 public:
  ~ReXApp() override;

 protected:
  ReXApp(ui::WindowedAppContext& ctx, std::string_view name, PPCImageInfo ppc_info,
         std::string_view usage = "");

  virtual void OnPostConfig() {}

  virtual void OnPreSetup(RuntimeConfig& config) {}

  virtual void OnLoadXexImage(std::string& xex_image) {}

  virtual std::string ValidateXexEntryPoint(uint32_t) const { return {}; }

  virtual void OnPostSetup() {}

  virtual void OnCreateDialogs(ui::ImGuiDrawer* drawer) { (void)drawer; }

  virtual void OnShutdown() {}

  virtual void OnConfigurePaths(PathConfig& paths) { (void)paths; }

  virtual std::optional<PathConfig> OnFinalizePaths(const PathConfig& defaults,
                                                    std::function<void(PathConfig)> resume) {
    (void)resume;
    return defaults;
  }

  virtual void OnConfigureFonts(ImFontAtlas* atlas) { (void)atlas; }

  virtual std::string_view BuiltInConfig() const { return {}; }

  virtual std::string_view DefaultConfigFile() const { return {}; }

  virtual void OnConfigureStyle(ImGuiStyle& imgui_style, ui::Style& ui_style) {
    (void)imgui_style;
    (void)ui_style;
  }

  virtual void OnPostInitLogging() {}

  virtual void OnPostLoadXexImage() {}

  virtual void OnPreLaunchModule() {}

  virtual void OnPostLaunchModule(system::XThread* thread) { (void)thread; }

  virtual void OnGuestThreadExit(system::XThread* thread) { (void)thread; }

  virtual std::unique_ptr<ui::ImmediateDrawer> OnCreateImmediateDrawer() { return nullptr; }

  virtual void OnWindowResized(uint32_t logical_width, uint32_t logical_height) {
    (void)logical_width;
    (void)logical_height;
  }

  virtual void OnWindowPixelSizeChanged(uint32_t pixel_width, uint32_t pixel_height) {
    (void)pixel_width;
    (void)pixel_height;
  }

  virtual bool OnWindowCloseRequested() { return true; }

  virtual void OnWindowFocusChanged(bool focused) { (void)focused; }

  virtual void OnDpiScaleChanged(float scale) { (void)scale; }

  virtual void OnWindowMinimized() {}
  virtual void OnWindowRestored() {}

  virtual std::unique_ptr<ui::ImGuiDialog> CreateAchievementsOverlay();

  virtual std::unique_ptr<ui::AchievementNotificationDialog> CreateAchievementNotificationDialog();

  virtual bool SetupEnvironment();

  virtual bool ConstructRuntime(const PathConfig& paths);

  virtual bool SetupPresentation();

  virtual void LaunchModule();

  Runtime* runtime() const { return runtime_.get(); }
  ui::Window* window() const { return window_.get(); }
  ui::ImGuiDrawer* imgui_drawer() const { return imgui_drawer_.get(); }
  ui::ImmediateDrawer* immediate_drawer() const { return immediate_drawer_.get(); }
  system::AchievementManager& achievements() const;

  const std::filesystem::path& config_path() const { return config_path_; }
  const std::filesystem::path& game_data_root() const { return game_data_root_; }
  const std::filesystem::path& user_data_root() const { return user_data_root_; }
  const std::filesystem::path& update_data_root() const { return update_data_root_; }
  const std::filesystem::path& cache_root() const { return cache_root_; }
  const std::filesystem::path& metadata_root() const { return metadata_root_; }

  void SetGuestFrameStats(ui::DebugOverlayDialog::FrameStatsProvider provider);

 private:
  std::function<void(PathConfig)> MakeResumeCallback();

  void SetupOverlays(ui::Presenter* presenter, ui::ImmediateDrawer* drawer);

  bool OnInitialize() override;
  void OnDestroy() override;

  void OnClosing(ui::UIEvent& e) override;
  bool OnCloseRequested(ui::UIEvent& e) override;
  void OnResize(ui::UISetupEvent& e) override;
  void OnDpiChanged(ui::UISetupEvent& e) override;
  void OnGotFocus(ui::UISetupEvent& e) override;
  void OnLostFocus(ui::UISetupEvent& e) override;
  void OnMinimized(ui::UIEvent& e) override;
  void OnRestored(ui::UIEvent& e) override;

  void OnKeyDown(ui::KeyEvent& e) override;

  PPCImageInfo ppc_info_;
  PathConfig resolved_defaults_;
  RuntimeConfig config_;
  std::filesystem::path game_data_root_;
  std::filesystem::path user_data_root_;
  std::filesystem::path update_data_root_;
  std::filesystem::path cache_root_;
  std::filesystem::path metadata_root_;
  std::unique_ptr<Runtime> runtime_;
  std::unique_ptr<ui::Window> window_;
  std::thread module_thread_;
  std::atomic<bool> shutting_down_{false};
  std::unique_ptr<ui::ImmediateDrawer> immediate_drawer_;
  std::unique_ptr<ui::ImGuiDrawer> imgui_drawer_;

  std::shared_ptr<LogCaptureSink> log_sink_;
  std::unique_ptr<ui::DebugOverlayDialog> debug_overlay_;
  std::unique_ptr<ui::ConsoleDialog> console_overlay_;
  std::unique_ptr<ui::SettingsDialog> settings_overlay_;
  std::unique_ptr<ui::ImGuiDialog> achievements_overlay_;
  std::shared_ptr<ui::AchievementNotificationDialog> achievement_notification_;
  uint64_t achievement_notification_listener_ = 0;
  ui::DebugOverlayDialog::FrameStatsProvider frame_stats_provider_;
  std::filesystem::path config_path_;
};

}
