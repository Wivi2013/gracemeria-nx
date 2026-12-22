/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <string>
#include <vector>
#include <cstdlib>
#include <cstring>
#include <rex/input/input.h>
#include <rex/input/input_system.h>
#include <rex/kernel/xam/private.h>
#include <rex/logging.h>
#include <rex/hook.h>
#include <rex/types.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xtypes.h>

#include <atomic>
#include <chrono>

#include <rex/cvar.h>

REXCVAR_DEFINE_BOOL(input_diag_users, false, "Input",
                    "Diagnostic: every 10 s, XamInputGetState's calls by the user asked for (0-3, any) with how "
                    "many found a controller and how many had a button or trigger held");

#pragma GCC diagnostic ignored "-Wunused-parameter"

namespace rex {
namespace kernel {
namespace xam {
using namespace rex::system;

using rex::input::X_INPUT_CAPABILITIES;
using rex::input::X_INPUT_KEYSTROKE;
using rex::input::X_INPUT_STATE;
using rex::input::X_INPUT_VIBRATION;

constexpr uint32_t XINPUT_FLAG_GAMEPAD = 0x01;
constexpr uint32_t XINPUT_FLAG_ANY_USER = 1 << 30;

rex::input::InputSystem* input_system() {
  return static_cast<rex::input::InputSystem*>(REX_KERNEL_STATE()->emulator()->input_system());
}

void XamResetInactivity_entry() {
}

u32 XamEnableInactivityProcessing_entry(u32 unk, u32 enable) {
  return X_ERROR_SUCCESS;
}

u32 XamInputGetCapabilities_entry(u32 user_index, u32 flags, ppc_ptr_t<X_INPUT_CAPABILITIES> caps) {
  REXKRNL_TRACE("[XAM] XamInputGetCapabilities called: user={}, flags=0x{:X}", (uint32_t)user_index,
                (uint32_t)flags);
  if (!caps) {
    return X_ERROR_BAD_ARGUMENTS;
  }

  if ((flags & 0xFF) && (flags & XINPUT_FLAG_GAMEPAD) == 0) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  uint32_t actual_user_index = user_index;
  if ((actual_user_index & 0xFF) == 0xFF || (flags & XINPUT_FLAG_ANY_USER)) {
    actual_user_index = 0;
  }

  auto* is = input_system();
  return is->GetCapabilities(actual_user_index, flags, caps);
}

u32 XamInputGetCapabilitiesEx_entry(u32 unk, u32 user_index, u32 flags,
                                    ppc_ptr_t<X_INPUT_CAPABILITIES> caps) {
  if (!caps) {
    return X_ERROR_BAD_ARGUMENTS;
  }

  if ((flags & 0xFF) && (flags & XINPUT_FLAG_GAMEPAD) == 0) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  uint32_t actual_user_index = user_index;
  if ((actual_user_index & 0xFF) == 0xFF || (flags & XINPUT_FLAG_ANY_USER)) {
    actual_user_index = 0;
  }

  (void)unk;
  auto* is = input_system();
  return is->GetCapabilities(actual_user_index, flags, caps);
}

void SwitchKeyboardTestTick();
void SignInLateGuests();
void AutoSignInGuests();

REXCVAR_DEFINE_BOOL(xam_input_clear_disconnected, true, "Kernel",
                    "XamInputGetState clears the state of a controller that is not connected, as the console does "
                    "(a game that ignores the result reads zeros, not the previous poll's leftovers). false: the "
                    "state is left as it was (before 2026-11-19)");

REXCVAR_DEFINE_STRING(debug_watch_u32, "", "Kernel",
                      "Diagnostic: guest addresses (hex, comma separated) whose 32-bit big-endian words are logged "
                      "when they change, checked at XamInputGetState");
namespace {
void WatchWords() {
  static const std::vector<uint32_t> addresses = [] {
    std::vector<uint32_t> out;
    const std::string text = REXCVAR_GET(debug_watch_u32);
    size_t at = 0;
    while (at < text.size()) {
      size_t end = text.find_first_of(",; ", at);
      if (end == std::string::npos) end = text.size();
      const std::string item = text.substr(at, end - at);
      at = end + 1;
      if (!item.empty()) out.push_back(uint32_t(std::strtoul(item.c_str(), nullptr, 16)));
    }
    return out;
  }();
  if (addresses.empty()) return;
  static std::vector<uint32_t> last(addresses.size(), 0xDEADBEEFu);
  static std::atomic_flag busy = ATOMIC_FLAG_INIT;
  if (busy.test_and_set(std::memory_order_acquire)) return;
  for (size_t i = 0; i < addresses.size(); ++i) {
    const uint32_t v = rex::memory::load_and_swap<uint32_t>(REX_KERNEL_MEMORY()->TranslateVirtual(addresses[i]));
    if (v != last[i]) {
      REXKRNL_INFO("[watch] {:08X}: {:08X} -> {:08X}", addresses[i], last[i], v);
      last[i] = v;
    }
  }
  busy.clear(std::memory_order_release);
}
}

void (*g_after_input_state)(uint32_t user, void* state) = nullptr;

u32 XamInputGetState_entry(u32 user_index, u32 flags, ppc_ptr_t<X_INPUT_STATE> input_state) {
  SwitchKeyboardTestTick();
  SignInLateGuests();
  AutoSignInGuests();
  WatchWords();
  static int call_count = 0;
  if (++call_count <= 5) {
    REXKRNL_TRACE("[XAM] XamInputGetState called: user={}, flags=0x{:X}", (uint32_t)user_index,
                  (uint32_t)flags);
  }

  if ((flags & 0xFF) && (flags & XINPUT_FLAG_GAMEPAD) == 0) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  uint32_t actual_user_index = user_index;
  if ((actual_user_index & 0xFF) == 0xFF || (flags & XINPUT_FLAG_ANY_USER)) {
    actual_user_index = 0;
  }

  auto* is = input_system();
  if (!REXCVAR_GET(input_diag_users)) {
    const X_RESULT r = is->GetState(actual_user_index, input_state);
    if (r != X_ERROR_SUCCESS && input_state && REXCVAR_GET(xam_input_clear_disconnected)) {
      std::memset(input_state, 0, sizeof(X_INPUT_STATE));
    }
    if (r == X_ERROR_SUCCESS && input_state && g_after_input_state)
      g_after_input_state(actual_user_index, static_cast<X_INPUT_STATE*>(input_state));
    return r;
  }
  static std::atomic<uint32_t> counts[5][3];
  static std::atomic<int64_t> window_start{0};
  const uint32_t slot = ((user_index & 0xFF) == 0xFF || (flags & XINPUT_FLAG_ANY_USER)) ? 4 : (user_index & 3);
  const X_RESULT result = is->GetState(actual_user_index, input_state);
  if (result != X_ERROR_SUCCESS && input_state && REXCVAR_GET(xam_input_clear_disconnected)) {
    std::memset(input_state, 0, sizeof(X_INPUT_STATE));
  }
  counts[slot][0].fetch_add(1, std::memory_order_relaxed);
  if (result == X_ERROR_SUCCESS) {
    counts[slot][1].fetch_add(1, std::memory_order_relaxed);
    if (input_state && (uint16_t(input_state->gamepad.buttons) || uint8_t(input_state->gamepad.left_trigger) ||
                        uint8_t(input_state->gamepad.right_trigger)))
      counts[slot][2].fetch_add(1, std::memory_order_relaxed);
  }
  const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now().time_since_epoch()).count();
  int64_t start = window_start.load(std::memory_order_relaxed);
  if (start == 0) {
    window_start.compare_exchange_strong(start, now);
  } else if (now - start >= 10000 && window_start.compare_exchange_strong(start, now)) {
    std::string line;
    for (uint32_t u = 0; u < 5; ++u) {
      const uint32_t calls = counts[u][0].exchange(0), found = counts[u][1].exchange(0),
                     held = counts[u][2].exchange(0);
      if (calls)
        line += fmt::format("{}user {}: {} calls, {} connected, {} with input", line.empty() ? "" : "; ",
                            u == 4 ? std::string("any") : std::to_string(u), calls, found, held);
    }
    REXKRNL_INFO("[input] 10 s of XamInputGetState: {}", line.empty() ? std::string("no calls") : line);
  }
  return result;
}

u32 XamInputSetState_entry(u32 user_index, u32 unk, ppc_ptr_t<X_INPUT_VIBRATION> vibration) {
  if (!vibration) {
    return X_ERROR_BAD_ARGUMENTS;
  }

  uint32_t actual_user_index = user_index;
  if ((user_index & 0xFF) == 0xFF) {
    actual_user_index = 0;
  }

  (void)unk;
  auto* is = input_system();
  return is->SetState(actual_user_index, vibration);
}

REXCVAR_DEFINE_BOOL(input_keystroke_any_user, true, "Input",
                    "A key event asked of any controller comes from controllers 1 to 4 (the event says which). "
                    "false: only controller 1's, as before");

X_RESULT GetKeystrokeAnyUser(rex::input::InputSystem* is, uint32_t flags, X_INPUT_KEYSTROKE* keystroke) {
  if (REXCVAR_GET(input_diag_users)) {
    static std::atomic<int64_t> next{0};
    const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count();
    int64_t due = next.load(std::memory_order_relaxed);
    if (now >= due && next.compare_exchange_strong(due, now + 1000)) {
      REXKRNL_INFO("[input] key event asked of any controller (flags {:X})", flags);
    }
  }
  if (!REXCVAR_GET(input_keystroke_any_user)) return is->GetKeystroke(0, flags, keystroke);
  bool connected = false;
  for (uint32_t user = 0; user < 4; ++user) {
    const X_RESULT result = is->GetKeystroke(user, flags, keystroke);
    if (result == X_ERROR_SUCCESS) {
      keystroke->user_index = static_cast<uint8_t>(user);
      return result;
    }
    connected = connected || result != X_ERROR_DEVICE_NOT_CONNECTED;
  }
  return connected ? X_ERROR_EMPTY : X_ERROR_DEVICE_NOT_CONNECTED;
}

u32 XamInputGetKeystroke_entry(u32 user_index, u32 flags, ppc_ptr_t<X_INPUT_KEYSTROKE> keystroke) {

  if (!keystroke) {
    return X_ERROR_BAD_ARGUMENTS;
  }

  if ((flags & 0xFF) && (flags & XINPUT_FLAG_GAMEPAD) == 0) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  auto* is = input_system();
  if ((user_index & 0xFF) == 0xFF || (flags & XINPUT_FLAG_ANY_USER)) {
    return GetKeystrokeAnyUser(is, flags, keystroke);
  }
  return is->GetKeystroke(user_index, flags, keystroke);
}

u32 XamInputGetKeystrokeEx_entry(mapped_u32 user_index_ptr, u32 flags,
                                 ppc_ptr_t<X_INPUT_KEYSTROKE> keystroke) {
  if (!keystroke) {
    return X_ERROR_BAD_ARGUMENTS;
  }

  if ((flags & 0xFF) && (flags & XINPUT_FLAG_GAMEPAD) == 0) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  uint32_t user_index = *user_index_ptr;
  auto* is = input_system();
  auto result = ((user_index & 0xFF) == 0xFF || (flags & XINPUT_FLAG_ANY_USER))
                    ? GetKeystrokeAnyUser(is, flags, keystroke)
                    : is->GetKeystroke(user_index, flags, keystroke);
  if (XSUCCEEDED(result)) {
    *user_index_ptr = keystroke->user_index;
  }
  return result;
}

i32 XamUserGetDeviceContext_entry(u32 user_index, u32 unk, mapped_u32 out_ptr) {
  *out_ptr = 0;
  const i32 result = (!user_index || (user_index & 0xFF) == 0xFF) ? X_E_SUCCESS : X_E_DEVICE_NOT_CONNECTED;
  if (REXCVAR_GET(input_diag_users)) {
    static std::atomic<uint32_t> logged{0};
    if (logged.fetch_add(1, std::memory_order_relaxed) < 400)
      REXKRNL_INFO("[input] XamUserGetDeviceContext(user {}, {}) -> 0x{:08X}, context 0x{:08X}", uint32_t(user_index),
                   uint32_t(unk), uint32_t(result), uint32_t(*out_ptr));
  }
  return result;
}

}
}
}

REX_EXPORT(__imp__XamResetInactivity, rex::kernel::xam::XamResetInactivity_entry)
REX_EXPORT(__imp__XamEnableInactivityProcessing,
           rex::kernel::xam::XamEnableInactivityProcessing_entry)
REX_EXPORT(__imp__XamInputGetCapabilities, rex::kernel::xam::XamInputGetCapabilities_entry)
REX_EXPORT(__imp__XamInputGetCapabilitiesEx, rex::kernel::xam::XamInputGetCapabilitiesEx_entry)
REX_EXPORT(__imp__XamInputGetState, rex::kernel::xam::XamInputGetState_entry)
REX_EXPORT(__imp__XamInputSetState, rex::kernel::xam::XamInputSetState_entry)
REX_EXPORT(__imp__XamInputGetKeystroke, rex::kernel::xam::XamInputGetKeystroke_entry)
REX_EXPORT(__imp__XamInputGetKeystrokeEx, rex::kernel::xam::XamInputGetKeystrokeEx_entry)
REX_EXPORT(__imp__XamUserGetDeviceContext, rex::kernel::xam::XamUserGetDeviceContext_entry)

REX_EXPORT_STUB(__imp__XamInputControl);
REX_EXPORT_STUB(__imp__XamInputEnableAutobind);
REX_EXPORT_STUB(__imp__XamInputGetDeviceStats);
REX_EXPORT_STUB(__imp__XamInputGetFailedConnectionOrBind);
REX_EXPORT_STUB(__imp__XamInputGetKeyLocks);
REX_EXPORT_STUB(__imp__XamInputGetKeystrokeHud);
REX_EXPORT_STUB(__imp__XamInputGetKeystrokeHudEx);
REX_EXPORT_STUB(__imp__XamInputGetUserVibrationLevel);
REX_EXPORT_STUB(__imp__XamInputNonControllerGetRaw);
REX_EXPORT_STUB(__imp__XamInputNonControllerGetRawEx);
REX_EXPORT_STUB(__imp__XamInputNonControllerSetRaw);
REX_EXPORT_STUB(__imp__XamInputNonControllerSetRawEx);
REX_EXPORT_STUB(__imp__XamInputRawState);
REX_EXPORT_STUB(__imp__XamInputResetLayoutKeyboard);
REX_EXPORT_STUB(__imp__XamInputSendStayAliveRequest);
REX_EXPORT_STUB(__imp__XamInputSendXenonButtonPress);
REX_EXPORT_STUB(__imp__XamInputSetKeyLocks);
REX_EXPORT_STUB(__imp__XamInputSetKeyboardTranslationHud);
REX_EXPORT_STUB(__imp__XamInputSetLayoutKeyboard);
REX_EXPORT_STUB(__imp__XamInputSetMinMaxAuthDelay);
REX_EXPORT_STUB(__imp__XamInputSetTextMessengerIndicator);
REX_EXPORT_STUB(__imp__XamInputToggleKeyLocks);
