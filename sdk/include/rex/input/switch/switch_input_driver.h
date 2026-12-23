/**
 * @file        rex/input/switch/switch_input_driver.h
 * @brief       Input driver for Nintendo Switch pads through libnx HID
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * Analog trigger additions: Copyright (C) 2026 Wivi2013, GNU General Public License
 * version 3 with required author credit. See ANALOG_TRIGGERS_LICENSE.md in the SDK root.
 */

#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include <rex/input/input_driver.h>
#include <rex/input/switch/switch_pairing_plan.h>

namespace rex::input::nx {

void RebuildButtonMaps();
void PreviewRumble(bool on);
bool SetGameMenuCombo(const std::string& text);

class SwitchInputDriver final : public InputDriver {
 public:
  static constexpr size_t kSlotCount = 5;
  static constexpr size_t kPlayerCount = 4;

  explicit SwitchInputDriver(rex::ui::Window* window, size_t window_z_order);
  ~SwitchInputDriver() override;

  X_STATUS Setup() override;

  void EnumerateDevices(std::vector<DeviceInfo>& out) override;
  void OnDevicesAssigned(const std::vector<DeviceInfo>& devices) override;
  X_RESULT GetDeviceState(DeviceId id, X_INPUT_STATE* out_state) override;
  X_RESULT GetDeviceCapabilities(DeviceId id, uint32_t flags,
                                 X_INPUT_CAPABILITIES* out_caps) override;
  X_RESULT SetDeviceVibration(DeviceId id, X_INPUT_VIBRATION* vibration) override;
  X_RESULT GetDeviceKeystroke(DeviceId id, uint32_t flags,
                              X_INPUT_KEYSTROKE* out_keystroke) override;

  void OnWindowAvailable(rex::ui::Window* window) override {
    window_ui_.store(window, std::memory_order_release);
  }

  void RequestControllerApplet(bool prefer_multiplayer = false, bool mutex_held = false);
  void PreviewRumble(bool on);

 private:
  struct Slot;

  Slot* FindSlot(DeviceId id);
  X_RESULT VibrateLocked(Slot& slot, uint16_t left, uint16_t right, bool from_game);
  void Poll(size_t index);
  ConsoleMode UpdateConsoleModeLocked();
  void DispatchMenuShortcuts(Slot& slot, uint64_t held);
  void ShowControllerApplet(bool prefer_multiplayer = false, bool mutex_held = false);

  std::mutex mutex_;
  std::array<std::unique_ptr<Slot>, kSlotCount> slots_;
  uint32_t connection_counter_ = 0;
  bool initialized_ = false;
  bool pairing_plan_ = false;
  bool latch_presses_ = false;
  bool analog_triggers_ = false;
  ConsoleMode console_mode_ = ConsoleMode::kHandheld;
  bool console_mode_known_ = false;
  bool had_connected_pad_ = false;
  int64_t setup_ns_ = 0;
  int64_t last_auto_applet_ns_ = 0;
  int64_t neutral_until_ns_ = 0;
  std::atomic<bool> applet_busy_{false};
  Slot* preview_slot_ = nullptr;
  std::atomic<rex::ui::Window*> window_ui_{nullptr};
};

}

extern "C" void rex_input_show_controller_applet();
