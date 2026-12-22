/**
 * @file        ui/window_switch.cpp
 * @brief       Window for Nintendo Switch: the fullscreen default NWindow
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/ui/window_switch.h>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ui/surface_switch.h>
#include <rex/ui/switch_imgui_input.h>
#include <rex/ui/windowed_app_context_switch.h>

#include <switch.h>

#include "rex/ui/switch_saltynx.h"

REXCVAR_DECLARE(bool, input_xbox_layout);

namespace rex::ui {

bool ViNWindowSurface::GetSizeImpl(uint32_t& width_out, uint32_t& height_out) const {
  width_out = owner_.GetActualPhysicalWidth();
  height_out = owner_.GetActualPhysicalHeight();
  return width_out && height_out;
}

std::unique_ptr<Window> Window::Create(WindowedAppContext& app_context,
                                       const std::string_view title, uint32_t desired_logical_width,
                                       uint32_t desired_logical_height) {
  return std::make_unique<WindowSwitch>(app_context, title, desired_logical_width,
                                        desired_logical_height);
}

WindowSwitch::WindowSwitch(WindowedAppContext& app_context, const std::string_view title,
                           uint32_t desired_logical_width, uint32_t desired_logical_height)
    : Window(app_context, title, desired_logical_width, desired_logical_height) {}

WindowSwitch::~WindowSwitch() {
  EnterDestructor();
  if (nwindow_) {
    switch_app_context().UnregisterWindow(this);
    nwindow_ = nullptr;
  }
}

SwitchWindowedAppContext& WindowSwitch::switch_app_context() const {
  return static_cast<SwitchWindowedAppContext&>(app_context());
}

void WindowSwitch::QueryDisplayResolution(uint32_t& width_out, uint32_t& height_out) {
  const bool docked =
      rex::ui::switch_saltynx::BaseMode(appletGetOperationMode() == AppletOperationMode_Console);
  s32 width = 0;
  s32 height = 0;
  if (R_SUCCEEDED(appletGetDefaultDisplayResolution(&width, &height)) && width > 0 && height > 0 &&
      (width >= 1920) == docked) {
    width_out = uint32_t(width);
    height_out = uint32_t(height);
    return;
  }
  width_out = docked ? 1920 : 1280;
  height_out = docked ? 1080 : 720;
}

bool WindowSwitch::OpenImpl() {
  nwindow_ = nwindowGetDefault();
  if (!nwindow_ || !nwindowIsValid(nwindow_)) {
    REXLOG_ERROR("WindowSwitch: no default NWindow");
    nwindow_ = nullptr;
    return false;
  }
  switch_app_context().RegisterWindow(this);

  uint32_t width, height;
  QueryDisplayResolution(width, height);
  REXLOG_INFO("WindowSwitch: {} mode, display resolution {}x{}",
              rex::ui::switch_saltynx::BaseMode(appletGetOperationMode() == AppletOperationMode_Console) ? "docked" : "handheld",
              width, height);

  WindowDestructionReceiver destruction_receiver(this);
  OnActualSizeUpdate(width, height, destruction_receiver);
  if (destruction_receiver.IsWindowDestroyed()) {
    return true;
  }
  has_focus_ = appletGetFocusState() == AppletFocusState_InFocus;
  if (has_focus_) {
    OnFocusUpdate(true, destruction_receiver);
  }
  return true;
}

void WindowSwitch::RequestCloseImpl() {
  PerformClose();
}

void WindowSwitch::PerformClose() {
  WindowDestructionReceiver destruction_receiver(this);
  OnBeforeClose(destruction_receiver);
  if (destruction_receiver.IsWindowDestroyed()) {
    return;
  }
  if (nwindow_) {
    switch_app_context().UnregisterWindow(this);
    nwindow_ = nullptr;
  }
  OnAfterClose();
}

std::unique_ptr<Surface> WindowSwitch::CreateSurfaceImpl(Surface::TypeFlags allowed_types) {
  if (!nwindow_ || !(allowed_types & Surface::kTypeFlag_ViNWindow)) {
    return nullptr;
  }
  return std::make_unique<ViNWindowSurface>(nwindow_, *this);
}

void WindowSwitch::RequestPaintImpl() {
  if (paint_pending_.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  switch_app_context().WakeUILoop();
}

void WindowSwitch::HandlePendingPaint() {
  if (!paint_pending_.exchange(false, std::memory_order_acq_rel)) {
    return;
  }
  if (has_focus_) {
    OnPaint();
  }
}

void WindowSwitch::HandleDisplayModeChange() {
  uint32_t width, height;
  QueryDisplayResolution(width, height);
  if (width == GetActualPhysicalWidth() && height == GetActualPhysicalHeight()) {
    return;
  }
  REXLOG_INFO("WindowSwitch: display resolution {}x{} -> {}x{}", GetActualPhysicalWidth(),
              GetActualPhysicalHeight(), width, height);
  WindowDestructionReceiver destruction_receiver(this);
  OnActualSizeUpdate(width, height, destruction_receiver);
}

void WindowSwitch::HandleFocusChange(bool has_focus) {
  if (has_focus == has_focus_) {
    return;
  }
  has_focus_ = has_focus;
  WindowDestructionReceiver destruction_receiver(this);
  OnFocusUpdate(has_focus, destruction_receiver);
  if (has_focus && !destruction_receiver.IsWindowDestroyed()) {
    OnPaint(true);
  }
}

void WindowSwitch::HandleCloseRequest() {
  WindowDestructionReceiver destruction_receiver(this);
  if (SendCloseRequestToListeners(destruction_receiver) &&
      !destruction_receiver.IsWindowDestroyed()) {
    PerformClose();
  }
}

namespace nx {

static_assert(kButtonA == HidNpadButton_A && kButtonB == HidNpadButton_B &&
                  kButtonX == HidNpadButton_X && kButtonY == HidNpadButton_Y &&
                  kButtonStickL == HidNpadButton_StickL && kButtonStickR == HidNpadButton_StickR &&
                  kButtonL == HidNpadButton_L && kButtonR == HidNpadButton_R &&
                  kButtonZL == HidNpadButton_ZL && kButtonZR == HidNpadButton_ZR &&
                  kButtonPlus == HidNpadButton_Plus && kButtonMinus == HidNpadButton_Minus &&
                  kButtonLeft == HidNpadButton_Left && kButtonTop == HidNpadButton_Up &&
                  kButtonRight == HidNpadButton_Right && kButtonBottom == HidNpadButton_Down,
              "switch_imgui_input.h: the bits do not match libnx HidNpadButton");

void ReadUiEntry(UiEntry& output, float touch_to_logical_x, float touch_to_logical_y) {
  static bool prepared = false;
  static PadState gamepad{};
  if (!prepared) {
    hidInitialize();
    hidInitializeTouchScreen();
    padConfigureInput(4, HidNpadStyleSet_NpadStandard);
    padInitializeAny(&gamepad);
    prepared = true;
  }

  output = UiEntry{};
  output.per_position = REXCVAR_GET(input_xbox_layout);
  padUpdate(&gamepad);
  output.connected_gamepad = padIsConnected(&gamepad);
  if (output.connected_gamepad) {
    output.buttons = padGetButtons(&gamepad);
    const HidAnalogStickState left = padGetStickPos(&gamepad, 0);
    const HidAnalogStickState right = padGetStickPos(&gamepad, 1);
    output.stick_left_x = left.x;
    output.stick_left_y = left.y;
    output.stick_right_x = right.x;
    output.stick_right_y = right.y;
  }

  HidTouchScreenState touch{};
  if (hidGetTouchScreenStates(&touch, 1) != 0 && touch.count > 0) {
    output.touching = true;
    output.touch_x = float(touch.touches[0].x) * touch_to_logical_x;
    output.touch_y = float(touch.touches[0].y) * touch_to_logical_y;
  }
}

}

}
