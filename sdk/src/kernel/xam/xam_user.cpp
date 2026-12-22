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

#pragma GCC diagnostic ignored "-Wunused-parameter"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <utility>

#include <rex/cvar.h>
#include <rex/input/input.h>
#include <rex/input/input_system.h>
#include <rex/runtime.h>
#include <rex/kernel/xam/private.h>
#include <rex/logging.h>
#include <rex/math.h>
#include <rex/hook.h>
#include <rex/types.h>
#include <rex/string.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xam/gamer_picture.h>
#include <rex/system/xam/user_profile.h>
#include <rex/system/xenumerator.h>
#include <rex/system/xio.h>
#include <rex/system/xthread.h>
#include <rex/system/thread_state.h>
#include <rex/system/xtypes.h>

REXCVAR_DEFINE_UINT32(user_language, 1, "Kernel", "User's language ID");
REXCVAR_DEFINE_BOOL(banjo_xam_profile_all_types, false, "Kernel",
                    "XamUserWriteProfileSettings keeps the int, int64, date, double, float and string settings too "
                    "(off: only the binary ones, as before)");
REXCVAR_DEFINE_BOOL(xam_user_trace, false, "Kernel",
                    "Diagnostic: the game's questions about users 1-3 (sign-in state and info, XUID, name, privileges) "
                    "and the answers, logged when an answer changes; every XamShowSigninUI");
REXCVAR_DEFINE_BOOL(xam_signin_ui_opens, false, "Kernel",
                    "XamShowSigninUI sends XN_SYS_UI on before the sign-in change and XN_SYS_UI off, as the "
                    "console's sign-in screen opens and closes. false: only the change and the off (as before)");
REXCVAR_DEFINE_BOOL(xam_guest_signin, true, "Kernel",
                    "When the game opens the sign-in screen, every further connected controller (2 to 4) is signed "
                    "in as a guest of the profile, as choosing a guest on the console does. Off: only controller 1 "
                    "has a profile, and a game that wants one per local player takes no second player");
REXCVAR_DEFINE_BOOL(xam_guest_signin_on_connect, false, "Kernel",
                    "A further controller signs in as a guest as soon as it connects, with no sign-in screen, for a "
                    "game whose lobby only takes signed-in players and never opens the sign-in screen (Hexic 2, "
                    "ilomilo). Off (the default): only once the game opens the sign-in screen");
REXCVAR_DEFINE_BOOL(xam_own_gamer_picture, true, "Kernel",
                    "XamReadTileToTexture gives a signed-in player's own gamer picture (types 2 to 5 with tile 0) as a "
                    "blank picture. ilomilo's loader asked for it every frame when it was refused and leaked a 16 KB "
                    "texture each time (guest memory gone after two minutes with two players). Off: refused, as before");
REXCVAR_DEFINE_BOOL(pokersmash_profile_binary_limit, true, "Kernel",
                    "XamUserWriteProfileSettings leaves out (and logs) a binary or content setting larger than a "
                    "profile setting holds (XPROFILE_SETTING_MAX_SIZE, 1,000 bytes) instead of copying that many bytes "
                    "from guest memory. false: any size copied, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(xam_guest_profiles, false, "Kernel",
                    "Players 2 to 4 signed in by xam_guest_signin / xam_guest_signin_on_connect are local profiles of "
                    "their own (named Player 2 to Player 4, no guest flag), for a game that takes no guest as a "
                    "player (ilomilo's multiplayer). Off (the default): guests of the profile (Name(1), the console's "
                    "guest flag)");
REXCVAR_DEFINE_STRING(language, "System", "Kernel",
                      "The game's language: System (the console's own language), English, Japanese, German, French, "
                      "Spanish, Italian, Korean, Chinese (Traditional), Portuguese, Chinese (Simplified), Polish or "
                      "Russian; empty = user_language. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if REX_PLATFORM_SWITCH
extern "C" {
uint32_t setInitialize(void);
void setExit(void);
uint32_t setGetSystemLanguage(uint64_t* LanguageCode);
uint32_t setMakeLanguage(uint64_t LanguageCode, int* Language);
}
#endif

namespace rex::system {
uint32_t EffectiveLanguage() {
  static const uint32_t language = [] {
    static const std::pair<const char*, uint32_t> kNames[] = {
        {"English", 1},  {"Japanese", 2}, {"German", 3},  {"French", 4},
        {"Spanish", 5},  {"Italian", 6},  {"Korean", 7},  {"Chinese (Traditional)", 8},
        {"Portuguese", 9}, {"Chinese (Simplified)", 10}, {"Polish", 11}, {"Russian", 12},
    };
    const std::string& name = REXCVAR_GET(language);
    if (name.empty())
      return uint32_t(REXCVAR_GET(user_language));
    for (const auto& [n, id] : kNames)
      if (rex::string::compare_case(name.c_str(), n) == 0)
        return id;
    uint32_t id = 1;
#if REX_PLATFORM_SWITCH
    static const uint32_t kFromSwitch[] = {
        2,
        1,
        4,
        3,
        6,
        5,
        10,
        7,
        1,
        9,
        12,
        8,
        1,
        4,
        5,
        10,
        8,
        9,
    };
    if (setInitialize() == 0) {
      uint64_t code = 0;
      int lang = -1;
      if (setGetSystemLanguage(&code) == 0 && setMakeLanguage(code, &lang) == 0 && lang >= 0 &&
          lang < int(std::size(kFromSwitch)))
        id = kFromSwitch[lang];
      setExit();
    }
#endif
    REXLOG_INFO("language: {} (the key says \"{}\")", id, name);
    return id;
  }();
  return language;
}
}

namespace rex::system::xam {
namespace {
std::atomic<GamerPictureProvider> g_gamer_picture_provider{nullptr};
}
void SetGamerPictureProvider(GamerPictureProvider provider) {
  g_gamer_picture_provider.store(provider, std::memory_order_release);
}
GamerPictureProvider GetGamerPictureProvider() { return g_gamer_picture_provider.load(std::memory_order_acquire); }
}

namespace rex {
namespace kernel {
namespace xam {
using namespace rex::system;
using namespace rex::system::xam;

namespace {

std::atomic<uint32_t> g_guests{0};

bool IsGuest(uint32_t user_index) {
  return user_index >= 1 && user_index < 4 && ((g_guests.load(std::memory_order_relaxed) >> user_index) & 1);
}

uint64_t GuestXuid(uint32_t user_index) {
  return REX_KERNEL_STATE()->user_profile()->xuid() ^ (uint64_t(user_index) << 54);
}

std::string GuestName(uint32_t user_index) {
  if (REXCVAR_GET(xam_guest_profiles)) return "Player " + std::to_string(user_index + 1);
  std::string name = REX_KERNEL_STATE()->user_profile()->name();
  if (name.size() > 12) name.resize(12);
  return name + "(" + std::to_string(user_index) + ")";
}

void TraceUser(const char* what, uint32_t user_index, uint64_t answer, uint64_t detail = 0) {
  if (!REXCVAR_GET(xam_user_trace) || user_index == 0 || user_index > 4) return;
  static std::mutex mutex;
  static std::map<std::pair<std::string, uint32_t>, std::pair<uint64_t, int64_t>> last;
  std::lock_guard<std::mutex> lock(mutex);
  const auto key = std::make_pair(std::string(what), user_index);
  const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now().time_since_epoch()).count();
  const auto it = last.find(key);
  if (it != last.end() && it->second.first == (answer ^ (detail << 1)) && now - it->second.second < 1000) return;
  last[key] = {answer ^ (detail << 1), now};
  REXKRNL_INFO("[usertrace] {}(user {}) -> {:X} ({:X})", what, user_index, answer, detail);
}

uint32_t SignInGuests() {
  uint32_t guests = g_guests.load(std::memory_order_relaxed);
  if (REXCVAR_GET(xam_guest_signin)) {
    auto* input = static_cast<rex::input::InputSystem*>(REX_KERNEL_STATE()->emulator()->input_system());
    for (uint32_t user = 1; user < 4 && input; ++user) {
      rex::input::X_INPUT_STATE state;
      if (((guests >> user) & 1) || input->GetState(user, &state) != X_ERROR_SUCCESS) continue;
      guests |= 1u << user;
      REXKRNL_INFO("[XAM] controller {} signed in as guest {} of the profile", user + 1, GuestName(user));
    }
    g_guests.store(guests, std::memory_order_relaxed);
  }
  return 1u | guests;
}

std::atomic<bool> g_signin_screen_shown{false};

}

void SignInLateGuests() {
  if (!g_signin_screen_shown.load(std::memory_order_relaxed) || !REXCVAR_GET(xam_guest_signin)) return;
  static std::atomic<int64_t> next_ms{0};
  const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now().time_since_epoch()).count();
  int64_t next = next_ms.load(std::memory_order_relaxed);
  if (now < next || !next_ms.compare_exchange_strong(next, now + 500)) return;
  const uint32_t before = g_guests.load(std::memory_order_relaxed);
  const uint32_t mask = SignInGuests();
  if ((mask & ~1u) != before) {
    REXKRNL_INFO("[XAM] signed in after the sign-in screen: users {:04b}; the game told (XN_SYS_SIGNINCHANGED)", mask);
    REX_KERNEL_STATE()->BroadcastNotification(0x0000000A, mask);
  }
}

void AutoSignInGuests() {
  if (!REXCVAR_GET(xam_guest_signin_on_connect) || !REXCVAR_GET(xam_guest_signin)) return;
  static std::atomic<int64_t> next_ms{0};
  const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now().time_since_epoch()).count();
  int64_t due = next_ms.load(std::memory_order_relaxed);
  if (now_ms < due || !next_ms.compare_exchange_strong(due, now_ms + 500, std::memory_order_relaxed)) return;
  auto* input = static_cast<rex::input::InputSystem*>(REX_KERNEL_STATE()->emulator()->input_system());
  if (!input) return;
  const uint32_t guests = g_guests.load(std::memory_order_relaxed);
  bool any = false;
  for (uint32_t user = 1; user < 4; ++user) {
    any = any || (!((guests >> user) & 1) && input->IsUserConnected(user));
  }
  if (any) {
    const uint32_t mask = SignInGuests();
    REXKRNL_INFO("[XAM] signed in on connect: users {:04b}; the game told (XN_SYS_SIGNINCHANGED)", mask);
    REX_KERNEL_STATE()->BroadcastNotification(0x0000000A, mask);
  }
}

i32 XamUserGetXUID_entry(u32 user_index, u32 type_mask, mapped_u64 xuid_ptr) {
  assert_true(type_mask == 1 || type_mask == 2 || type_mask == 3 || type_mask == 4 ||
              type_mask == 7);
  if (!xuid_ptr) {
    return X_E_INVALIDARG;
  }
  uint32_t result = X_E_NO_SUCH_USER;
  uint64_t xuid = 0;
  if (user_index < 4) {
    if (user_index == 0) {
      const auto& user_profile = REX_KERNEL_STATE()->user_profile();
      auto type = user_profile->type() & type_mask;
      if (type & (2 | 4)) {
        xuid = user_profile->xuid();
        result = X_E_SUCCESS;
      } else if (type & 1) {
        xuid = user_profile->xuid();
        result = X_E_SUCCESS;
      }
    } else if (IsGuest(user_index)) {
      xuid = GuestXuid(user_index);
      result = X_E_SUCCESS;
    }
  } else {
    result = X_E_INVALIDARG;
  }
  *xuid_ptr = xuid;
  TraceUser("XamUserGetXUID", user_index, result, xuid);
  return result;
}

u32 XamUserGetSigninState_entry(u32 user_index) {
  uint32_t signin_state = 0;
  if (user_index < 4) {
    if (user_index == 0) {
      const auto& user_profile = REX_KERNEL_STATE()->user_profile();
      signin_state = user_profile->signin_state();
    } else {
      AutoSignInGuests();
      if (IsGuest(user_index)) {
        signin_state = 1;
      }
    }
  }
  if (REXCVAR_GET(xam_user_trace) && user_index < 4) {
    auto* ppc = rex::runtime::current_ppc_context();
    const uint32_t lr = uint32_t(ppc->lr);
    const uint32_t r1 = uint32_t(ppc->r1.u32);
    const uint32_t up = r1 ? rex::memory::load_and_swap<uint32_t>(REX_KERNEL_MEMORY()->TranslateVirtual(r1 + 88)) : 0;
    char what[64];
    std::snprintf(what, sizeof(what), "XamUserGetSigninState from %08X < %08X", lr, up);
    TraceUser(what, user_index == 0 ? 4 : user_index, signin_state);
  }
  TraceUser("XamUserGetSigninState", user_index, signin_state);
  return signin_state;
}

typedef struct {
  rex::be<uint64_t> xuid;
  rex::be<uint32_t> unk08;
  rex::be<uint32_t> signin_state;
  rex::be<uint32_t> unk10;
  rex::be<uint32_t> unk14;
  char name[16];
} X_USER_SIGNIN_INFO;
static_assert_size(X_USER_SIGNIN_INFO, 40);

i32 XamUserGetSigninInfo_entry(u32 user_index, u32 flags, ppc_ptr_t<X_USER_SIGNIN_INFO> info) {
  if (!info) {
    return X_E_INVALIDARG;
  }

  std::memset(info, 0, sizeof(X_USER_SIGNIN_INFO));
  if (user_index >= 1 && user_index < 4) AutoSignInGuests();
  if (IsGuest(user_index)) {
    info->xuid = GuestXuid(user_index);
    const bool profile = REXCVAR_GET(xam_guest_profiles);
    info->unk08 = profile ? 0 : 2;
    info->signin_state = 1;
    info->unk10 = profile ? 0 : static_cast<uint32_t>(user_index);
    info->unk14 = 0;
    rex::string::copy_truncating(info->name, GuestName(user_index), rex::countof(info->name));
    TraceUser("XamUserGetSigninInfo", user_index, X_E_SUCCESS, flags);
    return X_E_SUCCESS;
  }
  if (user_index) {
    TraceUser("XamUserGetSigninInfo", user_index, X_E_NO_SUCH_USER, flags);
    return X_E_NO_SUCH_USER;
  }

  const auto& user_profile = REX_KERNEL_STATE()->user_profile();
  info->xuid = user_profile->xuid();
  info->signin_state = user_profile->signin_state();
  rex::string::copy_truncating(info->name, user_profile->name(), rex::countof(info->name));
  return X_E_SUCCESS;
}

u32 XamUserGetName_entry(u32 user_index, mapped_string buffer, u32 buffer_len) {
  if (user_index >= 4) {
    return X_E_INVALIDARG;
  }

  if (IsGuest(user_index)) {
    rex::string::copy_truncating(buffer, GuestName(user_index), std::min(buffer_len, uint32_t(16)));
    return X_E_SUCCESS;
  }
  if (user_index) {
    auto* input = static_cast<rex::input::InputSystem*>(REX_KERNEL_STATE()->emulator()->input_system());
    rex::input::X_INPUT_STATE state;
    if (REXCVAR_GET(xam_guest_signin) && input && input->GetState(user_index, &state) == X_ERROR_SUCCESS) {
      rex::string::copy_truncating(buffer, GuestName(user_index), std::min(buffer_len, uint32_t(16)));
      return X_E_SUCCESS;
    }
    return X_E_NO_SUCH_USER;
  }

  const auto& user_profile = REX_KERNEL_STATE()->user_profile();
  const auto& user_name = user_profile->name();
  rex::string::copy_truncating(buffer, user_name, std::min(buffer_len, uint32_t(16)));
  return X_E_SUCCESS;
}

u32 XamUserGetGamerTag_entry(u32 user_index, mapped_wstring buffer, u32 buffer_len) {
  if (user_index >= 4) {
    return X_E_INVALIDARG;
  }

  if (user_index && !IsGuest(user_index)) {
    return X_E_NO_SUCH_USER;
  }

  if (!buffer || buffer_len < 16) {
    return X_E_INVALIDARG;
  }

  const auto& user_profile = REX_KERNEL_STATE()->user_profile();
  auto user_name = rex::string::to_utf16(user_index ? GuestName(user_index) : user_profile->name());
  rex::string::copy_and_swap_truncating(buffer, user_name, std::min(buffer_len, uint32_t(16)));
  return X_E_SUCCESS;
}

typedef struct {
  rex::be<uint32_t> setting_count;
  rex::be<uint32_t> settings_ptr;
} X_USER_READ_PROFILE_SETTINGS;
static_assert_size(X_USER_READ_PROFILE_SETTINGS, 8);

uint32_t XamUserReadProfileSettingsEx(uint32_t title_id, uint32_t user_index, uint32_t xuid_count,
                                      be<uint64_t>* xuids, uint32_t setting_count,
                                      be<uint32_t>* setting_ids, uint32_t unk,
                                      be<uint32_t>* buffer_size_ptr, uint8_t* buffer,
                                      XAM_OVERLAPPED* overlapped) {
  if (!xuid_count) {
    assert_null(xuids);
  } else {
    assert_true(xuid_count == 1);
    assert_not_null(xuids);
    const auto& user_profile = REX_KERNEL_STATE()->user_profile();
    assert_true(static_cast<uint64_t>(xuids[0]) == user_profile->xuid());
    xuid_count = 1;
  }
  assert_zero(unk);

  if (setting_count < 1 || setting_count > 32) {
    return X_ERROR_INVALID_PARAMETER;
  }

  if (!buffer_size_ptr) {
    return X_ERROR_INVALID_PARAMETER;
  }

  auto buffer_size = static_cast<uint32_t>(*buffer_size_ptr);
  if (buffer_size && !buffer) {
    return X_ERROR_INVALID_PARAMETER;
  }

  uint32_t needed_header_size = 0;
  uint32_t needed_data_size = 0;
  for (uint32_t i = 0; i < setting_count; ++i) {
    needed_header_size += sizeof(X_USER_PROFILE_SETTING);
    UserProfile::Setting::Key setting_key;
    setting_key.value = static_cast<uint32_t>(setting_ids[i]);
    switch (static_cast<UserProfile::Setting::Type>(setting_key.type)) {
      case UserProfile::Setting::Type::WSTRING:
      case UserProfile::Setting::Type::BINARY:
        needed_data_size += setting_key.size;
        break;
      default:
        break;
    }
  }
  if (xuids) {
    needed_header_size *= xuid_count;
    needed_data_size *= xuid_count;
  }
  needed_header_size += sizeof(X_USER_READ_PROFILE_SETTINGS);

  uint32_t needed_size = needed_header_size + needed_data_size;
  if (!buffer || buffer_size < needed_size) {
    if (!buffer_size) {
      *buffer_size_ptr = needed_size;
    }
    return X_ERROR_INSUFFICIENT_BUFFER;
  }

  if (!xuids && user_index && !IsGuest(user_index)) {
    if (overlapped) {
      REX_KERNEL_STATE()->CompleteOverlappedImmediate(
          REX_KERNEL_MEMORY()->HostToGuestVirtual(overlapped), X_ERROR_NO_SUCH_USER);
      return X_ERROR_IO_PENDING;
    }
    return X_ERROR_NO_SUCH_USER;
  }

  const auto& user_profile = REX_KERNEL_STATE()->user_profile();

  bool any_missing = false;
  for (uint32_t i = 0; i < setting_count; ++i) {
    auto setting_id = static_cast<uint32_t>(setting_ids[i]);
    auto setting = user_profile->GetSetting(setting_id);
    if (!setting) {
      any_missing = true;
      REXKRNL_ERROR(
          "xeXamUserReadProfileSettingsEx requested unimplemented setting "
          "{:08X}",
          setting_id);
    }
  }
  if (any_missing) {
    if (overlapped) {
      REX_KERNEL_STATE()->CompleteOverlappedImmediate(
          REX_KERNEL_MEMORY()->HostToGuestVirtual(overlapped), X_ERROR_INVALID_PARAMETER);
      return X_ERROR_IO_PENDING;
    }
    return X_ERROR_INVALID_PARAMETER;
  }

  auto out_header = reinterpret_cast<X_USER_READ_PROFILE_SETTINGS*>(buffer);
  auto out_setting = reinterpret_cast<X_USER_PROFILE_SETTING*>(&out_header[1]);
  out_header->setting_count = static_cast<uint32_t>(setting_count);
  out_header->settings_ptr = REX_KERNEL_MEMORY()->HostToGuestVirtual(out_setting);

  UserProfile::SettingByteStream out_stream(REX_KERNEL_MEMORY()->HostToGuestVirtual(buffer), buffer,
                                            buffer_size, needed_header_size);
  for (uint32_t n = 0; n < setting_count; ++n) {
    uint32_t setting_id = setting_ids[n];
    auto setting = user_profile->GetSetting(setting_id);

    std::memset(out_setting, 0, sizeof(X_USER_PROFILE_SETTING));
    out_setting->from = !setting || !setting->is_set ? 0 : setting->is_title_specific() ? 2 : 1;
    if (xuids) {
      out_setting->xuid = user_profile->xuid();
    } else {
      out_setting->user_index = static_cast<uint32_t>(user_index);
    }
    out_setting->setting_id = setting_id;

    if (setting && setting->is_set) {
      setting->Append(&out_setting->data, &out_stream);
    }
    ++out_setting;
  }

  if (overlapped) {
    REX_KERNEL_STATE()->CompleteOverlappedImmediate(
        REX_KERNEL_MEMORY()->HostToGuestVirtual(overlapped), X_ERROR_SUCCESS);
    return X_ERROR_IO_PENDING;
  }
  return X_ERROR_SUCCESS;
}

u32 XamUserReadProfileSettings_entry(u32 title_id, u32 user_index, u32 xuid_count, mapped_u64 xuids,
                                     u32 setting_count, mapped_u32 setting_ids,
                                     mapped_u32 buffer_size_ptr, mapped_void buffer_ptr,
                                     ppc_ptr_t<XAM_OVERLAPPED> overlapped) {
  return XamUserReadProfileSettingsEx(title_id, user_index, xuid_count, xuids, setting_count,
                                      setting_ids, 0, buffer_size_ptr, buffer_ptr, overlapped);
}

u32 XamUserReadProfileSettingsEx_entry(u32 title_id, u32 user_index, u32 xuid_count,
                                       mapped_u64 xuids, u32 setting_count, mapped_u32 setting_ids,
                                       mapped_u32 buffer_size_ptr, u32 unk_2,
                                       mapped_void buffer_ptr,
                                       ppc_ptr_t<XAM_OVERLAPPED> overlapped) {
  return XamUserReadProfileSettingsEx(title_id, user_index, xuid_count, xuids, setting_count,
                                      setting_ids, unk_2, buffer_size_ptr, buffer_ptr, overlapped);
}

u32 XamUserWriteProfileSettings_entry(u32 title_id, u32 user_index, u32 setting_count,
                                      ppc_ptr_t<X_USER_PROFILE_SETTING> settings,
                                      ppc_ptr_t<XAM_OVERLAPPED> overlapped) {
  if (!setting_count || !settings) {
    return X_ERROR_INVALID_PARAMETER;
  }

  if (user_index) {
    const X_RESULT result =
        IsGuest(user_index) && REXCVAR_GET(xam_guest_profiles) ? X_ERROR_SUCCESS : X_ERROR_NO_SUCH_USER;
    if (overlapped) {
      REX_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped.guest_address(), result);
      return X_ERROR_IO_PENDING;
    }
    return result;
  }

  const auto& user_profile = REX_KERNEL_STATE()->user_profile();

  for (uint32_t n = 0; n < setting_count; ++n) {
    const X_USER_PROFILE_SETTING& setting = settings[n];

    auto setting_type = static_cast<UserProfile::Setting::Type>(setting.data.type);
    if (setting_type == UserProfile::Setting::Type::UNSET) {
      continue;
    }

    REXKRNL_DEBUG(
        "XamUserWriteProfileSettings: setting index [{}]:"
        " from={} setting_id={:08X} data.type={}",
        n, (uint32_t)setting.from, (uint32_t)setting.setting_id, setting.data.type);

    switch (setting_type) {
      case UserProfile::Setting::Type::CONTENT:
      case UserProfile::Setting::Type::BINARY: {
        uint8_t* binary_ptr = REX_KERNEL_MEMORY()->TranslateVirtual(setting.data.binary.ptr);
        size_t binary_size = setting.data.binary.size;
        static const bool binary_limit = REXCVAR_GET(pokersmash_profile_binary_limit);
        if (binary_limit && binary_size > 1000) {
          REXKRNL_ERROR("XamUserWriteProfileSettings: setting {:08X} (index {}) has {} bytes, more than a profile "
                        "setting holds: left out",
                        uint32_t(setting.setting_id), n, binary_size);
          continue;
        }
        std::vector<uint8_t> bytes;
        if (setting.data.binary.ptr) {
          bytes.resize(binary_size);
          std::memcpy(bytes.data(), binary_ptr, binary_size);
        } else {
          bytes.resize(binary_size, 0);
        }
        user_profile->AddSetting(
            std::make_unique<xam::UserProfile::BinarySetting>(setting.setting_id, bytes));
      } break;
      case UserProfile::Setting::Type::WSTRING:
      case UserProfile::Setting::Type::DOUBLE:
      case UserProfile::Setting::Type::FLOAT:
      case UserProfile::Setting::Type::INT32:
      case UserProfile::Setting::Type::INT64:
      case UserProfile::Setting::Type::DATETIME:
        if (REXCVAR_GET(banjo_xam_profile_all_types)) {
          switch (setting_type) {
            case UserProfile::Setting::Type::INT32:
              user_profile->AddSetting(std::make_unique<xam::UserProfile::Int32Setting>(
                  setting.setting_id, int32_t(setting.data.s32)));
              break;
            case UserProfile::Setting::Type::INT64:
              user_profile->AddSetting(std::make_unique<xam::UserProfile::Int64Setting>(
                  setting.setting_id, int64_t(setting.data.s64)));
              break;
            case UserProfile::Setting::Type::DATETIME:
              user_profile->AddSetting(std::make_unique<xam::UserProfile::DateTimeSetting>(
                  setting.setting_id, int64_t(setting.data.s64)));
              break;
            case UserProfile::Setting::Type::DOUBLE:
              user_profile->AddSetting(std::make_unique<xam::UserProfile::DoubleSetting>(
                  setting.setting_id, double(setting.data.f64)));
              break;
            case UserProfile::Setting::Type::FLOAT:
              user_profile->AddSetting(std::make_unique<xam::UserProfile::FloatSetting>(
                  setting.setting_id, float(setting.data.f32)));
              break;
            default: {
              std::u16string str;
              if (setting.data.unicode.ptr) {
                auto* chars = reinterpret_cast<const rex::be<uint16_t>*>(
                    REX_KERNEL_MEMORY()->TranslateVirtual(setting.data.unicode.ptr));
                const uint32_t count = uint32_t(setting.data.unicode.size) / 2;
                for (uint32_t i = 0; i < count && uint16_t(chars[i]); ++i)
                  str.push_back(char16_t(uint16_t(chars[i])));
              }
              user_profile->AddSetting(
                  std::make_unique<xam::UserProfile::UnicodeSetting>(setting.setting_id, str));
            } break;
          }
          break;
        }
        [[fallthrough]];
      default: {
        REXKRNL_ERROR("XamUserWriteProfileSettings: Unimplemented data type {}", setting_type);
      } break;
    };
  }

  if (overlapped) {
    REX_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped.guest_address(), X_ERROR_SUCCESS);
    return X_ERROR_IO_PENDING;
  }
  return X_ERROR_SUCCESS;
}

u32 XamUserCheckPrivilege_entry(u32 user_index, u32 mask, mapped_u32 out_value) {
  if (user_index != 0xFF) {
    if (user_index >= 4) {
      return X_ERROR_INVALID_PARAMETER;
    }

    if (user_index && !IsGuest(user_index)) {
      TraceUser("XamUserCheckPrivilege", user_index, X_ERROR_NO_SUCH_USER, mask);
      return X_ERROR_NO_SUCH_USER;
    }
  }

  *out_value = 0;
  TraceUser("XamUserCheckPrivilege", user_index == 0xFF ? 1 : user_index, X_ERROR_SUCCESS, mask);
  return X_ERROR_SUCCESS;
}

u32 XamUserContentRestrictionGetFlags_entry(u32 user_index, mapped_u32 out_flags) {
  if (user_index && !IsGuest(user_index)) {
    return X_ERROR_NO_SUCH_USER;
  }

  *out_flags = 0;
  return X_ERROR_SUCCESS;
}

u32 XamUserContentRestrictionGetRating_entry(u32 user_index, u32 unk1, mapped_u32 out_unk2,
                                             mapped_u32 out_unk3) {
  if (user_index) {
    return X_ERROR_NO_SUCH_USER;
  }

  *out_unk2 = 0x3F;
  *out_unk3 = 0;
  return X_ERROR_SUCCESS;
}

u32 XamUserContentRestrictionCheckAccess_entry(u32 user_index, u32 unk1, u32 unk2, u32 unk3,
                                               u32 unk4, mapped_u32 out_unk5, u32 overlapped_ptr) {
  *out_unk5 = 1;

  if (overlapped_ptr) {
    REX_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped_ptr, X_ERROR_SUCCESS);
  }

  return X_ERROR_SUCCESS;
}

u32 XamUserIsOnlineEnabled_entry(u32 user_index) {
  return 1;
}

u32 XamUserGetMembershipTier_entry(u32 user_index) {
  if (user_index >= 4) {
    return X_ERROR_INVALID_PARAMETER;
  }
  if (user_index) {
    return X_ERROR_NO_SUCH_USER;
  }
  return 6 ;
}

u32 XamUserAreUsersFriends_entry(u32 user_index, u32 unk1, u32 unk2, mapped_u32 out_value,
                                 u32 overlapped_ptr) {
  uint32_t are_friends = 0;
  X_RESULT result;

  if (user_index >= 4) {
    result = X_ERROR_INVALID_PARAMETER;
  } else {
    if (user_index == 0) {
      const auto& user_profile = REX_KERNEL_STATE()->user_profile();
      if (user_profile->signin_state() == 0) {
        result = X_ERROR_NOT_LOGGED_ON;
      } else {
        are_friends = 0;
        result = X_ERROR_SUCCESS;
      }
    } else {
      result = X_ERROR_NO_SUCH_USER;
    }
  }

  if (out_value) {
    assert_true(!overlapped_ptr);
    *out_value = result == X_ERROR_SUCCESS ? are_friends : 0;
    return result;
  } else if (overlapped_ptr) {
    assert_true(!out_value);
    REX_KERNEL_STATE()->CompleteOverlappedImmediateEx(
        overlapped_ptr, result == X_ERROR_SUCCESS ? X_ERROR_SUCCESS : X_ERROR_FUNCTION_FAILED,
        X_HRESULT_FROM_WIN32(result), result == X_ERROR_SUCCESS ? are_friends : 0);
    return X_ERROR_IO_PENDING;
  } else {
    assert_always();
    return X_ERROR_INVALID_PARAMETER;
  }
}

u32 XamShowSigninUI_entry(u32 unk, u32 unk_mask) {
  if (REXCVAR_GET(xam_user_trace)) {
    REXKRNL_INFO("[usertrace] XamShowSigninUI(panes {}, flags {:08X})", uint32_t(unk), uint32_t(unk_mask));
  }

  g_signin_screen_shown.store(true, std::memory_order_relaxed);
  if (REXCVAR_GET(xam_signin_ui_opens)) {
    REX_KERNEL_STATE()->BroadcastNotification(0x00000009, 1);
  }
  REX_KERNEL_STATE()->BroadcastNotification(0x0000000A, SignInGuests());
  REX_KERNEL_STATE()->BroadcastNotification(0x00000009, 0);
  return X_ERROR_SUCCESS;
}

struct X_ACHIEVEMENT_UNLOCK_TIME {
  rex::be<uint32_t> unk_0;
  rex::be<uint32_t> unk_4;
};

struct X_ACHIEVEMENT_DETAILS {
  rex::be<uint32_t> id;
  rex::be<uint32_t> label_ptr;
  rex::be<uint32_t> description_ptr;
  rex::be<uint32_t> unachieved_ptr;
  rex::be<uint32_t> image_id;
  rex::be<uint32_t> gamerscore;
  X_ACHIEVEMENT_UNLOCK_TIME unlock_time;
  rex::be<uint32_t> flags;

  static const size_t kStringBufferSize = 464;
};
static_assert_size(X_ACHIEVEMENT_DETAILS, 36);

class XStaticAchievementEnumerator : public XEnumerator {
 public:
  struct AchievementDetails {
    uint32_t id;
    std::u16string label;
    std::u16string description;
    std::u16string unachieved;
    uint32_t image_id;
    uint32_t gamerscore;
    struct {
      uint32_t unk_0;
      uint32_t unk_4;
    } unlock_time;
    uint32_t flags;
  };

  XStaticAchievementEnumerator(KernelState* kernel_state, size_t items_per_enumerate,
                               uint32_t flags)
      : XEnumerator(kernel_state, items_per_enumerate,
                    sizeof(X_ACHIEVEMENT_DETAILS) +
                        (!!(flags & 7) ? X_ACHIEVEMENT_DETAILS::kStringBufferSize : 0)),
        flags_(flags) {}

  void AppendItem(AchievementDetails item) { items_.push_back(std::move(item)); }

  uint32_t WriteItems(uint32_t buffer_ptr, uint8_t* buffer_data, uint32_t* written_count) override {
    size_t count = std::min(items_.size() - current_item_, items_per_enumerate());
    if (!count) {
      return X_ERROR_NO_MORE_FILES;
    }

    size_t size = count * item_size();

    auto details = reinterpret_cast<X_ACHIEVEMENT_DETAILS*>(buffer_data);
    size_t string_offset = items_per_enumerate() * sizeof(X_ACHIEVEMENT_DETAILS);
    auto string_buffer =
        StringBuffer{buffer_ptr + static_cast<uint32_t>(string_offset), &buffer_data[string_offset],
                     count * X_ACHIEVEMENT_DETAILS::kStringBufferSize};
    for (size_t i = 0, o = current_item_; i < count; ++i, ++current_item_) {
      const auto& item = items_[current_item_];
      details[i].id = item.id;
      details[i].label_ptr = !!(flags_ & 1) ? AppendString(string_buffer, item.label) : 0;
      details[i].description_ptr =
          !!(flags_ & 2) ? AppendString(string_buffer, item.description) : 0;
      details[i].unachieved_ptr = !!(flags_ & 4) ? AppendString(string_buffer, item.unachieved) : 0;
      details[i].image_id = item.image_id;
      details[i].gamerscore = item.gamerscore;
      details[i].unlock_time.unk_0 = item.unlock_time.unk_0;
      details[i].unlock_time.unk_4 = item.unlock_time.unk_4;
      details[i].flags = item.flags;
    }

    if (written_count) {
      *written_count = static_cast<uint32_t>(count);
    }

    return X_ERROR_SUCCESS;
  }

 private:
  struct StringBuffer {
    uint32_t ptr;
    uint8_t* data;
    size_t remaining_bytes;
  };

  uint32_t AppendString(StringBuffer& sb, const std::u16string_view string) {
    size_t count = string.length() + 1;
    size_t size = count * sizeof(char16_t);
    if (size > sb.remaining_bytes) {
      assert_always();
      return 0;
    }
    auto ptr = sb.ptr;
    rex::string::copy_and_swap_truncating(reinterpret_cast<char16_t*>(sb.data), string, count);
    sb.ptr += static_cast<uint32_t>(size);
    sb.data += size;
    sb.remaining_bytes -= size;
    return ptr;
  }

 private:
  uint32_t flags_;
  std::vector<AchievementDetails> items_;
  size_t current_item_ = 0;
};

u32 XamUserCreateStatsEnumerator_entry(u32 title_id, u32 type, u64 pivot, u32 num_rows, u32 num_specs, u32 specs_ptr,
                                       mapped_u32 buffer_size_ptr, mapped_u32 handle_ptr) {
  (void)title_id;
  (void)type;
  (void)pivot;
  (void)num_rows;
  (void)num_specs;
  (void)specs_ptr;
  if (buffer_size_ptr) {
    *buffer_size_ptr = 0;
  }
  if (handle_ptr) {
    *handle_ptr = 0;
  }
  return X_ERROR_FUNCTION_FAILED;
}

u32 XamUserCreateAchievementEnumerator_entry(u32 title_id, u32 user_index, u32 xuid, u32 flags,
                                             u32 offset, u32 count, mapped_u32 buffer_size_ptr,
                                             mapped_u32 handle_ptr) {
  if (!count || !buffer_size_ptr || !handle_ptr) {
    return X_ERROR_INVALID_PARAMETER;
  }

  if (user_index >= 4) {
    return X_ERROR_INVALID_PARAMETER;
  }

  size_t entry_size = sizeof(X_ACHIEVEMENT_DETAILS);
  if (flags & 7) {
    entry_size += X_ACHIEVEMENT_DETAILS::kStringBufferSize;
  }

  if (buffer_size_ptr) {
    *buffer_size_ptr = static_cast<uint32_t>(entry_size) * count;
  }

  auto e = object_ref<XStaticAchievementEnumerator>(
      new XStaticAchievementEnumerator(REX_KERNEL_STATE(), count, flags));
  auto result = e->Initialize(user_index, 0xFB, 0xB000A, 0xB000B, 0);
  if (XFAILED(result)) {
    return result;
  }

  constexpr uint32_t kAchievedFlags = 0x00030000;

  auto fill_unlock = [](XStaticAchievementEnumerator::AchievementDetails& item, uint32_t id,
                        const rex::system::KernelState* ks) {
    uint64_t ft = ks->GetAchievementUnlockTime(id);
    if (ft) {
      item.flags |= kAchievedFlags;
      item.unlock_time.unk_0 = static_cast<uint32_t>(ft & 0xFFFF'FFFF);
      item.unlock_time.unk_4 = static_cast<uint32_t>(ft >> 32);
    }
  };

  const auto* ks = REX_KERNEL_STATE();

  const auto store = ks->loaded_achievements();
  if (!store.empty()) {
    for (const auto& info : store) {
      auto item = XStaticAchievementEnumerator::AchievementDetails{
          info.id,
          rex::string::to_utf16(info.label),
          rex::string::to_utf16(info.description),
          rex::string::to_utf16(info.unachieved_description),
          info.image_id,
          info.gamerscore,
          {0, 0},
          info.flags};
      fill_unlock(item, info.id, ks);
      e->AppendItem(item);
    }
  } else {
    const util::XdbfGameData db = ks->title_xdbf();
    if (db.is_valid()) {
      const XLanguage language =
          db.GetExistingLanguage(static_cast<XLanguage>(rex::system::EffectiveLanguage()));
      for (const util::XdbfAchievementTableEntry& entry : db.GetAchievements()) {
        auto item = XStaticAchievementEnumerator::AchievementDetails{
            entry.id,
            rex::string::to_utf16(db.GetStringTableEntry(language, entry.label_id)),
            rex::string::to_utf16(db.GetStringTableEntry(language, entry.description_id)),
            rex::string::to_utf16(db.GetStringTableEntry(language, entry.unachieved_id)),
            entry.image_id,
            entry.gamerscore,
            {0, 0},
            entry.flags};
        fill_unlock(item, entry.id, ks);
        e->AppendItem(item);
      }
    }
  }

  *handle_ptr = e->handle();
  return X_ERROR_SUCCESS;
}

u32 XamParseGamerTileKey_entry(mapped_u32 key_ptr, mapped_u32 out1_ptr, mapped_u32 out2_ptr,
                               mapped_u32 out3_ptr) {
  *out1_ptr = 0xC0DE0001;
  *out2_ptr = 0xC0DE0002;
  *out3_ptr = 0xC0DE0003;
  return X_ERROR_SUCCESS;
}

u32 XamReadTileToTexture_entry(u32 unknown, u32 title_id, u64 tile_id, u32 user_index,
                               mapped_void buffer_ptr, u32 stride, u32 height, u32 overlapped_ptr) {
  const bool own_picture = REXCVAR_GET(xam_own_gamer_picture) && unknown >= 2 && unknown <= 5 && user_index < 4 &&
                           (user_index == 0 || IsGuest(user_index));
  if (!tile_id && !own_picture) {
    return X_ERROR_INVALID_PARAMETER;
  }

  size_t size = size_t(stride) * size_t(height);
  std::memset(buffer_ptr, 0xFF, size);

  if (const auto provider = rex::system::xam::GetGamerPictureProvider()) {
    const bool gamer_tile = (unknown >= 2 && unknown <= 5) || (unknown >= 9 && unknown <= 12);
    const bool player_one = user_index == 0 || user_index >= 4;
    const uint32_t width = stride / 4;
    std::vector<uint32_t> argb;
    if (gamer_tile && player_one && buffer_ptr.guest_address() && buffer_ptr.host_address() && width &&
        width <= 1024 && height && height <= 1024 && provider(width, height, argb) &&
        argb.size() == size_t(width) * height) {
      auto* out = static_cast<uint8_t*>(buffer_ptr.host_address());
      for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x) {
          const uint32_t c = argb[size_t(y) * width + x];
          uint8_t* p = out + size_t(y) * stride + size_t(x) * 4;
          p[0] = uint8_t(c >> 24);
          p[1] = uint8_t(c >> 16);
          p[2] = uint8_t(c >> 8);
          p[3] = uint8_t(c);
        }
    }
  }

  if (overlapped_ptr) {
    REX_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped_ptr, X_ERROR_SUCCESS);
    return X_ERROR_IO_PENDING;
  }
  return X_ERROR_SUCCESS;
}

u32 XamWriteGamerTile_entry(u32 arg1, u32 arg2, u32 arg3, u32 arg4, u32 arg5, u32 overlapped_ptr) {
  if (overlapped_ptr) {
    REX_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped_ptr, X_ERROR_SUCCESS);
    return X_ERROR_IO_PENDING;
  }
  return X_ERROR_SUCCESS;
}

u32 XamSessionCreateHandle_entry(mapped_u32 handle_ptr) {
  *handle_ptr = 0xCAFEDEAD;
  return X_ERROR_SUCCESS;
}

u32 XamSessionRefObjByHandle_entry(u32 handle, mapped_u32 obj_ptr) {
  assert_true(handle == 0xCAFEDEAD);
  *obj_ptr = 0xDEADF00D;
  return X_ERROR_SUCCESS;
}

}
}
}

REX_EXPORT(__imp__XamUserGetXUID, rex::kernel::xam::XamUserGetXUID_entry)
REX_EXPORT(__imp__XamUserGetSigninState, rex::kernel::xam::XamUserGetSigninState_entry)
REX_EXPORT(__imp__XamUserGetSigninInfo, rex::kernel::xam::XamUserGetSigninInfo_entry)
REX_EXPORT(__imp__XamUserGetName, rex::kernel::xam::XamUserGetName_entry)
REX_EXPORT(__imp__XamUserGetGamerTag, rex::kernel::xam::XamUserGetGamerTag_entry)
REX_EXPORT(__imp__XamUserReadProfileSettings, rex::kernel::xam::XamUserReadProfileSettings_entry)
REX_EXPORT(__imp__XamUserReadProfileSettingsEx,
           rex::kernel::xam::XamUserReadProfileSettingsEx_entry)
REX_EXPORT(__imp__XamUserWriteProfileSettings, rex::kernel::xam::XamUserWriteProfileSettings_entry)
REX_EXPORT(__imp__XamUserCheckPrivilege, rex::kernel::xam::XamUserCheckPrivilege_entry)
REX_EXPORT(__imp__XamUserContentRestrictionGetFlags,
           rex::kernel::xam::XamUserContentRestrictionGetFlags_entry)
REX_EXPORT(__imp__XamUserContentRestrictionGetRating,
           rex::kernel::xam::XamUserContentRestrictionGetRating_entry)
REX_EXPORT(__imp__XamUserContentRestrictionCheckAccess,
           rex::kernel::xam::XamUserContentRestrictionCheckAccess_entry)
REX_EXPORT(__imp__XamUserIsOnlineEnabled, rex::kernel::xam::XamUserIsOnlineEnabled_entry)
REX_EXPORT(__imp__XamUserGetMembershipTier, rex::kernel::xam::XamUserGetMembershipTier_entry)
REX_EXPORT(__imp__XamUserAreUsersFriends, rex::kernel::xam::XamUserAreUsersFriends_entry)
REX_EXPORT(__imp__XamShowSigninUI, rex::kernel::xam::XamShowSigninUI_entry)
REX_EXPORT(__imp__XamUserCreateAchievementEnumerator,
           rex::kernel::xam::XamUserCreateAchievementEnumerator_entry)
REX_EXPORT(__imp__XamParseGamerTileKey, rex::kernel::xam::XamParseGamerTileKey_entry)
REX_EXPORT(__imp__XamReadTileToTexture, rex::kernel::xam::XamReadTileToTexture_entry)
REX_EXPORT(__imp__XamWriteGamerTile, rex::kernel::xam::XamWriteGamerTile_entry)
REX_EXPORT(__imp__XamSessionCreateHandle, rex::kernel::xam::XamSessionCreateHandle_entry)
REX_EXPORT(__imp__XamSessionRefObjByHandle, rex::kernel::xam::XamSessionRefObjByHandle_entry)

REX_EXPORT_STUB(__imp__XamUserAddRecentPlayer);
REX_EXPORT_STUB(__imp__XamUserAllowedToPostToSocialNetwork);
REX_EXPORT_STUB(__imp__XamUserCreateAvatarAssetEnumerator);
REX_EXPORT_STUB(__imp__XamUserCreatePlayerEnumerator);
REX_EXPORT(__imp__XamUserCreateStatsEnumerator, rex::kernel::xam::XamUserCreateStatsEnumerator_entry)
REX_EXPORT_STUB(__imp__XamUserCreateTitlesPlayedEnumerator);
REX_EXPORT_STUB(__imp__XamUserFlushLogonQueue);
REX_EXPORT_STUB(__imp__XamUserGetAge);
REXCVAR_DECLARE(bool, xam_offline_answers);
REX_EXPORT_STUB_RETURN_IF(__imp__XamUserGetAgeGroup, REXCVAR_GET(xam_offline_answers), 0x0000065Bu);
REX_EXPORT_STUB(__imp__XamUserGetCachedUserFlags);
REX_EXPORT_STUB(__imp__XamUserGetDeviceId);
REX_EXPORT_STUB(__imp__XamUserGetIndexFromXUID);
REX_EXPORT_STUB(__imp__XamUserGetMembershipTierFromXUID);
REX_EXPORT_STUB(__imp__XamUserGetOnlineCountryFromXUID);
REX_EXPORT_STUB(__imp__XamUserGetOnlineLanguageFromXUID);
REX_EXPORT_STUB(__imp__XamUserGetOnlineXUIDFromOfflineXUID);
REX_EXPORT_STUB(__imp__XamUserGetReportingInfo);
REX_EXPORT_STUB(__imp__XamUserGetRequestedUserIndexMask);
REX_EXPORT_STUB(__imp__XamUserGetSubscriptionType);
REX_EXPORT_STUB(__imp__XamUserGetUserFlags);
REX_EXPORT_STUB(__imp__XamUserGetUserFlagsFromXUID);
REX_EXPORT_STUB(__imp__XamUserGetUserIndexMask);
REX_EXPORT_STUB(__imp__XamUserGetUserTenure);
REX_EXPORT_STUB(__imp__XamUserGetUsersMissingAvatars);
REX_EXPORT_STUB(__imp__XamUserGetXUIDForTFA);
REX_EXPORT_STUB(__imp__XamUserInvalidateProfileSetting);
REX_EXPORT_STUB(__imp__XamUserIsGuest);
REX_EXPORT_STUB(__imp__XamUserIsLogonPreviewModeEnabled);
REX_EXPORT_STUB(__imp__XamUserIsParentalControlled);
REX_EXPORT_STUB(__imp__XamUserIsPartial);
REX_EXPORT_STUB(__imp__XamUserIsPartialProfile);
REX_EXPORT_STUB(__imp__XamUserIsUnsafeProgrammingAllowed);
REX_EXPORT_STUB(__imp__XamUserLockLogonPreviewMode);
REX_EXPORT_STUB(__imp__XamUserLogon);
REX_EXPORT_STUB(__imp__XamUserLogonEx);
REX_EXPORT_STUB(__imp__XamUserLookupDevice);
REX_EXPORT_STUB(__imp__XamUserNuiBind);
REX_EXPORT_STUB(__imp__XamUserNuiEnableBiometric);
REX_EXPORT_STUB(__imp__XamUserNuiGetEnrollmentIndex);
REX_EXPORT_STUB(__imp__XamUserNuiGetUserIndex);
REX_EXPORT_STUB(__imp__XamUserNuiGetUserIndexForBind);
REX_EXPORT_STUB(__imp__XamUserNuiGetUserIndexForSignin);
REX_EXPORT_STUB(__imp__XamUserNuiIsBiometricEnabled);
REX_EXPORT_STUB(__imp__XamUserNuiUnbind);
REX_EXPORT_STUB(__imp__XamUserOverrideBindingCallbacks);
REX_EXPORT_STUB(__imp__XamUserOverrideDeviceBindings);
REX_EXPORT_STUB(__imp__XamUserOverrideGlobalState);
REX_EXPORT_STUB(__imp__XamUserOverrideUserInfo);
REX_EXPORT_STUB(__imp__XamUserPrefetchProfileSettings);
REX_EXPORT_STUB(__imp__XamUserProfileSync);
REX_EXPORT_STUB(__imp__XamUserReadUserPreference);
REX_EXPORT_STUB(__imp__XamUserResetSubscriptionType);
REX_EXPORT_STUB(__imp__XamUserUnlockLogonPreviewMode);
REX_EXPORT_STUB(__imp__XamUserUpdateRecentPlayer);
REX_EXPORT_STUB(__imp__XamUserValidateAvatarManifest);
REX_EXPORT_STUB(__imp__XamUserWriteUserPreference);
REX_EXPORT_STUB(__imp__XamVerifyPasscode);
