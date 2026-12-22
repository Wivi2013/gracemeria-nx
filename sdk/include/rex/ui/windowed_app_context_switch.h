/**
 * @file        rex/ui/windowed_app_context_switch.h
 * @brief       UI loop for Nintendo Switch on top of the libnx applet
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <memory>
#include <vector>

#include <rex/ui/windowed_app_context.h>

namespace rex::ui {

class WindowSwitch;

class SwitchWindowedAppContext final : public WindowedAppContext {
 public:
  SwitchWindowedAppContext();
  ~SwitchWindowedAppContext() override;

  bool Initialize();

  void NotifyUILoopOfPendingFunctions() override;
  void PlatformQuitFromUIThread() override;

  int RunMainMessageLoop();

  void WakeUILoop() { NotifyUILoopOfPendingFunctions(); }

  void RegisterWindow(WindowSwitch* window);
  void UnregisterWindow(WindowSwitch* window);

  void OnAppletHook(int hook_type);

 private:
  struct Impl;

  bool IsRegistered(const WindowSwitch* window) const;
  void ProcessQuitRequest();

  std::unique_ptr<Impl> impl_;
  std::vector<WindowSwitch*> windows_;
  bool display_changed_ = false;
  bool focus_changed_ = false;
  bool quit_requested_ = false;
};

}
