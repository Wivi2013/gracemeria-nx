/**
 * @file        input/switch/switch_input_driver.cpp
 * @brief       Input driver for Nintendo Switch pads through libnx HID
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * Analog trigger additions: Copyright (C) 2026 Wivi2013, GNU General Public License
 * version 3 with required author credit. See ANALOG_TRIGGERS_LICENSE.md in the SDK root.
 */

#include <rex/input/switch/switch_input_driver.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>
#include <string>
#include <tuple>
#include <atomic>
#include <condition_variable>
#include <mutex>

#include <rex/chrono/clock.h>
#include <rex/frame_latency.h>
#include <rex/input/right_stick_throttle_rule.h>
#include <rex/input/switch/analog_trigger.h>
#include <rex/input/switch/switch_pairing_plan.h>
#include <rex/input/switch/trigger_map_rule.h>
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ui/keybinds.h>
#include <rex/ui/ui_event.h>
#include <rex/ui/virtual_key.h>
#include <rex/input/rumble_shaper.h>

#include <switch.h>

#define MCTRIG_PUBLIC_ONLY
#include <mctrig.h>

REXCVAR_DEFINE_BOOL(input_analog_triggers, true, "Input",
                    "Read analog L2/R2 from Controller ToolBox (CTB) when it is installed. Restart to apply.");

REXCVAR_DEFINE_BOOL(input_xbox_layout, true, "Input",
                    "Face buttons by position, as on an Xbox 360 pad (the bottom button, B, acts as A). "
                    "false = by letter: the Switch's A acts as A");

#define REX_INPUT_MAP_CVARS(P, WHO)                                                                                 \
  REXCVAR_DEFINE_STRING(input_##P##_a, "", "Input", WHO ": Switch buttons for the Xbox A button (empty = default)"); \
  REXCVAR_DEFINE_STRING(input_##P##_b, "", "Input", WHO ": Switch buttons for the Xbox B button");                  \
  REXCVAR_DEFINE_STRING(input_##P##_x, "", "Input", WHO ": Switch buttons for the Xbox X button");                  \
  REXCVAR_DEFINE_STRING(input_##P##_y, "", "Input", WHO ": Switch buttons for the Xbox Y button");                  \
  REXCVAR_DEFINE_STRING(input_##P##_lb, "", "Input", WHO ": Switch buttons for the left bumper (default L)");       \
  REXCVAR_DEFINE_STRING(input_##P##_rb, "", "Input", WHO ": Switch buttons for the right bumper (default R)");      \
  REXCVAR_DEFINE_STRING(input_##P##_lt, "", "Input", WHO ": Switch buttons for the left trigger (default ZL)");     \
  REXCVAR_DEFINE_STRING(input_##P##_rt, "", "Input", WHO ": Switch buttons for the right trigger (default ZR)");    \
  REXCVAR_DEFINE_STRING(input_##P##_start, "", "Input", WHO ": Switch buttons for Start (default PLUS)");           \
  REXCVAR_DEFINE_STRING(input_##P##_back, "", "Input", WHO ": Switch buttons for Back (default MINUS)");            \
  REXCVAR_DEFINE_STRING(input_##P##_ls, "", "Input", WHO ": Switch buttons for the left stick click (LSTICK)");     \
  REXCVAR_DEFINE_STRING(input_##P##_rs, "", "Input", WHO ": Switch buttons for the right stick click (RSTICK)");    \
  REXCVAR_DEFINE_STRING(input_##P##_up, "", "Input", WHO ": Switch buttons for D-pad up (default UP)");             \
  REXCVAR_DEFINE_STRING(input_##P##_down, "", "Input", WHO ": Switch buttons for D-pad down (default DOWN)");       \
  REXCVAR_DEFINE_STRING(input_##P##_left, "", "Input", WHO ": Switch buttons for D-pad left (default LEFT)");       \
  REXCVAR_DEFINE_STRING(input_##P##_right, "", "Input", WHO ": Switch buttons for D-pad right (default RIGHT)")
REX_INPUT_MAP_CVARS(p1, "Player 1");
REX_INPUT_MAP_CVARS(p2, "Player 2");
REX_INPUT_MAP_CVARS(p3, "Player 3");
REX_INPUT_MAP_CVARS(p4, "Player 4");
#undef REX_INPUT_MAP_CVARS

REXCVAR_DEFINE_STRING(input_menu_combo, "A+B+X+Y+L+R", "Input",
                      "The Switch buttons that open the game menu, held together: two or more of A B X Y L R ZL ZR PLUS "
                      "MINUS LSTICK RSTICK UP DOWN LEFT RIGHT SL SR, joined by + (for example \"L+R+MINUS\"). A name "
                      "not known, or a single button, keeps A+B+X+Y+L+R. While two or more of its L, R, ZL and ZR are "
                      "held, its other buttons do not reach the game");
REXCVAR_DEFINE_BOOL(input_lr_dpad_menus, false, "Input",
                    "L+R with a D-pad direction opens the SDK's developer windows (debug overlay, settings, log, "
                    "achievements; development). false (the default): they do not open; the game menu's combo opens "
                    "the game menu")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(input_lr_zl_ab_lap, false, "Input",
                    "L+R+ZL starts the GPU A/B test lap (development). false (the default): L+R+ZL goes to the game "
                    "only")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(input_achievements_zl_zr_right, false, "Input",
                    "ZL+ZR+Right opens the achievements list (F7), once per press; the buttons still reach the game "
                    "(f3-nx: with input_lr_dpad_menus = false, the list keeps a combination)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(asura_input_menu_combo_whole_hidden, true, "Input",
                    "While every button of input_menu_combo is held, none of them reach the game (asura-nx). false: "
                    "only the shoulder rule (two or more of L, R, ZL, ZR held first), as before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(input_joycon_sideways, true, "Input",
                    "Single Joy-Cons are held sideways, one per player (face buttons, stick and SL/SR turned "
                    "accordingly)");
REXCVAR_DEFINE_BOOL(input_joycon_sideways_stick, true, "Input",
                    "With input_joycon_sideways: a single Joy-Con's stick turned a quarter for the sideways grip (left "
                    "Joy-Con: its top points left; right Joy-Con: its top points right); false = as the Joy-Con "
                    "reports it");
REXCVAR_DEFINE_BOOL(input_right_stick_throttle, false, "Input",
                    "The right stick pushed right is the right trigger (RT), as far as it is pushed: all the way is the "
                    "whole trigger, halfway half (a 6 % dead zone at the centre); the game then gets no right stick. ZR "
                    "still gives the whole trigger. Applied at once (the game menu's row)");
REXCVAR_DEFINE_INT32(input_stick_deadzone, 0, "Input",
                     "The Switch's controllers: an extra stick dead zone in percent of full tilt (0 = none, the "
                     "game's own only; 10 or 20 for drifting sticks). Radial, rescaled so full tilt stays full")
    .range(0, 50);
REXCVAR_DEFINE_INT32(input_switch_disconnect_grace_ms, 1000, "Input",
                     "A controller HID reports as not connected is kept, with its last state, for this long before "
                     "the game is told it is gone (a Bluetooth hiccup or a layout change clears in well under a "
                     "second); a controller that connects meanwhile (the handheld's Joy-Cons taken off, a new pad) ends "
                     "it at once. 0: reported at once, as before");
REXCVAR_DEFINE_BOOL(input_switch_player_numbers, true, "Input",
                    "The Switch's controllers are the players the Switch numbers them (the handheld and No1 player 1, "
                    "No2 player 2, ...: the number on the controller's lights, which the controller applet changes), "
                    "whenever they connected. false: by connection order (the first to connect is player 1), as before");
REXCVAR_DEFINE_BOOL(input_switch_handheld_last, false, "Input",
                    "Test runs: the handheld's controls do not claim player 1 (input_switch_player_numbers), so the "
                    "controller numbered No1 (a remote-control virtual one) is player 1. false: both are player 1, as "
                    "the Switch numbers them");
REXCVAR_DEFINE_BOOL(input_switch_pairing_plan, false, "Input",
                    "Controller pairing by console mode: docked or on a table the handheld pad is not a player and No1-No4 "
                    "are players 1-4; in handheld mode the handheld is player 1 and No1-No3 are 2-4. The controller applet "
                    "(L+R+ZR) is asked for one player alone in handheld mode and for the wireless slots left otherwise, "
                    "takes over the controllers already connected, and the pads are neutral until its buttons are let go. "
                    "With no controller connected after one was (or after leaving handheld mode) the applet opens by itself "
                    "(at most every 5 s). false: the base's own: the handheld pad always a player, an applet for 0-4 players, "
                    "no automatic applet. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(input_switch_latch_presses, false, "Input",
                    "A button pressed and let go between two of the game's reads (HID keeps the samples between them) is "
                    "reported held until the next frame, and a right-stick flick let go between them at its furthest, so a "
                    "quick tap or flick is never lost at 30 fps. false: only the state at each read, as before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_STRING(input_record, "", "Input",
                      "Record pad 1 to this file (e.g. sdmc:/switch/banjo-nx/route.tsv) between two MINUS presses");
REXCVAR_DEFINE_STRING(input_play, "", "Input",
                      "Play this recorded file (input_record) back as pad 1, starting at the next MINUS press");

void (*rex_switch_capture_combo)() = nullptr;

REXCVAR_DECLARE(bool, input_rumble_shaped);
REXCVAR_DECLARE(bool, input_rumble);
REXCVAR_DECLARE(int32_t, input_rumble_intensity);

namespace rex::ui {
bool DebugOverlayOpen();
}

namespace rex::input::nx {

namespace {

constexpr int16_t kThumbThreshold = 0x4E00;
constexpr uint8_t kTriggerThreshold = 0x1F;
constexpr uint32_t kRepeatDelayMs = 400;
constexpr uint32_t kRepeatRateMs = 100;

constexpr uint64_t kDeviceIdTag = 0x4E5800;

struct ButtonTable {
  std::array<uint64_t, 16> buttons{};
  uint64_t left_trigger = 0, right_trigger = 0;
};
std::array<std::array<ButtonTable, 2>, 4> g_tables;
std::mutex g_tables_mutex;

constexpr int BitIndex(uint16_t bit) { return std::countr_zero(bit); }

bool SwitchButtonByName(std::string name, uint64_t& out) {
  for (char& c : name) c = char(std::toupper(static_cast<unsigned char>(c)));
  static const std::pair<const char*, uint64_t> kNames[] = {
      {"A", HidNpadButton_A},          {"B", HidNpadButton_B},          {"X", HidNpadButton_X},
      {"Y", HidNpadButton_Y},          {"L", HidNpadButton_L},          {"R", HidNpadButton_R},
      {"ZL", HidNpadButton_ZL},        {"ZR", HidNpadButton_ZR},        {"PLUS", HidNpadButton_Plus},
      {"+", HidNpadButton_Plus},       {"MINUS", HidNpadButton_Minus},  {"-", HidNpadButton_Minus},
      {"LSTICK", HidNpadButton_StickL}, {"L3", HidNpadButton_StickL},  {"RSTICK", HidNpadButton_StickR},
      {"R3", HidNpadButton_StickR},    {"UP", HidNpadButton_Up},        {"DOWN", HidNpadButton_Down},
      {"LEFT", HidNpadButton_Left},    {"RIGHT", HidNpadButton_Right},  {"SL", HidNpadButton_AnySL},
      {"SR", HidNpadButton_AnySR},     {"NONE", 0},
  };
  for (const auto& [n, mask] : kNames)
    if (name == n) {
      out = mask;
      return true;
    }
  return false;
}

bool ParseButtonList(const char* cvar, const std::string& list, uint64_t& out) {
  uint64_t mask = 0;
  std::string token;
  auto flush = [&]() {
    if (token.empty()) return true;
    uint64_t m = 0;
    if (!SwitchButtonByName(token, m)) {
      REXLOG_WARN("{}: unknown Switch button \"{}\" (A B X Y L R ZL ZR PLUS MINUS LSTICK RSTICK UP DOWN LEFT RIGHT "
                  "SL SR NONE); the default is kept",
                  cvar, token);
      return false;
    }
    mask |= m;
    token.clear();
    return true;
  };
  for (char c : list) {
    if (c == ',' || c == ';' || c == '|' || c == ' ' || c == '\t') {
      if (!flush()) return false;
    } else {
      token += c;
    }
  }
  if (!flush()) return false;
  out = mask;
  return true;
}

void BuildButtonTables() {
  std::array<std::array<ButtonTable, 2>, 4> tables;
  for (auto& player : tables) {
    for (int layout = 0; layout < 2; ++layout) {
      ButtonTable& t = player[layout];
      t = {};
      const bool by_position = layout == 1;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_A)] = by_position ? HidNpadButton_B : HidNpadButton_A;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_B)] = by_position ? HidNpadButton_A : HidNpadButton_B;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_X)] = by_position ? HidNpadButton_Y : HidNpadButton_X;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_Y)] = by_position ? HidNpadButton_X : HidNpadButton_Y;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_DPAD_UP)] = HidNpadButton_Up;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_DPAD_DOWN)] = HidNpadButton_Down;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_DPAD_LEFT)] = HidNpadButton_Left;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_DPAD_RIGHT)] = HidNpadButton_Right;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_START)] = HidNpadButton_Plus;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_BACK)] = HidNpadButton_Minus;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_LEFT_SHOULDER)] = HidNpadButton_L;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_RIGHT_SHOULDER)] = HidNpadButton_R;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_LEFT_THUMB)] = HidNpadButton_StickL;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_RIGHT_THUMB)] = HidNpadButton_StickR;
      t.left_trigger = HidNpadButton_ZL;
      t.right_trigger = HidNpadButton_ZR;
    }
  }
  struct Override {
    const char* name;
    std::string value;
    int bit;
  };
#define REX_INPUT_OVERRIDES(P)                                                                      \
  {                                                                                                 \
    {"input_" #P "_a", REXCVAR_GET(input_##P##_a), BitIndex(X_INPUT_GAMEPAD_A)},                  \
    {"input_" #P "_b", REXCVAR_GET(input_##P##_b), BitIndex(X_INPUT_GAMEPAD_B)},                  \
    {"input_" #P "_x", REXCVAR_GET(input_##P##_x), BitIndex(X_INPUT_GAMEPAD_X)},                  \
    {"input_" #P "_y", REXCVAR_GET(input_##P##_y), BitIndex(X_INPUT_GAMEPAD_Y)},                  \
    {"input_" #P "_lb", REXCVAR_GET(input_##P##_lb), BitIndex(X_INPUT_GAMEPAD_LEFT_SHOULDER)},    \
    {"input_" #P "_rb", REXCVAR_GET(input_##P##_rb), BitIndex(X_INPUT_GAMEPAD_RIGHT_SHOULDER)},   \
    {"input_" #P "_lt", REXCVAR_GET(input_##P##_lt), -1},                                         \
    {"input_" #P "_rt", REXCVAR_GET(input_##P##_rt), -2},                                         \
    {"input_" #P "_start", REXCVAR_GET(input_##P##_start), BitIndex(X_INPUT_GAMEPAD_START)},      \
    {"input_" #P "_back", REXCVAR_GET(input_##P##_back), BitIndex(X_INPUT_GAMEPAD_BACK)},         \
    {"input_" #P "_ls", REXCVAR_GET(input_##P##_ls), BitIndex(X_INPUT_GAMEPAD_LEFT_THUMB)},       \
    {"input_" #P "_rs", REXCVAR_GET(input_##P##_rs), BitIndex(X_INPUT_GAMEPAD_RIGHT_THUMB)},      \
    {"input_" #P "_up", REXCVAR_GET(input_##P##_up), BitIndex(X_INPUT_GAMEPAD_DPAD_UP)},          \
    {"input_" #P "_down", REXCVAR_GET(input_##P##_down), BitIndex(X_INPUT_GAMEPAD_DPAD_DOWN)},    \
    {"input_" #P "_left", REXCVAR_GET(input_##P##_left), BitIndex(X_INPUT_GAMEPAD_DPAD_LEFT)},    \
    {"input_" #P "_right", REXCVAR_GET(input_##P##_right), BitIndex(X_INPUT_GAMEPAD_DPAD_RIGHT)}, \
  }
  const Override overrides[4][16] = {REX_INPUT_OVERRIDES(p1), REX_INPUT_OVERRIDES(p2), REX_INPUT_OVERRIDES(p3),
                                     REX_INPUT_OVERRIDES(p4)};
#undef REX_INPUT_OVERRIDES
  for (size_t player = 0; player < tables.size(); ++player) {
    for (const Override& o : overrides[player]) {
      if (o.value.empty()) continue;
      uint64_t mask = 0;
      if (!ParseButtonList(o.name, o.value, mask)) continue;
      for (ButtonTable& t : tables[player]) {
        if (o.bit == -1) t.left_trigger = mask;
        else if (o.bit == -2) t.right_trigger = mask;
        else t.buttons[o.bit] = mask;
      }
      REXLOG_INFO("{} = {}", o.name, o.value);
    }
  }
  std::lock_guard<std::mutex> lock(g_tables_mutex);
  g_tables = tables;
}

std::atomic<uint64_t> g_game_menu_combo{0};

uint64_t ParseMenuCombo(const std::string& text) {
  uint64_t mask = 0;
  std::string token;
  int count = 0;
  bool bad = false;
  auto flush = [&]() {
    if (token.empty()) return;
    uint64_t m = 0;
    if (!SwitchButtonByName(token, m) || m == 0) bad = true;
    mask |= m;
    ++count;
    token.clear();
  };
  for (char c : text) {
    if (c == '+' || c == ',' || c == ' ' || c == '\t')
      flush();
    else
      token += c;
  }
  flush();
  return bad || count < 2 || std::popcount(mask) < 2 ? 0 : mask;
}

uint64_t SidewaysLeftJoyCon(uint64_t p) {
  uint64_t v = 0;
  if (p & HidNpadButton_Down) v |= HidNpadButton_A;
  if (p & HidNpadButton_Left) v |= HidNpadButton_B;
  if (p & HidNpadButton_Right) v |= HidNpadButton_X;
  if (p & HidNpadButton_Up) v |= HidNpadButton_Y;
  if (p & HidNpadButton_LeftSL) v |= HidNpadButton_ZL | HidNpadButton_LeftSL;
  if (p & HidNpadButton_LeftSR) v |= HidNpadButton_ZR | HidNpadButton_LeftSR;
  if (p & HidNpadButton_Minus) v |= HidNpadButton_Plus;
  if (p & HidNpadButton_StickL) v |= HidNpadButton_StickL;
  return v;
}
uint64_t SidewaysRightJoyCon(uint64_t p) {
  uint64_t v = 0;
  if (p & HidNpadButton_X) v |= HidNpadButton_A;
  if (p & HidNpadButton_A) v |= HidNpadButton_B;
  if (p & HidNpadButton_Y) v |= HidNpadButton_X;
  if (p & HidNpadButton_B) v |= HidNpadButton_Y;
  if (p & HidNpadButton_RightSL) v |= HidNpadButton_ZL | HidNpadButton_RightSL;
  if (p & HidNpadButton_RightSR) v |= HidNpadButton_ZR | HidNpadButton_RightSR;
  if (p & HidNpadButton_Plus) v |= HidNpadButton_Plus;
  if (p & HidNpadButton_StickR) v |= HidNpadButton_StickL;
  return v;
}

constexpr std::array<rex::ui::VirtualKey, 34> kVkLookup = {
    rex::ui::VirtualKey::kXInputPadDpadUp,
    rex::ui::VirtualKey::kXInputPadDpadDown,
    rex::ui::VirtualKey::kXInputPadDpadLeft,
    rex::ui::VirtualKey::kXInputPadDpadRight,
    rex::ui::VirtualKey::kXInputPadStart,
    rex::ui::VirtualKey::kXInputPadBack,
    rex::ui::VirtualKey::kXInputPadLThumbPress,
    rex::ui::VirtualKey::kXInputPadRThumbPress,
    rex::ui::VirtualKey::kXInputPadLShoulder,
    rex::ui::VirtualKey::kXInputPadRShoulder,
    rex::ui::VirtualKey::kNone,
    rex::ui::VirtualKey::kNone,
    rex::ui::VirtualKey::kXInputPadA,
    rex::ui::VirtualKey::kXInputPadB,
    rex::ui::VirtualKey::kXInputPadX,
    rex::ui::VirtualKey::kXInputPadY,
    rex::ui::VirtualKey::kXInputPadLTrigger,
    rex::ui::VirtualKey::kXInputPadRTrigger,
    rex::ui::VirtualKey::kXInputPadLThumbUp,
    rex::ui::VirtualKey::kXInputPadLThumbDown,
    rex::ui::VirtualKey::kXInputPadLThumbRight,
    rex::ui::VirtualKey::kXInputPadLThumbLeft,
    rex::ui::VirtualKey::kXInputPadLThumbUpLeft,
    rex::ui::VirtualKey::kXInputPadLThumbUpRight,
    rex::ui::VirtualKey::kXInputPadLThumbDownRight,
    rex::ui::VirtualKey::kXInputPadLThumbDownLeft,
    rex::ui::VirtualKey::kXInputPadRThumbUp,
    rex::ui::VirtualKey::kXInputPadRThumbDown,
    rex::ui::VirtualKey::kXInputPadRThumbRight,
    rex::ui::VirtualKey::kXInputPadRThumbLeft,
    rex::ui::VirtualKey::kXInputPadRThumbUpLeft,
    rex::ui::VirtualKey::kXInputPadRThumbUpRight,
    rex::ui::VirtualKey::kXInputPadRThumbDownRight,
    rex::ui::VirtualKey::kXInputPadRThumbDownLeft,
};

enum class RepeatState {
  kIdle,
  kWaiting,
  kRepeating,
};

int16_t ClampStickAxis(s32 value) {
  return static_cast<int16_t>(std::clamp<s32>(value, INT16_MIN, INT16_MAX));
}

uint64_t AnalogToKeyfield(const X_INPUT_GAMEPAD& gamepad) {
  uint64_t f = 0;

  f |= static_cast<uint64_t>(gamepad.left_trigger > kTriggerThreshold) << 16;
  f |= static_cast<uint64_t>(gamepad.right_trigger > kTriggerThreshold) << 17;

  auto thumb_x = static_cast<int16_t>(gamepad.thumb_lx);
  auto thumb_y = static_cast<int16_t>(gamepad.thumb_ly);
  for (size_t i = 0; i <= 8; i = i + 8) {
    uint64_t u = thumb_y > kThumbThreshold;
    uint64_t d = thumb_y < ~kThumbThreshold;
    uint64_t r = thumb_x > kThumbThreshold;
    uint64_t l = thumb_x < ~kThumbThreshold;
    if (u && l) {
      u = l = 0;
      f |= uint64_t(1) << (22 + i);
    }
    if (u && r) {
      u = r = 0;
      f |= uint64_t(1) << (23 + i);
    }
    if (d && r) {
      d = r = 0;
      f |= uint64_t(1) << (24 + i);
    }
    if (d && l) {
      d = l = 0;
      f |= uint64_t(1) << (25 + i);
    }
    f |= u << (18 + i);
    f |= d << (19 + i);
    f |= r << (20 + i);
    f |= l << (21 + i);

    thumb_x = static_cast<int16_t>(gamepad.thumb_rx);
    thumb_y = static_cast<int16_t>(gamepad.thumb_ry);
  }
  return f;
}

}

namespace {
std::atomic<SwitchInputDriver*> g_rex_switch_input_driver{nullptr};
std::atomic<uint64_t> g_latched_taps{0}, g_latched_flicks{0};
}
extern "C" void rex_input_show_controller_applet() {
  if (SwitchInputDriver* driver = g_rex_switch_input_driver.load(std::memory_order_acquire))
    driver->RequestControllerApplet();
}

struct SwitchInputDriver::Slot {
  HidNpadIdType npad_id = HidNpadIdType_No1;
  PadState pad{};
  bool connected = false;
  DeviceId id = DeviceId::kInvalid;
  uint32_t ordinal = 0;
  int64_t disconnected_since_ns = 0;
  uint32_t disconnected_at_count = 0;

  uint64_t sampling = 0;
  uint64_t last_held = 0;
  uint64_t latched = 0;
  uint64_t latch_frame = 0;
  bool last_right_near = true;
  bool flick_latched = false;
  HidAnalogStickState flick{};
  bool wait_applet_release = false;

  X_INPUT_STATE state{};
  bool state_changed = false;
  bool is_active = true;

  uint64_t menu_shortcuts = 0;
  uint64_t trigger_seen = 0;
  AnalogTrigger left_trigger;
  AnalogTrigger right_trigger;

  uint64_t key_buttons = 0;
  RepeatState repeat_state = RepeatState::kIdle;
  uint8_t repeat_index = 0;
  uint32_t repeat_time = 0;

  HidNpadIdType vibration_npad_id = HidNpadIdType_No1;
  uint32_t vibration_style = 0;
  int vibration_count = 0;
  std::array<HidVibrationDeviceHandle, 2> vibration_handles{};
  bool vibration_sent = false;
  uint16_t vibration_left = 0;
  uint16_t vibration_right = 0;
  uint16_t game_left = 0;
  uint16_t game_right = 0;
};

REXCVAR_DEFINE_BOOL(input_switch_rumble_thread, true, "Input",
                    "blur-nx (the Renut audit's #6): rumble values go to the controller from a background thread, not "
                    "from the game thread that set them (an IPC request that blocks: 0.46 % of Blur's Game Master). "
                    "false: sent on the game thread, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {
class RumbleSender {
 public:
  static constexpr size_t kKeys = 9;
  static size_t KeyOf(HidNpadIdType id) { return id == HidNpadIdType_Handheld ? 8 : size_t(id) & 7; }

  bool Post(HidNpadIdType id, const HidVibrationDeviceHandle* handles, int count,
            const std::array<HidVibrationValue, 2>& values) {
    const size_t k = KeyOf(id);
    bool wake;
    {
      std::lock_guard<std::mutex> lock(m_);
      if (stopped_) return true;
      if (!started_) {
        started_ = true;
        Result rc = threadCreate(&thread_, &RumbleSender::Entry, this, nullptr, 0x8000, 0x3B, -2);
        if (R_SUCCEEDED(rc)) rc = threadStart(&thread_);
        if (R_FAILED(rc)) {
          failed_start_ = true;
          static uint32_t logged = 0;
          if (logged++ < 4)
            REXLOG_WARN("input: the rumble thread could not start (0x{:X}): rumble sent from the game thread",
                        unsigned(rc));
        } else {
          REXLOG_INFO("input: rumble thread started (input_switch_rumble_thread)");
        }
      }
      if (failed_start_) return false;
      Request& r = req_[k];
      std::copy(handles, handles + count, r.handles.begin());
      r.count = count;
      r.values = values;
      r.pending = true;
      wake = waiting_;
    }
    if (wake) cv_.notify_one();
    return true;
  }

  bool TakeFailed(HidNpadIdType id) { return failed_[KeyOf(id)].exchange(false, std::memory_order_relaxed); }

  void Stop() {
    std::unique_lock<std::mutex> lock(m_);
    stopped_ = true;
    for (Request& r : req_) r.pending = false;
    idle_cv_.wait(lock, [this] { return !sending_; });
  }

 private:
  struct Request {
    std::array<HidVibrationDeviceHandle, 2> handles{};
    int count = 0;
    std::array<HidVibrationValue, 2> values{};
    bool pending = false;
  };

  bool Started() const { return !failed_start_; }

  static void Entry(void* self) { static_cast<RumbleSender*>(self)->Main(); }

  void Main() {
    std::array<Request, kKeys> todo;
    for (;;) {
      size_t n = 0;
      {
        std::unique_lock<std::mutex> lock(m_);
        waiting_ = true;
        cv_.wait(lock, [this] {
          if (stopped_) return true;
          for (const Request& r : req_)
            if (r.pending) return true;
          return false;
        });
        waiting_ = false;
        if (stopped_) return;
        for (size_t k = 0; k < kKeys; ++k) {
          if (req_[k].pending) {
            todo[k] = req_[k];
            req_[k].pending = false;
            ++n;
          } else {
            todo[k].pending = false;
          }
        }
        sending_ = true;
      }
      for (size_t k = 0; k < kKeys; ++k) {
        if (!todo[k].pending) continue;
        if (R_FAILED(hidSendVibrationValues(todo[k].handles.data(), todo[k].values.data(), todo[k].count))) {
          failed_[k].store(true, std::memory_order_relaxed);
          static uint32_t failures = 0;
          if (failures++ < 4) REXLOG_WARN("input: rumble send failed on the rumble thread (pad key {})", k);
        }
      }
      {
        std::lock_guard<std::mutex> lock(m_);
        sending_ = false;
      }
      idle_cv_.notify_all();
      (void)n;
    }
  }

  std::mutex m_;
  std::condition_variable cv_, idle_cv_;
  std::array<Request, kKeys> req_{};
  std::array<std::atomic<bool>, kKeys> failed_{};
  bool started_ = false, waiting_ = false, sending_ = false, stopped_ = false;
  bool failed_start_ = false;
  Thread thread_{};
};

RumbleSender& Rumble() {
  static RumbleSender* sender = new RumbleSender;
  return *sender;
}

bool RumbleThreadOn() {
  static const bool on = REXCVAR_GET(input_switch_rumble_thread);
  return on;
}
}

namespace {
class ShapedRumble {
 public:
  static constexpr uint32_t kTickMs = 8;
  static constexpr uint32_t kIdleWaitMs = 250;
  static constexpr size_t kKeys = RumbleSender::kKeys;

  bool Set(HidNpadIdType id, uint32_t style, const HidVibrationDeviceHandle* handles, int count, uint16_t left,
           uint16_t right) {
    if (!handles || count < 1 || count > 2) return false;
    const size_t k = RumbleSender::KeyOf(id);
    {
      std::lock_guard<std::mutex> lock(m_);
      if (stop_.load(std::memory_order_relaxed)) return true;
      if (!started_) {
        if (!(left | right)) return true;
        started_ = true;
        StartLocked();
      }
      if (failed_start_) return false;
      Pad& p = pads_[k];
      if (p.count != count || p.style != style || p.npad != uint32_t(id) ||
          std::memcmp(handles, p.handles.data(), size_t(count) * sizeof(HidVibrationDeviceHandle)) != 0) {
        std::copy(handles, handles + count, p.handles.begin());
        p.count = count;
        p.style = style;
        p.npad = uint32_t(id);
        ++p.generation;
      }
    }
    Pad& p = pads_[k];
    p.motors.store((uint32_t(left) << 16) | right, std::memory_order_relaxed);
    uint32_t peaks = p.peaks.load(std::memory_order_relaxed);
    uint32_t merged;
    do {
      merged = (std::max(peaks >> 16, uint32_t(left)) << 16) | std::max(peaks & 0xFFFFu, uint32_t(right));
    } while (merged != peaks && !p.peaks.compare_exchange_weak(peaks, merged, std::memory_order_relaxed));
    p.last_call_tick.store(armGetSystemTick(), std::memory_order_relaxed);
    if (left | right) {
      p.used.store(true, std::memory_order_release);
      std::atomic_thread_fence(std::memory_order_seq_cst);
      if (sleeping_.load(std::memory_order_relaxed)) {
        std::lock_guard<std::mutex> lock(wake_m_);
        wake_.notify_one();
      }
    }
    return true;
  }

  void Stop() {
    {
      std::lock_guard<std::mutex> lock(m_);
      stop_.store(true, std::memory_order_release);
    }
    {
      std::lock_guard<std::mutex> lock(wake_m_);
      wake_.notify_one();
    }
    if (thread_created_) {
      threadWaitForExit(&thread_);
      threadClose(&thread_);
      thread_created_ = false;
    }
  }

 private:
  struct Pad {
    std::atomic<uint32_t> motors{0};
    std::atomic<uint32_t> peaks{0};
    std::atomic<uint64_t> last_call_tick{0};
    std::atomic<bool> used{false};
    std::array<HidVibrationDeviceHandle, 2> handles{};
    int count = 0;
    uint32_t style = 0;
    uint32_t npad = 0;
    uint32_t generation = 0;
    rex::input::RumbleShaper shaper;
    rex::input::RumbleFrame sent;
    bool sent_valid = false;
    uint32_t seen_generation = 0;
  };

  void StartLocked() {
    const int core = -2;
    Result rc = threadCreate(&thread_, &ShapedRumble::Entry, this, nullptr, 0x8000, 0x3B, core);
    if (R_SUCCEEDED(rc)) {
      rc = threadStart(&thread_);
      if (R_SUCCEEDED(rc)) {
        thread_created_ = true;
      } else {
        threadClose(&thread_);
      }
    }
    if (R_FAILED(rc)) {
      failed_start_ = true;
      REXLOG_WARN("input: the shaped rumble thread could not start (0x{:X}): rumble sent unshaped", unsigned(rc));
    } else {
      const rex::input::RumbleTuning t = rex::input::RumbleTuningFromCvars();
      REXLOG_INFO(
          "input: shaped rumble thread started on core {} (input_rumble_shaped): strength {:.2f} floor {:.2f} cap "
          "{:.2f} gamma {:.2f} gate {:.2f} sustain {:.2f} kick {:.2f}/{:.0f} ms fade {:.0f} ms release {:.0f} ms",
          core, t.strength, t.floor, t.cap, t.gamma, t.gate, t.sustain, t.kick, t.kick_ms, t.fade_ms, t.release_ms);
    }
  }

  static void Entry(void* self) { static_cast<ShapedRumble*>(self)->Main(); }

  static HidVibrationValue ToHid(const rex::input::RumbleValue& v) {
    HidVibrationValue out{};
    out.amp_low = v.amp_low;
    out.freq_low = v.freq_low;
    out.amp_high = v.amp_high;
    out.freq_high = v.freq_high;
    return out;
  }

  static bool Send(const std::array<HidVibrationDeviceHandle, 2>& handles, int count,
                   const rex::input::RumbleFrame& frame) {
    std::array<HidVibrationValue, 2> values{};
    if (count == 2) {
      values[0] = ToHid(frame.hand[0]);
      values[1] = ToHid(frame.hand[1]);
    } else {
      values[0] = ToHid(frame.single);
    }
    return R_SUCCEEDED(hidSendVibrationValues(handles.data(), values.data(), count));
  }

  void Main() {
    const uint64_t tick_hz = armGetSystemTickFreq();
    uint64_t last_tick = armGetSystemTick();
    uint32_t failures = 0;
    while (!stop_.load(std::memory_order_acquire)) {
      const uint64_t now = armGetSystemTick();
      const float dt_ms = tick_hz ? float(double(now - last_tick) * 1000.0 / double(tick_hz)) : float(kTickMs);
      last_tick = now;
      const bool focused = appletGetFocusState() == AppletFocusState_InFocus;
      const rex::input::RumbleTuning tuning = rex::input::RumbleTuningFromCvars();
      const uint32_t hold_ms = rex::input::RumbleHoldMs();
      bool busy = false;
      for (size_t k = 0; k < kKeys; ++k) {
        Pad& p = pads_[k];
        if (!p.used.load(std::memory_order_acquire)) continue;
        std::array<HidVibrationDeviceHandle, 2> handles{};
        int count = 0;
        uint32_t generation = 0;
        {
          std::lock_guard<std::mutex> lock(m_);
          handles = p.handles;
          count = p.count;
          generation = p.generation;
        }
        const uint32_t motors = p.motors.load(std::memory_order_relaxed);
        const uint32_t peaks = p.peaks.exchange(0, std::memory_order_relaxed);
        const uint64_t last_call = p.last_call_tick.load(std::memory_order_relaxed);
        const bool stale = hold_ms && tick_hz && now > last_call && (now - last_call) * 1000 / tick_hz > hold_ms;
        if (!focused) {
          p.shaper.Reset();
        } else if (stale) {
          p.shaper.Step(0, 0, 0, 0, dt_ms, tuning);
        } else {
          p.shaper.Step(uint16_t(motors >> 16), uint16_t(motors), uint16_t(peaks >> 16), uint16_t(peaks), dt_ms,
                        tuning);
        }
        if (generation != p.seen_generation) {
          p.seen_generation = generation;
          p.sent_valid = false;
        }
        const rex::input::RumbleFrame frame = p.shaper.Output(tuning);
        if (count && (!p.sent_valid || frame != p.sent)) {
          if (Send(handles, count, frame)) {
            p.sent = frame;
            p.sent_valid = true;
          } else {
            p.sent_valid = false;
            if (failures++ < 4) REXLOG_WARN("input: shaped rumble send failed (pad key {})", k);
          }
        }
        if (!p.shaper.idle() || (motors && focused && !stale) || (count && !p.sent_valid)) busy = true;
      }
      if (busy) {
        svcSleepThread(int64_t(kTickMs) * 1000000);
      } else {
        std::unique_lock<std::mutex> lock(wake_m_);
        sleeping_.store(true, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        bool pending = stop_.load(std::memory_order_relaxed);
        for (const Pad& p : pads_) pending = pending || p.peaks.load(std::memory_order_relaxed) != 0;
        if (!pending) wake_.wait_for(lock, std::chrono::milliseconds(kIdleWaitMs));
        sleeping_.store(false, std::memory_order_release);
        last_tick = armGetSystemTick();
      }
    }
  }

  std::mutex m_;
  std::array<Pad, kKeys> pads_{};
  ::Thread thread_{};
  bool started_ = false, failed_start_ = false, thread_created_ = false;
  std::atomic<bool> stop_{false};
  std::atomic<bool> sleeping_{false};
  std::mutex wake_m_;
  std::condition_variable wake_;
};

ShapedRumble& Shaped() {
  static ShapedRumble* shaped = new ShapedRumble;
  return *shaped;
}

bool ShapedRumbleOn() {
  static const bool on = REXCVAR_GET(input_rumble_shaped);
  return on;
}
}

SwitchInputDriver::SwitchInputDriver(rex::ui::Window* window, size_t window_z_order)
    : InputDriver(window, window_z_order) {}

SwitchInputDriver::~SwitchInputDriver() {
  {
    SwitchInputDriver* self = this;
    g_rex_switch_input_driver.compare_exchange_strong(self, nullptr, std::memory_order_acq_rel);
  }
  if (!initialized_) {
    return;
  }
  if (ShapedRumbleOn())
    Shaped().Stop();
  if (RumbleThreadOn())
    Rumble().Stop();
  std::lock_guard<std::mutex> lock(mutex_);
  if (analog_triggers_) {
    mctrigExit();
    analog_triggers_ = false;
  }
  for (auto& slot : slots_) {
    if (slot && slot->vibration_count) {
      std::array<HidVibrationValue, 2> stop{};
      for (auto& value : stop) {
        value.freq_low = 160.0f;
        value.freq_high = 320.0f;
      }
      hidSendVibrationValues(slot->vibration_handles.data(), stop.data(), slot->vibration_count);
    }
  }
}

X_STATUS SwitchInputDriver::Setup() {
  Result rc = hidInitialize();
  if (R_FAILED(rc)) {
    REXLOG_ERROR("SwitchInputDriver: hidInitialize failed: 0x{:08X}", rc);
    return X_STATUS_UNSUCCESSFUL;
  }
  padConfigureInput(kPlayerCount, HidNpadStyleSet_NpadStandard);
  if (REXCVAR_GET(input_joycon_sideways)) {
    hidSetNpadJoyHoldType(HidNpadJoyHoldType_Horizontal);
  }

  static constexpr std::array<HidNpadIdType, kSlotCount> kNpadIds = {
      HidNpadIdType_Handheld, HidNpadIdType_No1, HidNpadIdType_No2, HidNpadIdType_No3, HidNpadIdType_No4};
  for (size_t i = 0; i < kSlotCount; ++i) {
    auto slot = std::make_unique<Slot>();
    slot->npad_id = kNpadIds[i];
    padInitialize(&slot->pad, kNpadIds[i]);
    slots_[i] = std::move(slot);
  }
  pairing_plan_ = REXCVAR_GET(input_switch_pairing_plan);
  latch_presses_ = REXCVAR_GET(input_switch_latch_presses);
  if (pairing_plan_) {
    for (size_t i = 0; i < kSlotCount; ++i) padUpdate(&slots_[i]->pad);
    setup_ns_ = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
                    .count();
    std::lock_guard<std::mutex> lock(mutex_);
    UpdateConsoleModeLocked();
  }
  g_rex_switch_input_driver.store(this, std::memory_order_release);
  BuildButtonTables();
  if (!SetGameMenuCombo(REXCVAR_GET(input_menu_combo))) {
    REXLOG_WARN("input_menu_combo = \"{}\": not two or more known buttons; A+B+X+Y+L+R",
                REXCVAR_GET(input_menu_combo));
    SetGameMenuCombo("A+B+X+Y+L+R");
  }
  hidPermitVibration(true);
  if (REXCVAR_GET(input_analog_triggers)) {
    analog_triggers_ = R_SUCCEEDED(mctrigInitialize());
    REXLOG_INFO("SwitchInputDriver: CTB analog triggers {}", analog_triggers_ ? "available" : "not available");
  }
  initialized_ = true;
  return X_STATUS_SUCCESS;
}

namespace {
struct RouteSample {
  uint32_t ms;
  uint64_t buttons;
  int32_t lx, ly, rx, ry;
};
struct RouteState {
  bool configured = false;
  std::string record_path, play_path;
  FILE* record = nullptr;
  bool recording = false, playing = false, minus_before = false;
  uint64_t start_tick = 0, last_flush_tick = 0;
  RouteSample last{};
  std::vector<RouteSample> samples;
  size_t next = 0;
  RouteSample current{};
};
RouteState route_;
uint32_t RouteMs(uint64_t start) { return uint32_t(armTicksToNs(armGetSystemTick() - start) / 1000000); }
}

static void RouteRecording(uint64_t& held, HidAnalogStickState& left, HidAnalogStickState& right) {
  RouteState& r = route_;
  if (!r.configured) {
    r.configured = true;
    r.record_path = REXCVAR_GET(input_record);
    r.play_path = REXCVAR_GET(input_play);
    if (!r.play_path.empty()) {
      if (FILE* f = std::fopen(r.play_path.c_str(), "r")) {
        RouteSample m{};
        unsigned long long buttons = 0;
        while (std::fscanf(f, "%u\t%llx\t%d %d %d %d", &m.ms, &buttons, &m.lx, &m.ly, &m.rx, &m.ry) == 6) {
          m.buttons = buttons;
          r.samples.push_back(m);
        }
        std::fclose(f);
      }
      REXLOG_INFO("input_play: {} samples from {}", r.samples.size(), r.play_path);
    }
  }
  if (r.record_path.empty() && r.play_path.empty()) {
    return;
  }
  const bool minus = (held & HidNpadButton_Minus) != 0;
  const bool minus_pressed = minus && !r.minus_before;
  r.minus_before = minus;
  held &= ~uint64_t(HidNpadButton_Minus);
  if (!r.record_path.empty()) {
    if (minus_pressed && !r.recording) {
      r.record = std::fopen(r.record_path.c_str(), "w");
      r.recording = r.record != nullptr;
      r.start_tick = r.last_flush_tick = armGetSystemTick();
      r.last = RouteSample{~0u, ~0ull, 0, 0, 0, 0};
      REXLOG_INFO("input_record: recording to {} ({})", r.record_path, r.recording ? "open" : "FAILED");
    } else if (minus_pressed && r.recording) {
      std::fclose(r.record);
      r.record = nullptr;
      r.recording = false;
      REXLOG_INFO("input_record: recording closed");
    }
    if (r.recording) {
      const RouteSample m{RouteMs(r.start_tick), held, left.x, left.y, right.x, right.y};
      if (m.buttons != r.last.buttons || m.lx != r.last.lx || m.ly != r.last.ly || m.rx != r.last.rx ||
          m.ry != r.last.ry) {
        std::fprintf(r.record, "%u\t%llx\t%d %d %d %d\n", m.ms, static_cast<unsigned long long>(m.buttons), m.lx,
                     m.ly, m.rx, m.ry);
        r.last = m;
      }
      if (armTicksToNs(armGetSystemTick() - r.last_flush_tick) > 1000000000ull) {
        std::fflush(r.record);
        r.last_flush_tick = armGetSystemTick();
      }
    }
  }
  if (!r.play_path.empty() && !r.samples.empty()) {
    if (minus_pressed && !r.playing) {
      r.playing = true;
      r.next = 0;
      r.current = RouteSample{};
      r.start_tick = armGetSystemTick();
      REXLOG_INFO("input_play: playback started");
    }
    if (r.playing) {
      const uint32_t now = RouteMs(r.start_tick);
      while (r.next < r.samples.size() && r.samples[r.next].ms <= now) {
        r.current = r.samples[r.next++];
      }
      if (r.next >= r.samples.size() && now > r.samples.back().ms + 500) {
        r.playing = false;
        r.current = RouteSample{};
        REXLOG_INFO("input_play: playback finished");
      }
      held = r.current.buttons;
      left.x = r.current.lx;
      left.y = r.current.ly;
      right.x = r.current.rx;
      right.y = r.current.ry;
    }
  }
}

void SwitchInputDriver::Poll(size_t index) {
  Slot& slot = *slots_[index];
  padUpdate(&slot.pad);

  const bool handheld_docked = pairing_plan_ && index == 0 && appletGetOperationMode() == AppletOperationMode_Console;
  const bool connected = !handheld_docked && padIsConnected(&slot.pad);
  if (!connected && slot.connected) {
    const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
    const int64_t grace_ms = handheld_docked ? 0 : REXCVAR_GET(input_switch_disconnect_grace_ms);
    if (slot.disconnected_since_ns == 0) {
      slot.disconnected_since_ns = now;
      slot.disconnected_at_count = connection_counter_;
    }
    const int64_t absent_ms = (now - slot.disconnected_since_ns) / 1000000;
    if (grace_ms > 0 && absent_ms < grace_ms && connection_counter_ == slot.disconnected_at_count) {
      return;
    }
    REXLOG_INFO("SwitchInputDriver: pad {} absent for {} ms: reported disconnected{}", index, absent_ms,
                connection_counter_ != slot.disconnected_at_count ? " (another pad connected)" : "");
    slot.disconnected_since_ns = 0;
  } else if (connected && slot.disconnected_since_ns != 0) {
    const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
    REXLOG_INFO("SwitchInputDriver: pad {} back after {} ms absent: kept connected", index,
                (now - slot.disconnected_since_ns) / 1000000);
    slot.disconnected_since_ns = 0;
  }
  if (connected != slot.connected) {
    slot.connected = connected;
    if (connected) {
      slot.id = DeviceId((uint64_t(++connection_counter_) << 32) | (kDeviceIdTag << 8) | index);
      slot.state = {};
      slot.state_changed = true;
      slot.key_buttons = 0;
      slot.sampling = slot.last_held = slot.latched = 0;
      slot.last_right_near = true, slot.flick_latched = false;
      slot.repeat_state = RepeatState::kIdle;
      slot.vibration_count = 0;
    } else {
      slot.id = DeviceId::kInvalid;
    }
  }
  if (!connected) {
    return;
  }

  uint64_t held = padGetButtons(&slot.pad);
  HidAnalogStickState left = padGetStickPos(&slot.pad, 0);
  HidAnalogStickState right = padGetStickPos(&slot.pad, 1);
  if (slot.wait_applet_release) {
    constexpr uint64_t kGateButtons = HidNpadButton_A | HidNpadButton_B | HidNpadButton_X | HidNpadButton_Y |
                                      HidNpadButton_Plus | HidNpadButton_Minus | HidNpadButton_ZL | HidNpadButton_ZR;
    const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
    if (now >= neutral_until_ns_ && (held & kGateButtons) == 0) {
      slot.wait_applet_release = false;
    } else {
      held &= ~kGateButtons;
      slot.last_held = held;
      slot.latched = 0;
    }
  }
  if (latch_presses_) {
    HidNpadCommonState samples[16];
    const uint32_t style = padGetStyleSet(&slot.pad);
    size_t n = 0;
    if (slot.npad_id == HidNpadIdType_Handheld)
      n = hidGetNpadStatesHandheld(slot.npad_id, samples, 16);
    else if (style & HidNpadStyleTag_NpadFullKey)
      n = hidGetNpadStatesFullKey(slot.npad_id, samples, 16);
    else if (style & HidNpadStyleTag_NpadJoyDual)
      n = hidGetNpadStatesJoyDual(slot.npad_id, samples, 16);
    else if (style & HidNpadStyleTag_NpadJoyLeft)
      n = hidGetNpadStatesJoyLeft(slot.npad_id, samples, 16);
    else if (style & HidNpadStyleTag_NpadJoyRight)
      n = hidGetNpadStatesJoyRight(slot.npad_id, samples, 16);
    if (n > 16) n = 16;
    auto reach = [](const HidAnalogStickState& st) { return int64_t(st.x) * st.x + int64_t(st.y) * st.y; };
    constexpr int64_t kFar = int64_t(22937) * 22937, kNear = int64_t(9830) * 9830;
    uint64_t seen = 0, newest = 0;
    HidAnalogStickState flick{};
    for (size_t i = 0; i < n; ++i) {
      newest = std::max(newest, samples[i].sampling_number);
      if (samples[i].sampling_number > slot.sampling) {
        seen |= samples[i].buttons;
        if (reach(samples[i].analog_stick_r) > reach(flick)) flick = samples[i].analog_stick_r;
      }
    }
    if (newest < slot.sampling) seen = 0, flick = {};
    if (n > 0) slot.sampling = newest;
    const uint64_t frame = rex::latency::SwapCount();
    if (frame != slot.latch_frame) slot.latched = 0, slot.flick_latched = false;
    if (const uint64_t tapped = seen & ~slot.last_held & ~held) {
      slot.latched |= tapped;
      slot.latch_frame = frame;
      g_latched_taps.fetch_add(uint64_t(std::popcount(tapped)), std::memory_order_relaxed);
    }
    if (reach(flick) >= kFar && slot.last_right_near && reach(right) <= kNear) {
      slot.flick = flick;
      slot.flick_latched = true;
      slot.latch_frame = frame;
      g_latched_flicks.fetch_add(1, std::memory_order_relaxed);
    }
    slot.last_held = held;
    slot.last_right_near = reach(right) <= kNear;
    {
      static uint64_t logged_taps = 0, logged_flicks = 0;
      static int64_t last_log = 0;
      const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now().time_since_epoch())
                                 .count();
      const uint64_t taps = g_latched_taps.load(std::memory_order_relaxed);
      const uint64_t flicks = g_latched_flicks.load(std::memory_order_relaxed);
      if ((taps != logged_taps || flicks != logged_flicks) && now_ms - last_log >= 10000) {
        REXLOG_INFO("SwitchInputDriver: {} presses and {} right-stick flicks made between two of the game's reads were "
                    "held for it (input_switch_latch_presses, since the start)",
                    taps, flicks);
        logged_taps = taps, logged_flicks = flicks, last_log = now_ms;
      }
    }
    held |= slot.latched;
    if (slot.flick_latched) right = slot.flick;
  }
  {
    static std::atomic<int> told{-1};
    const int want = REXCVAR_GET(input_joycon_sideways) ? 1 : 0;
    int was = told.load(std::memory_order_relaxed);
    if (was != want && told.compare_exchange_strong(was, want) && was != -1)
      hidSetNpadJoyHoldType(want ? HidNpadJoyHoldType_Horizontal : HidNpadJoyHoldType_Vertical);
  }
  if (index != 0 && REXCVAR_GET(input_joycon_sideways)) {
    const uint32_t style = padGetStyleSet(&slot.pad);
    const uint32_t whole = HidNpadStyleTag_NpadJoyDual | HidNpadStyleTag_NpadFullKey | HidNpadStyleTag_NpadHandheld;
    const bool turn = REXCVAR_GET(input_joycon_sideways_stick);
    if (!(style & whole) && (style & HidNpadStyleTag_NpadJoyLeft)) {
      held = SidewaysLeftJoyCon(held);
      if (turn) left = HidAnalogStickState{-left.y, left.x};
      right = HidAnalogStickState{};
    } else if (!(style & whole) && (style & HidNpadStyleTag_NpadJoyRight)) {
      held = SidewaysRightJoyCon(held);
      left = turn ? HidAnalogStickState{right.y, -right.x} : right;
      right = HidAnalogStickState{};
    }
  }
  if (index == 0 || (index == 1 && !slots_[0]->connected)) {
    RouteRecording(held, left, right);
  }
  DispatchMenuShortcuts(slot, held);
  const uint64_t held_before_combo = held;
  {
    constexpr uint64_t kHeldFirst = HidNpadButton_L | HidNpadButton_R | HidNpadButton_ZL | HidNpadButton_ZR;
    const uint64_t combo = g_game_menu_combo.load(std::memory_order_relaxed);
    static const bool whole_hidden = REXCVAR_GET(asura_input_menu_combo_whole_hidden);
    if (whole_hidden && combo != 0 && (held & combo) == combo)
      held &= ~combo;
    const uint64_t first = combo & kHeldFirst;
    if (std::popcount(first) >= 2 && (held & first) == first)
      held &= ~(combo & ~first);
  }
  X_INPUT_GAMEPAD gamepad{};
  ButtonTable table;
  {
    std::lock_guard<std::mutex> lock(g_tables_mutex);
    table = g_tables[slot.ordinal < g_tables.size() ? slot.ordinal : 0][REXCVAR_GET(input_xbox_layout) ? 1 : 0];
  }
  uint16_t buttons = 0;
  for (int i = 0; i < 16; ++i) {
    if (held & table.buttons[i]) {
      buttons |= uint16_t(1u << i);
    }
  }
  gamepad.buttons = buttons;
  {
    McTrigStateEx analog{};
    const bool has_analog = analog_triggers_ && slot.npad_id != HidNpadIdType_Handheld &&
                            R_SUCCEEDED(mctrigGetForNpadEx(slot.npad_id, &analog)) && analog.state.connected;
    const uint64_t now = armGetSystemTick();
    const uint64_t grace = armGetSystemTickFreq() / 20;
    // A quick tap held over for the game (input_switch_latch_presses) has no travel left: no wait for it.
    auto resolve = [&](AnalogTrigger& trigger, uint64_t button, uint16_t value, uint16_t raw) {
      return trigger.Resolve((held & button) != 0, has_analog, value, raw, now, (slot.latched & button) ? 0 : grace);
    };
    TriggerButtons b{};
    b.zl = HidNpadButton_ZL;
    b.zr = HidNpadButton_ZR;
    b.held = held;
    b.hidden = held_before_combo & ~held;
    if (slot.wait_applet_release) b.hidden |= b.zl | b.zr;
    b.left = resolve(slot.left_trigger, b.zl, analog.state.left, analog.raw_left);
    b.right = resolve(slot.right_trigger, b.zr, analog.state.right, analog.raw_right);
    gamepad.left_trigger = MapTrigger(table.left_trigger, b);
    gamepad.right_trigger = MapTrigger(table.right_trigger, b);
  }
  if (const int32_t dz = REXCVAR_GET(input_stick_deadzone); dz > 0) {
    auto apply = [dz](HidAnalogStickState& st) {
      const float len = std::sqrt(float(st.x) * float(st.x) + float(st.y) * float(st.y));
      const float inner = 32767.0f * float(dz) / 100.0f;
      if (len <= inner) {
        st = HidAnalogStickState{};
        return;
      }
      const float out = std::min(32767.0f, (len - inner) * 32767.0f / (32767.0f - inner));
      st.x = s32(float(st.x) * out / len);
      st.y = s32(float(st.y) * out / len);
    };
    apply(left);
    apply(right);
  }
  gamepad.thumb_lx = ClampStickAxis(left.x);
  gamepad.thumb_ly = ClampStickAxis(left.y);
  gamepad.thumb_rx = ClampStickAxis(right.x);
  gamepad.thumb_ry = ClampStickAxis(right.y);
  if (REXCVAR_GET(input_right_stick_throttle)) {
    gamepad.right_trigger = ::rex::input::ThrottleTrigger(gamepad.right_trigger, right.x);
    gamepad.thumb_rx = 0;
    gamepad.thumb_ry = 0;
  }
  constexpr uint64_t kMoveOverlay = HidNpadButton_L | HidNpadButton_R;
  if ((held & kMoveOverlay) == kMoveOverlay && rex::ui::DebugOverlayOpen()) {
    gamepad.buttons = static_cast<uint16_t>(
        buttons & ~(X_INPUT_GAMEPAD_LEFT_SHOULDER | X_INPUT_GAMEPAD_RIGHT_SHOULDER));
    gamepad.thumb_rx = static_cast<int16_t>(0);
    gamepad.thumb_ry = static_cast<int16_t>(0);
  }

  if (std::memcmp(&gamepad, &slot.state.gamepad, sizeof(gamepad)) != 0) {
    slot.state.gamepad = gamepad;
    slot.state_changed = true;
  }
}



extern "C" void RexSwitchPerfToggleAb(void);
void SwitchInputDriver::DispatchMenuShortcuts(Slot& slot, uint64_t held) {
  struct Shortcut {
    uint64_t button;
    rex::ui::VirtualKey keystroke;
  };
  constexpr uint64_t kModifier = HidNpadButton_L | HidNpadButton_R;
  static const Shortcut kShortcuts[] = {
      {HidNpadButton_Up, rex::ui::VirtualKey::kF3},
      {HidNpadButton_Right, rex::ui::VirtualKey::kF4},
      {HidNpadButton_Down, rex::ui::VirtualKey::kOem3},
      {HidNpadButton_Left, rex::ui::VirtualKey::kF7},
  };

  const uint64_t game_menu_combo = g_game_menu_combo.load(std::memory_order_relaxed);
  auto game_menus = [game_menu_combo](uint64_t buttons) {
    return game_menu_combo != 0 && (buttons & ~game_menu_combo) == 0;
  };

  const bool modifier = (held & kModifier) == kModifier;
  static const bool lr_dpad_menus = REXCVAR_GET(input_lr_dpad_menus);
  for (size_t i = 0; i < std::size(kShortcuts); ++i) {
    const uint64_t bit = uint64_t(1) << i;
    const bool now = lr_dpad_menus && modifier && (held & kShortcuts[i].button) != 0 &&
                     !game_menus(kModifier | kShortcuts[i].button);
    const bool before = (slot.menu_shortcuts & bit) != 0;
    if (now && !before) {
      const rex::ui::VirtualKey vk = kShortcuts[i].keystroke;
      auto press = [vk] {
        rex::ui::KeyEvent keystroke(nullptr, vk, 1, false, false, false, false, false);
        rex::ui::ProcessKeyEvent(keystroke);
      };
      rex::ui::Window* const window = window_ui_.load(std::memory_order_acquire);
      if (!window || !window->app_context().CallInUIThread(press)) {
        press();
      }
      REXLOG_INFO("menu shortcut: {}", rex::ui::VirtualKeyToString(vk));
    }
    slot.menu_shortcuts = now ? (slot.menu_shortcuts | bit) : (slot.menu_shortcuts & ~bit);
  }

  if (rex_switch_capture_combo) [[unlikely]] {
    const uint64_t kBitCapture = uint64_t(1) << 20;
    constexpr uint64_t kSticks = HidNpadButton_StickL | HidNpadButton_StickR;
    const bool now = (held & kSticks) == kSticks && !game_menus(kSticks);
    const bool before = (slot.menu_shortcuts & kBitCapture) != 0;
    if (now && !before) {
      rex_switch_capture_combo();
      REXLOG_INFO("menu shortcut: frame capture (L3 + R3)");
    }
    slot.menu_shortcuts = now ? (slot.menu_shortcuts | kBitCapture) : (slot.menu_shortcuts & ~kBitCapture);
  }

  static const bool achievements_combo = REXCVAR_GET(input_achievements_zl_zr_right);
  if (achievements_combo) {
    const uint64_t kBitAchievements = uint64_t(1) << 21;
    constexpr uint64_t kAchievements = HidNpadButton_ZL | HidNpadButton_ZR | HidNpadButton_Right;
    const bool now = (held & kAchievements) == kAchievements && !game_menus(kAchievements);
    const bool before = (slot.menu_shortcuts & kBitAchievements) != 0;
    if (now && !before) {
      auto press = [] {
        rex::ui::KeyEvent keystroke(nullptr, rex::ui::VirtualKey::kF7, 1, false, false, false, false, false);
        rex::ui::ProcessKeyEvent(keystroke);
      };
      rex::ui::Window* const window = window_ui_.load(std::memory_order_acquire);
      if (!window || !window->app_context().CallInUIThread(press)) {
        press();
      }
      REXLOG_INFO("menu shortcut: achievements (ZL+ZR+Right)");
    }
    slot.menu_shortcuts = now ? (slot.menu_shortcuts | kBitAchievements) : (slot.menu_shortcuts & ~kBitAchievements);
  }

  constexpr uint64_t kTriggers = HidNpadButton_ZL | HidNpadButton_ZR;
  const uint64_t triggers = held & kTriggers;
  if (modifier) slot.trigger_seen |= triggers;
  if (!triggers && slot.trigger_seen) {
    const uint64_t seen = slot.trigger_seen;
    slot.trigger_seen = 0;
    static const bool ab_lap = REXCVAR_GET(input_lr_zl_ab_lap);
    if (game_menus(kModifier | seen)) {
      REXLOG_INFO("menu shortcut: none (L+R and the triggers held are in input_menu_combo: the game menu's)");
    } else if (seen == HidNpadButton_ZL && !ab_lap) {
    } else if (seen == HidNpadButton_ZL) {
      RexSwitchPerfToggleAb();
      REXLOG_INFO("menu shortcut: GPU A/B tests");
    } else if (seen == HidNpadButton_ZR) {
      REXLOG_INFO("menu shortcut: controllers");
      if (pairing_plan_) {
        RequestControllerApplet(true, true);
      } else {
        auto show = [this] { ShowControllerApplet(); };
        rex::ui::Window* const window = window_ui_.load(std::memory_order_acquire);
        if (!window || !window->app_context().CallInUIThread(show)) {
          show();
        }
      }
    } else {
      REXLOG_INFO("menu shortcut: none (L+R+ZL+ZR goes to the game)");
    }
  }

  const uint64_t kBitGameMenu = uint64_t(1) << 10;
  const uint64_t kGameMenu = g_game_menu_combo.load(std::memory_order_relaxed);
  const bool game_menu_now = kGameMenu != 0 && (held & kGameMenu) == kGameMenu;
  const bool game_menu_before = (slot.menu_shortcuts & kBitGameMenu) != 0;
  static std::atomic<int64_t> game_menu_last_ms{INT64_MIN / 2};
  const int64_t game_menu_now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                       std::chrono::steady_clock::now().time_since_epoch())
                                       .count();
  int64_t game_menu_prev_ms = game_menu_last_ms.load(std::memory_order_relaxed);
  if (game_menu_now && !game_menu_before && game_menu_now_ms - game_menu_prev_ms >= 500 &&
      game_menu_last_ms.compare_exchange_strong(game_menu_prev_ms, game_menu_now_ms, std::memory_order_relaxed)) {
    auto press = [] {
      rex::ui::KeyEvent keystroke(nullptr, rex::ui::VirtualKey::kF8, 1, false, false, false, false, false);
      rex::ui::ProcessKeyEvent(keystroke);
    };
    rex::ui::Window* const window = window_ui_.load(std::memory_order_acquire);
    if (!window || !window->app_context().CallInUIThread(press)) {
      press();
    }
    REXLOG_INFO("menu shortcut: the game menu (input_menu_combo)");
  }
  slot.menu_shortcuts =
      game_menu_now ? (slot.menu_shortcuts | kBitGameMenu) : (slot.menu_shortcuts & ~kBitGameMenu);
}

ConsoleMode SwitchInputDriver::UpdateConsoleModeLocked() {
  const bool docked = appletGetOperationMode() == AppletOperationMode_Console;
  Slot& hh = *slots_[0];
  const bool hh_connected = padIsConnected(&hh.pad);
  const bool hh_style = (padGetStyleSet(&hh.pad) & HidNpadStyleTag_NpadHandheld) != 0;
  const ConsoleMode next = DetectConsoleMode(docked, hh_connected, hh_style);
  if (!console_mode_known_ || next != console_mode_) {
    if (console_mode_known_) {
      REXLOG_INFO("[controllers] mode: {} -> {}", ConsoleModeName(console_mode_), ConsoleModeName(next));
    } else {
      REXLOG_INFO("[controllers] mode: {}", ConsoleModeName(next));
    }
    console_mode_ = next;
    console_mode_known_ = true;
  }
  return next;
}

void SwitchInputDriver::RequestControllerApplet(bool prefer_multiplayer, bool mutex_held) {
  if (applet_busy_.exchange(true, std::memory_order_acq_rel)) {
    REXLOG_INFO("controller applet: duplicate request ignored (applet already running)");
    return;
  }
  auto show = [this, prefer_multiplayer] {
    if (g_rex_switch_input_driver.load(std::memory_order_acquire) != this) return;
    ShowControllerApplet(prefer_multiplayer, false);
  };
  rex::ui::Window* const window = window_ui_.load(std::memory_order_acquire);
  const bool queued = window && (mutex_held ? window->app_context().CallInUIThreadDeferred(show)
                                            : window->app_context().CallInUIThread(show));
  if (!queued) {
    ShowControllerApplet(prefer_multiplayer, mutex_held);
  }
}

void SwitchInputDriver::ShowControllerApplet(bool prefer_multiplayer, bool mutex_held) {
  HidLaControllerSupportArg arg;
  hidLaCreateControllerSupportArg(&arg);
  if (!pairing_plan_) {
    arg.hdr.player_count_min = 0;
    arg.hdr.player_count_max = static_cast<s8>(kPlayerCount);
    arg.hdr.enable_take_over_connection = 1;
    arg.hdr.enable_left_justify = 1;
    arg.hdr.enable_permit_joy_dual = 1;
    arg.hdr.enable_single_mode = 0;
    HidLaControllerSupportResultInfo info{};
    const Result rc = hidLaShowControllerSupport(&info, &arg);
    if (R_FAILED(rc)) {
      REXLOG_WARN("controller applet: failed (0x{:08X})", rc);
    } else {
      REXLOG_INFO("controller applet: {} player(s), selected npad {}", int(info.player_count), int(info.selected_id));
    }
    applet_busy_.store(false, std::memory_order_release);
    return;
  }
  ConsoleMode mode = ConsoleMode::kHandheld;
  int wireless = 0;
  {
    std::unique_lock<std::mutex> lock(mutex_, std::defer_lock);
    if (!mutex_held) lock.lock();
    for (size_t i = 0; i < kSlotCount; ++i) {
      padUpdate(&slots_[i]->pad);
    }
    mode = UpdateConsoleModeLocked();
    for (size_t i = 1; i < kSlotCount; ++i) {
      if (padIsConnected(&slots_[i]->pad)) {
        ++wireless;
      }
    }
  }
  const int human_count = (mode == ConsoleMode::kHandheld) ? (prefer_multiplayer ? std::max(2, 1 + wireless) : (1 + wireless))
                                                           : std::max(1, wireless);
  const PairingPlan plan = PlanControllerSupport(mode, static_cast<int>(kPlayerCount), human_count);
  arg.hdr.player_count_min = static_cast<s8>(plan.min_players);
  arg.hdr.player_count_max = static_cast<s8>(plan.max_players);
  arg.hdr.enable_take_over_connection = 1;
  arg.hdr.enable_left_justify = 1;
  arg.hdr.enable_permit_joy_dual = 1;
  arg.hdr.enable_single_mode = plan.single_mode ? 1 : 0;
  HidLaControllerSupportResultInfo info{};
  REXLOG_INFO("controller applet: opening (mode={} wireless={} humans={} min={} max={} single={})", ConsoleModeName(mode),
              wireless, human_count, plan.min_players, plan.max_players, plan.single_mode);
  const Result rc = hidLaShowControllerSupportForSystem(&info, &arg, false);
  if (R_FAILED(rc)) {
    REXLOG_WARN("controller applet: failed (0x{:08X})", rc);
  } else {
    REXLOG_INFO("controller applet: {} player(s), selected npad {}", int(info.player_count), int(info.selected_id));
  }
  {
    std::unique_lock<std::mutex> lock(mutex_, std::defer_lock);
    if (!mutex_held) lock.lock();
    const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
    last_auto_applet_ns_ = now;
    neutral_until_ns_ = now + 250000000LL;
    const bool docked = appletGetOperationMode() == AppletOperationMode_Console;
    for (size_t i = 0; i < kSlotCount; ++i) {
      Slot& slot = *slots_[i];
      padUpdate(&slot.pad);
      const bool conn = !(i == 0 && docked) && padIsConnected(&slot.pad);
      slot.disconnected_since_ns = 0;
      slot.latched = 0;
      slot.flick_latched = false;
      slot.last_right_near = true;
      slot.last_held = conn ? padGetButtons(&slot.pad) : 0;
      slot.wait_applet_release = true;
      slot.state.gamepad = {};
      slot.state_changed = true;
      if (conn != slot.connected) {
        slot.connected = conn;
        slot.id = conn ? DeviceId((uint64_t(++connection_counter_) << 32) | (kDeviceIdTag << 8) | i) : DeviceId::kInvalid;
        slot.key_buttons = 0;
        slot.repeat_state = RepeatState::kIdle;
        slot.vibration_count = 0;
      }
    }
    UpdateConsoleModeLocked();
  }
  applet_busy_.store(false, std::memory_order_release);
}

SwitchInputDriver::Slot* SwitchInputDriver::FindSlot(DeviceId id) {
  const size_t index = static_cast<uint64_t>(id) & 0xFF;
  if (id == DeviceId::kInvalid || index >= kSlotCount) {
    return nullptr;
  }
  Poll(index);
  Slot* slot = slots_[index].get();
  return slot->connected && slot->id == id ? slot : nullptr;
}

void SwitchInputDriver::EnumerateDevices(std::vector<DeviceInfo>& out) {
  if (!initialized_) {
    return;
  }
  bool auto_pair = false;
  std::unique_lock<std::mutex> lock(mutex_);
  ConsoleMode mode = ConsoleMode::kDocked;
  bool mode_to_wireless = false;
  if (pairing_plan_) {
    for (size_t i = 0; i < kSlotCount; ++i) Poll(i);
    const ConsoleMode prev_mode = console_mode_;
    const bool was_known = console_mode_known_;
    mode = UpdateConsoleModeLocked();
    mode_to_wireless = was_known && prev_mode == ConsoleMode::kHandheld && mode != ConsoleMode::kHandheld;
  }
  for (size_t i = 0; i < kSlotCount; ++i) {
    if (!pairing_plan_) Poll(i);
    const Slot& slot = *slots_[i];
    if (!slot.connected) {
      continue;
    }
    uint32_t player_num = i == 0 ? 0u : uint32_t(i - 1);
    if (pairing_plan_) {
      player_num = AssignPlayerNumber(mode, i);
      if (player_num == UINT32_MAX) {
        continue;
      }
    }
    DeviceInfo info;
    info.id = slot.id;
    const uint32_t style = padGetStyleSet(&slot.pad);
    if (i == 0) {
      info.name = "Nintendo Switch (handheld)";
    } else if (style & HidNpadStyleTag_NpadFullKey) {
      info.name = "Pro Controller";
    } else if (style & HidNpadStyleTag_NpadJoyDual) {
      info.name = "Joy-Con (L/R)";
    } else if (style & HidNpadStyleTag_NpadJoyLeft) {
      info.name = "Joy-Con (L)";
    } else if (style & HidNpadStyleTag_NpadJoyRight) {
      info.name = "Joy-Con (R)";
    } else {
      info.name = "Nintendo Switch controller";
    }
    info.guid = i == 0 ? std::string("switch-handheld") : "switch-npad-" + std::to_string(i);
    info.synthetic = false;
    if (REXCVAR_GET(input_switch_player_numbers) && !(i == 0 && REXCVAR_GET(input_switch_handheld_last)))
      info.player_number = player_num;
    out.push_back(std::move(info));
  }
  if (pairing_plan_) {
    if (!out.empty()) {
      had_connected_pad_ = true;
    } else if ((had_connected_pad_ || mode_to_wireless) && mode != ConsoleMode::kHandheld &&
               window_ui_.load(std::memory_order_acquire) && !applet_busy_.load(std::memory_order_acquire)) {
      const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                              std::chrono::steady_clock::now().time_since_epoch())
                              .count();
      if (now - setup_ns_ >= 3000000000LL && now - last_auto_applet_ns_ >= 5000000000LL) {
        last_auto_applet_ns_ = now;
        had_connected_pad_ = false;
        auto_pair = true;
        REXLOG_INFO("[controllers] {} in {} mode with no pads connected: opening controller applet",
                    mode_to_wireless ? "mode changed" : "all controllers disconnected", ConsoleModeName(mode));
      }
    }
  }
  lock.unlock();
  if (auto_pair) {
    RequestControllerApplet();
  }
}

void SwitchInputDriver::OnDevicesAssigned(const std::vector<DeviceInfo>& devices) {
  std::lock_guard<std::mutex> lock(mutex_);
  for (size_t i = 0; i < kSlotCount; ++i) {
    auto& slot = slots_[i];
    if (!slot) continue;
    uint32_t ordinal = 0;
    const DeviceInfo* assigned = nullptr;
    for (const DeviceInfo& device : devices)
      if (device.id == slot->id) ordinal = device.ordinal, assigned = &device;
    slot->ordinal = ordinal;
    if (assigned) {
      REXLOG_INFO("controller: {} ({}) is player {}", assigned->name,
                  i == 0 ? std::string("handheld") : "No" + std::to_string(i), ordinal + 1);
    }
  }
}

X_RESULT SwitchInputDriver::GetDeviceState(DeviceId id, X_INPUT_STATE* out_state) {
  std::lock_guard<std::mutex> lock(mutex_);
  Slot* slot = FindSlot(id);
  if (!slot) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  const bool is_active = this->is_active();
  if (is_active != slot->is_active || (is_active && slot->state_changed)) {
    slot->state.packet_number = uint32_t(slot->state.packet_number) + 1;
    slot->is_active = is_active;
    slot->state_changed = false;
  }
  std::memcpy(out_state, &slot->state, sizeof(*out_state));
  if (!is_active) {
    std::memset(&out_state->gamepad, 0, sizeof(out_state->gamepad));
  }
  return X_ERROR_SUCCESS;
}

X_RESULT SwitchInputDriver::GetDeviceCapabilities(DeviceId id, uint32_t flags,
                                                  X_INPUT_CAPABILITIES* out_caps) {
  (void)flags;
  if (!out_caps) {
    return X_ERROR_BAD_ARGUMENTS;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  Slot* slot = FindSlot(id);
  if (!slot) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  std::memset(out_caps, 0, sizeof(*out_caps));
  out_caps->type = 0x01;
  out_caps->sub_type = 0x01;
  const bool handheld = slot->npad_id == HidNpadIdType_Handheld;
  out_caps->flags = handheld ? 0 : X_INPUT_CAPS_WIRELESS;
  out_caps->gamepad.buttons = 0xF3FF;
  out_caps->gamepad.left_trigger = 0xFF;
  out_caps->gamepad.right_trigger = 0xFF;
  out_caps->gamepad.thumb_lx = static_cast<int16_t>(0xFFFFu);
  out_caps->gamepad.thumb_ly = static_cast<int16_t>(0xFFFFu);
  out_caps->gamepad.thumb_rx = static_cast<int16_t>(0xFFFFu);
  out_caps->gamepad.thumb_ry = static_cast<int16_t>(0xFFFFu);
  out_caps->vibration.left_motor_speed = 0xFFFFu;
  out_caps->vibration.right_motor_speed = 0xFFFFu;
  return X_ERROR_SUCCESS;
}

X_RESULT SwitchInputDriver::SetDeviceVibration(DeviceId id, X_INPUT_VIBRATION* vibration) {
  std::lock_guard<std::mutex> lock(mutex_);
  Slot* slot = FindSlot(id);
  if (!slot) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  slot->game_left = vibration ? uint16_t(vibration->left_motor_speed) : uint16_t(0);
  slot->game_right = vibration ? uint16_t(vibration->right_motor_speed) : uint16_t(0);
  if (preview_slot_ == slot)
    return X_ERROR_SUCCESS;
  return VibrateLocked(*slot, slot->game_left, slot->game_right, true);
}

void SwitchInputDriver::PreviewRumble(bool on) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_)
    return;
  if (!on) {
    if (Slot* slot = std::exchange(preview_slot_, nullptr))
      VibrateLocked(*slot, slot->game_left, slot->game_right, true);
    return;
  }
  if (!REXCVAR_GET(input_rumble))
    return;
  Slot* target = preview_slot_;
  for (size_t i = 0; !target && i < kSlotCount; ++i) {
    Poll(i);
    if (slots_[i] && slots_[i]->connected)
      target = slots_[i].get();
  }
  if (!target)
    return;
  const uint16_t v =
      uint16_t(65535u * uint32_t(std::clamp(int(REXCVAR_GET(input_rumble_intensity)), 0, 100)) / 100u);
  preview_slot_ = target;
  if (VibrateLocked(*target, v, v, false) != X_ERROR_SUCCESS)
    preview_slot_ = nullptr;
}

X_RESULT SwitchInputDriver::VibrateLocked(Slot& slot_ref, uint16_t left, uint16_t right, bool from_game) {
  Slot* slot = &slot_ref;

  HidNpadIdType npad_id = slot->npad_id;
  uint32_t style = 0;
  int count = 0;
  if (slot->npad_id == HidNpadIdType_Handheld) {
    style = HidNpadStyleTag_NpadHandheld;
    count = 2;
  } else {
    const uint32_t attached = hidGetNpadStyleSet(npad_id);
    if (attached & HidNpadStyleTag_NpadFullKey) {
      style = HidNpadStyleTag_NpadFullKey;
      count = 2;
    } else if (attached & HidNpadStyleTag_NpadJoyDual) {
      style = HidNpadStyleTag_NpadJoyDual;
      count = 2;
    } else if (attached & HidNpadStyleTag_NpadJoyLeft) {
      style = HidNpadStyleTag_NpadJoyLeft;
      count = 1;
    } else if (attached & HidNpadStyleTag_NpadJoyRight) {
      style = HidNpadStyleTag_NpadJoyRight;
      count = 1;
    } else {
      return X_ERROR_SUCCESS;
    }
  }

  if (!slot->vibration_count || slot->vibration_npad_id != npad_id ||
      slot->vibration_style != style) {
    Result rc = hidInitializeVibrationDevices(slot->vibration_handles.data(), count, npad_id,
                                              static_cast<HidNpadStyleTag>(style));
    if (R_FAILED(rc)) {
      slot->vibration_count = 0;
      static uint32_t init_failures = 0;
      if (init_failures++ < 4)
        REXLOG_WARN("input: rumble could not be set up on npad {} (style 0x{:X}): 0x{:X}", unsigned(npad_id), style,
                    unsigned(rc));
      return X_ERROR_FUNCTION_FAILED;
    }
    slot->vibration_npad_id = npad_id;
    slot->vibration_style = style;
    slot->vibration_count = count;
    slot->vibration_sent = false;
    REXLOG_INFO("input: rumble ready on npad {} ({}, {} motor{})", unsigned(npad_id),
                style == HidNpadStyleTag_NpadHandheld   ? "handheld"
                : style == HidNpadStyleTag_NpadFullKey  ? "Pro Controller"
                : style == HidNpadStyleTag_NpadJoyDual  ? "Joy-Con pair"
                : style == HidNpadStyleTag_NpadJoyLeft  ? "left Joy-Con"
                                                        : "right Joy-Con",
                count, count == 1 ? "" : "s");
  }

  if (ShapedRumbleOn()) {
    const bool active = is_active() || !from_game;
    if (Shaped().Set(npad_id, style, slot->vibration_handles.data(), slot->vibration_count,
                     active ? left : uint16_t(0), active ? right : uint16_t(0)))
      return X_ERROR_SUCCESS;
  }

  if (RumbleThreadOn() && Rumble().TakeFailed(npad_id))
    slot->vibration_sent = false;
  if (slot->vibration_sent && slot->vibration_left == left &&
      slot->vibration_right == right) {
    return X_ERROR_SUCCESS;
  }

  HidVibrationValue value{};
  value.amp_low = float(left) / 65535.0f;
  value.freq_low = 160.0f;
  value.amp_high = float(right) / 65535.0f;
  value.freq_high = 320.0f;
  std::array<HidVibrationValue, 2> values = {value, value};
  if (RumbleThreadOn() &&
      Rumble().Post(npad_id, slot->vibration_handles.data(), slot->vibration_count, values)) {
  } else if (const Result rc = hidSendVibrationValues(slot->vibration_handles.data(), values.data(), slot->vibration_count);
      R_FAILED(rc)) {
    slot->vibration_sent = false;
    static uint32_t send_failures = 0;
    if (send_failures++ < 4)
      REXLOG_WARN("input: rumble send failed on npad {}: 0x{:X}", unsigned(npad_id), unsigned(rc));
    return X_ERROR_FUNCTION_FAILED;
  }
  static bool first_rumble_logged = false;
  if (!first_rumble_logged && (left || right)) {
    first_rumble_logged = true;
    REXLOG_INFO("input: first rumble sent to npad {} (heavy motor {:.2f}, light {:.2f})", unsigned(npad_id),
                value.amp_low, value.amp_high);
  }
  slot->vibration_sent = true;
  slot->vibration_left = left;
  slot->vibration_right = right;
  return X_ERROR_SUCCESS;
}

X_RESULT SwitchInputDriver::GetDeviceKeystroke(DeviceId id, uint32_t flags,
                                               X_INPUT_KEYSTROKE* out_keystroke) {
  (void)flags;
  if (!out_keystroke) {
    return X_ERROR_BAD_ARGUMENTS;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  Slot* slot = FindSlot(id);
  if (!slot) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  const bool is_active = this->is_active();
  const uint64_t curr_butts =
      is_active ? (static_cast<uint64_t>(static_cast<uint16_t>(slot->state.gamepad.buttons)) |
                   AnalogToKeyfield(slot->state.gamepad))
                : uint64_t(0);

  const auto guest_now = static_cast<uint32_t>(rex::chrono::Clock::QueryGuestUptimeMillis());
  if (slot->repeat_state == RepeatState::kWaiting &&
      (slot->repeat_time + kRepeatDelayMs < guest_now)) {
    slot->repeat_state = RepeatState::kRepeating;
  }
  if (slot->repeat_state == RepeatState::kRepeating &&
      (slot->repeat_time + kRepeatRateMs < guest_now)) {
    slot->repeat_time = guest_now;
    rex::ui::VirtualKey vk = kVkLookup.at(slot->repeat_index);
    out_keystroke->virtual_key = uint16_t(vk);
    out_keystroke->unicode = 0;
    out_keystroke->user_index = 0;
    out_keystroke->hid_code = 0;
    out_keystroke->flags = X_INPUT_KEYSTROKE_KEYDOWN | X_INPUT_KEYSTROKE_REPEAT;
    return X_ERROR_SUCCESS;
  }

  const uint64_t butts_changed = curr_butts ^ slot->key_buttons;
  if (!butts_changed) {
    return X_ERROR_EMPTY;
  }

  for (auto [clear_pass, pass] = std::tuple{true, 0}; pass < 2; clear_pass = false, pass++) {
    for (uint8_t i = 0; i < uint8_t(std::size(kVkLookup)); i++) {
      const uint64_t fbutton = uint64_t(1) << i;
      if (!(butts_changed & fbutton)) {
        continue;
      }
      rex::ui::VirtualKey vk = kVkLookup.at(i);
      if (vk == rex::ui::VirtualKey::kNone) {
        continue;
      }

      out_keystroke->virtual_key = uint16_t(vk);
      out_keystroke->unicode = 0;
      out_keystroke->user_index = 0;
      out_keystroke->hid_code = 0;

      const bool is_pressed = curr_butts & fbutton;
      if (clear_pass && !is_pressed) {
        out_keystroke->flags = X_INPUT_KEYSTROKE_KEYUP;
        slot->key_buttons &= ~fbutton;
        slot->repeat_state = RepeatState::kIdle;
        return X_ERROR_SUCCESS;
      }
      if (!clear_pass && is_pressed) {
        out_keystroke->flags = X_INPUT_KEYSTROKE_KEYDOWN;
        slot->key_buttons |= fbutton;
        slot->repeat_state = RepeatState::kWaiting;
        slot->repeat_index = i;
        slot->repeat_time = guest_now;
        return X_ERROR_SUCCESS;
      }
    }
  }
  return X_ERROR_EMPTY;
}

void RebuildButtonMaps() { BuildButtonTables(); }
void PreviewRumble(bool on) {
  if (SwitchInputDriver* driver = g_rex_switch_input_driver.load(std::memory_order_acquire))
    driver->PreviewRumble(on);
}

bool SetGameMenuCombo(const std::string& text) {
  const uint64_t mask = ParseMenuCombo(text);
  if (mask == 0) return false;
  g_game_menu_combo.store(mask, std::memory_order_relaxed);
  REXLOG_INFO("game menu buttons: {}", text);
  return true;
}

}
