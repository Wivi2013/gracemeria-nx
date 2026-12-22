/**
 * @file        rex/ui/switch_imgui_input.h
 * @brief       Switch gamepad and touch screen for the SDK's ImGui menus
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <cfloat>
#include <cstdint>

#include <imgui.h>

namespace rex::ui::nx {

inline constexpr uint64_t kButtonA = uint64_t(1) << 0;
inline constexpr uint64_t kButtonB = uint64_t(1) << 1;
inline constexpr uint64_t kButtonX = uint64_t(1) << 2;
inline constexpr uint64_t kButtonY = uint64_t(1) << 3;
inline constexpr uint64_t kButtonStickL = uint64_t(1) << 4;
inline constexpr uint64_t kButtonStickR = uint64_t(1) << 5;
inline constexpr uint64_t kButtonL = uint64_t(1) << 6;
inline constexpr uint64_t kButtonR = uint64_t(1) << 7;
inline constexpr uint64_t kButtonZL = uint64_t(1) << 8;
inline constexpr uint64_t kButtonZR = uint64_t(1) << 9;
inline constexpr uint64_t kButtonPlus = uint64_t(1) << 10;
inline constexpr uint64_t kButtonMinus = uint64_t(1) << 11;
inline constexpr uint64_t kButtonLeft = uint64_t(1) << 12;
inline constexpr uint64_t kButtonTop = uint64_t(1) << 13;
inline constexpr uint64_t kButtonRight = uint64_t(1) << 14;
inline constexpr uint64_t kButtonBottom = uint64_t(1) << 15;

struct UiEntry {
  bool connected_gamepad = false;
  uint64_t buttons = 0;
  int32_t stick_left_x = 0;
  int32_t stick_left_y = 0;
  int32_t stick_right_x = 0;
  int32_t stick_right_y = 0;
  bool touching = false;
  float touch_x = 0.0f;
  float touch_y = 0.0f;
  bool per_position = false;
};

struct StateUiEntry {
  bool touched = false;
  uint64_t of_shortcut = 0;
};

void ReadUiEntry(UiEntry& output, float touch_to_logical_x, float touch_to_logical_y);

inline void ConfigureNavigation(ImGuiIO& io) {
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
  io.ConfigNavSwapGamepadButtons = true;
}

namespace detail {

inline float Sense(int32_t value, bool positive) {
  constexpr float kMax = 32767.0f;
  constexpr float kDeadZone = 0.25f;
  float v = float(value) / kMax;
  if (!positive) {
    v = -v;
  }
  if (v <= kDeadZone) {
    return 0.0f;
  }
  v = (v - kDeadZone) / (1.0f - kDeadZone);
  return v > 1.0f ? 1.0f : v;
}

inline void Stick(ImGuiIO& io, ImGuiKey top, ImGuiKey bottom, ImGuiKey left,
                  ImGuiKey right, int32_t x, int32_t y) {
  const float a = Sense(y, true);
  const float b = Sense(y, false);
  const float i = Sense(x, false);
  const float d = Sense(x, true);
  io.AddKeyAnalogEvent(top, a > 0.0f, a);
  io.AddKeyAnalogEvent(bottom, b > 0.0f, b);
  io.AddKeyAnalogEvent(left, i > 0.0f, i);
  io.AddKeyAnalogEvent(right, d > 0.0f, d);
}

}

inline void TrackShortcuts(uint64_t read, StateUiEntry& state) {
  constexpr uint64_t kModifier = kButtonL | kButtonR;
  constexpr uint64_t kOfShortcut =
      kButtonTop | kButtonBottom | kButtonLeft | kButtonRight | kButtonZL;
  if ((read & kModifier) == kModifier) {
    state.of_shortcut |= read & kOfShortcut;
  }
  state.of_shortcut &= read;
}

inline void ApplyEntry(ImGuiIO& io, const UiEntry& e, StateUiEntry& state) {
  if (e.connected_gamepad) {
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
  } else {
    io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
  }
  io.ConfigNavSwapGamepadButtons = !e.per_position;

  const uint64_t read = e.connected_gamepad ? e.buttons : 0;
  TrackShortcuts(read, state);
  const uint64_t b = read & ~state.of_shortcut;

  struct Button {
    uint64_t bit;
    ImGuiKey keystroke;
  };
  static constexpr Button kButtons[] = {
      {kButtonB, ImGuiKey_GamepadFaceDown},         {kButtonA, ImGuiKey_GamepadFaceRight},
      {kButtonX, ImGuiKey_GamepadFaceUp},           {kButtonTop, ImGuiKey_GamepadDpadUp},
      {kButtonBottom, ImGuiKey_GamepadDpadDown},     {kButtonLeft, ImGuiKey_GamepadDpadLeft},
      {kButtonRight, ImGuiKey_GamepadDpadRight},  {kButtonL, ImGuiKey_GamepadL1},
      {kButtonR, ImGuiKey_GamepadR1},               {kButtonStickL, ImGuiKey_GamepadL3},
      {kButtonStickR, ImGuiKey_GamepadR3},          {kButtonPlus, ImGuiKey_GamepadStart},
      {kButtonMinus, ImGuiKey_GamepadBack},
  };
  for (const Button& button : kButtons) {
    io.AddKeyEvent(button.keystroke, (b & button.bit) != 0);
  }
  const bool zl = (b & kButtonZL) != 0;
  const bool zr = (b & kButtonZR) != 0;
  io.AddKeyAnalogEvent(ImGuiKey_GamepadL2, zl, zl ? 1.0f : 0.0f);
  io.AddKeyAnalogEvent(ImGuiKey_GamepadR2, zr, zr ? 1.0f : 0.0f);
  detail::Stick(io, ImGuiKey_GamepadLStickUp, ImGuiKey_GamepadLStickDown,
                 ImGuiKey_GamepadLStickLeft, ImGuiKey_GamepadLStickRight,
                 e.connected_gamepad ? e.stick_left_x : 0, e.connected_gamepad ? e.stick_left_y : 0);
  detail::Stick(io, ImGuiKey_GamepadRStickUp, ImGuiKey_GamepadRStickDown,
                 ImGuiKey_GamepadRStickLeft, ImGuiKey_GamepadRStickRight,
                 e.connected_gamepad ? e.stick_right_x : 0, e.connected_gamepad ? e.stick_right_y : 0);

  if (e.touching) {
    io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
    io.AddMousePosEvent(e.touch_x, e.touch_y);
    if (!state.touched) {
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    }
  } else if (state.touched) {
    io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
  }
  state.touched = e.touching;
}

inline bool GameReceivesGamepad(const ImGuiIO& io) {
  return !io.WantCaptureMouse && !io.NavActive;
}

}
