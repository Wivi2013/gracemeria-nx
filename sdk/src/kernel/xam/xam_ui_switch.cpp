/**
 * @file        kernel/xam/xam_ui_switch.cpp
 * @brief       The Switch's software keyboard applet for XamShowKeyboardUI
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * banjo-nx (2026-10-21): when the game opens the Xbox 360 keyboard (XShowKeyboardUI), the Switch's own keyboard
 * (the system's swkbd library applet, through libnx) is shown instead of the ImGui text box, which has no keys to
 * type with on the console. Kept apart from xam_ui.cpp so <switch.h> stays out of the XAM headers.
 */

#include <rex/platform.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include <rex/logging.h>
#include <rex/string.h>

#if REX_PLATFORM_SWITCH
#include <switch.h>

extern "C" __attribute__((weak)) void RexSwitchKeyboardPausePresentation(bool) {}
#endif

namespace rex::kernel::xam {

enum class SwitchKeyboardResult { kAccepted, kCancelled, kUnavailable };

#if REX_PLATFORM_SWITCH

namespace {

constexpr uint32_t kVkbdLatinPhone = 0x00000008;
constexpr uint32_t kVkbdLatinIpAddress = 0x00000010;
constexpr uint32_t kVkbdLatinNumeric = 0x00000020;
constexpr uint32_t kVkbdLatinPassword = 0x00000080;

constexpr uint32_t kLineDrawMax = 32;

constexpr auto kReleaseWait = std::chrono::milliseconds(1000);

void WaitForButtonsReleased() {
  PadState pad;
  padInitializeAny(&pad);
  const auto deadline = std::chrono::steady_clock::now() + kReleaseWait;
  while (std::chrono::steady_clock::now() < deadline) {
    padUpdate(&pad);
    if (padGetButtons(&pad) == 0) {
      return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
  }
}

}

SwitchKeyboardResult ShowSwitchKeyboard(const std::u16string& title, const std::u16string& description,
                                        const std::u16string& default_text, uint32_t flags, uint32_t max_chars,
                                        std::u16string& out_text) {
  SwkbdConfig kbd;
  Result rc = swkbdCreate(&kbd, 0);
  if (R_FAILED(rc)) {
    REXKRNL_WARN("Switch keyboard: swkbdCreate failed (0x{:08X})", rc);
    return SwitchKeyboardResult::kUnavailable;
  }
  swkbdConfigMakePresetDefault(&kbd);
  if (flags & (kVkbdLatinNumeric | kVkbdLatinPhone | kVkbdLatinIpAddress)) {
    swkbdConfigSetType(&kbd, SwkbdType_NumPad);
    if (flags & kVkbdLatinIpAddress) {
      swkbdConfigSetLeftOptionalSymbolKey(&kbd, ".");
    }
  }
  if (flags & kVkbdLatinPassword) {
    swkbdConfigSetPasswordFlag(&kbd, 1);
  }
  swkbdConfigSetReturnButtonFlag(&kbd, 0);
  swkbdConfigSetStringLenMax(&kbd, max_chars);

  const std::string title8 = rex::string::to_utf8(title);
  const std::string description8 = rex::string::to_utf8(description);
  const std::string default8 = rex::string::to_utf8(default_text);
  if (max_chars <= kLineDrawMax) {
    swkbdConfigSetTextDrawType(&kbd, SwkbdTextDrawType_Line);
    swkbdConfigSetHeaderText(&kbd, title8.c_str());
    swkbdConfigSetSubText(&kbd, description8.c_str());
  } else {
    swkbdConfigSetTextDrawType(&kbd, SwkbdTextDrawType_Box);
  }
  swkbdConfigSetGuideText(&kbd, (title8.empty() ? description8 : title8).c_str());
  swkbdConfigSetInitialText(&kbd, default8.c_str());

  std::vector<char> text(size_t(max_chars) * 4 + 1, '\0');
  RexSwitchKeyboardPausePresentation(true);
  REXKRNL_INFO("Switch keyboard: shown (flags {:08X}, at most {} characters)", flags, max_chars);
  rc = swkbdShow(&kbd, text.data(), text.size());
  swkbdClose(&kbd);
  RexSwitchKeyboardPausePresentation(false);
  WaitForButtonsReleased();
  if (R_FAILED(rc)) {
    if (rc == MAKERESULT(Module_Libnx, LibnxError_LibAppletBadExit)) {
      REXKRNL_INFO("Switch keyboard: cancelled");
      return SwitchKeyboardResult::kCancelled;
    }
    REXKRNL_WARN("Switch keyboard: swkbdShow failed (0x{:08X})", rc);
    return SwitchKeyboardResult::kUnavailable;
  }
  text.back() = '\0';
  out_text = rex::string::to_utf16(text.data());
  REXKRNL_INFO("Switch keyboard: accepted ({} characters)", out_text.size());
  return SwitchKeyboardResult::kAccepted;
}

#else

SwitchKeyboardResult ShowSwitchKeyboard(const std::u16string&, const std::u16string&, const std::u16string&,
                                        uint32_t, uint32_t, std::u16string&) {
  return SwitchKeyboardResult::kUnavailable;
}

#endif

}
