/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <cerrno>
#include <mutex>
#include <sstream>
#include <system_error>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xam/user_profile.h>

REXCVAR_DEFINE_BOOL(pokersmash_profile_save_no_throw, true, "Kernel",
                    "A title-specific profile setting is saved without a throw and without a write through a null "
                    "FILE: a folder that cannot be made, a file that cannot be opened or a short write is logged, and "
                    "the setting stays in memory (the game reads it back from there this session). Poker Smash's PC "
                    "build ended with a fast fail (C0000409) inside XamUserWriteProfileSettings 5 minutes into play. "
                    "false: create_directories may throw and fwrite takes whatever OpenFile returned, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(pokersmash_profile_settings_lock, true, "Kernel",
                    "The profile's settings map and list behind one lock (AddSetting and GetSetting, the only two "
                    "that touch them): XamUserWriteProfileSettings may run on one game thread while another reads a "
                    "setting. false: no lock, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex {
namespace system {
namespace xam {

namespace {
std::recursive_mutex g_settings_mutex;
std::unique_lock<std::recursive_mutex> SettingsLock() {
  static const bool on = REXCVAR_GET(pokersmash_profile_settings_lock);
  if (!on)
    return std::unique_lock<std::recursive_mutex>();
  return std::unique_lock<std::recursive_mutex>(g_settings_mutex);
}
}

UserProfile::UserProfile() {
  xuid_ = 0xB13EBABEBABEBABE;
  name_ = "User";

  AddSetting(std::make_unique<Int32Setting>(0x10040002, 0));
  AddSetting(std::make_unique<Int32Setting>(0x10040003, 3));
  AddSetting(std::make_unique<Int32Setting>(0x10040004, 0));
  AddSetting(std::make_unique<Int32Setting>(0x10040005, 0));
  AddSetting(std::make_unique<Int32Setting>(0x10040006, 0xFA));
  AddSetting(std::make_unique<FloatSetting>(0x5004000B, 0.0f));
  AddSetting(std::make_unique<Int32Setting>(0x1004000C, 0));
  AddSetting(std::make_unique<Int32Setting>(0x1004000D, 0));
  AddSetting(std::make_unique<Int32Setting>(0x1004000E, 0x64));
  AddSetting(std::make_unique<UnicodeSetting>(0x402C0011, u""));
  AddSetting(std::make_unique<Int32Setting>(0x10040012, 1));
  AddSetting(std::make_unique<Int32Setting>(0x10040013, 0));
  AddSetting(std::make_unique<Int32Setting>(0x10040015, 0));
  AddSetting(std::make_unique<Int32Setting>(0x10040018, 0));
  AddSetting(std::make_unique<Int32Setting>(0x1004001D, 0xFFFF0000u));
  AddSetting(std::make_unique<Int32Setting>(0x1004001E, 0xFF00FF00u));
  AddSetting(std::make_unique<Int32Setting>(0x10040022, 1));
  AddSetting(std::make_unique<Int32Setting>(0x10040023, 0));
  AddSetting(std::make_unique<Int32Setting>(0x10040024, 0));
  AddSetting(std::make_unique<Int32Setting>(0x10040026, 0));
  AddSetting(std::make_unique<Int32Setting>(0x10040027, 0));
  AddSetting(std::make_unique<Int32Setting>(0x10040028, 0));
  AddSetting(std::make_unique<Int32Setting>(0x10040029, 0));
  AddSetting(std::make_unique<Int32Setting>(0x10040038, 0));
  AddSetting(std::make_unique<Int32Setting>(0x10040039, 0));

  AddSetting(std::make_unique<UnicodeSetting>(0x4064000F, u"gamercard_picture_key"));

  AddSetting(std::make_unique<BinarySetting>(0x63E83FFF));
  AddSetting(std::make_unique<BinarySetting>(0x63E83FFE));
  AddSetting(std::make_unique<BinarySetting>(0x63E83FFD));
}

void UserProfile::AddSetting(std::unique_ptr<Setting> setting) {
  const auto lock = SettingsLock();
  Setting* previous_setting = setting.get();
  std::swap(settings_[setting->setting_id], previous_setting);

  if (setting->is_set && setting->is_title_specific()) {
    SaveSetting(setting.get());
  }

  if (previous_setting) {
    for (auto vec_it = setting_list_.begin(); vec_it != setting_list_.end(); ++vec_it) {
      if (vec_it->get() == previous_setting) {
        vec_it->swap(setting);
        break;
      }
    }
  } else {
    setting_list_.push_back(std::move(setting));
  }
}

UserProfile::Setting* UserProfile::GetSetting(uint32_t setting_id) {
  const auto lock = SettingsLock();
  const auto& it = settings_.find(setting_id);
  if (it == settings_.end()) {
    return nullptr;
  }
  UserProfile::Setting* setting = it->second;
  if (setting->is_title_specific()) {
    if (kernel_state_->title_id() != setting->loaded_title_id) {
      LoadSetting(setting);
    }
  }
  return setting;
}

void UserProfile::LoadSetting(UserProfile::Setting* setting) {
  if (setting->is_title_specific()) {
    auto content_dir = kernel_state_->content_manager()->ResolveGameUserContentPath();
    auto setting_id = fmt::format("{:08X}", setting->setting_id);
    auto file_path = content_dir / setting_id;
    auto file = rex::filesystem::OpenFile(file_path, "rb");
    if (file) {
      fseek(file, 0, SEEK_END);
      uint32_t input_file_size = static_cast<uint32_t>(ftell(file));
      fseek(file, 0, SEEK_SET);

      std::vector<uint8_t> serialized_data(input_file_size);
      fread(serialized_data.data(), 1, serialized_data.size(), file);
      fclose(file);
      setting->Deserialize(serialized_data);
      setting->loaded_title_id = kernel_state_->title_id();
    }
  } else {
    REXSYS_WARN("Attempting to load unsupported profile setting from disk");
  }
}

void UserProfile::SaveSetting(UserProfile::Setting* setting) {
  if (setting->is_title_specific()) {
    static const bool no_throw = REXCVAR_GET(pokersmash_profile_save_no_throw);
    if (!no_throw) {
      auto serialized_setting = setting->Serialize();
      auto content_dir = kernel_state_->content_manager()->ResolveGameUserContentPath();
      std::filesystem::create_directories(content_dir);
      auto setting_id = fmt::format("{:08X}", setting->setting_id);
      auto file_path = content_dir / setting_id;
      auto file = rex::filesystem::OpenFile(file_path, "wb");
      fwrite(serialized_setting.data(), 1, serialized_setting.size(), file);
      fclose(file);
      return;
    }
    if (!kernel_state_ || !kernel_state_->content_manager()) {
      REXSYS_WARN("Profile setting {:08X}: no content manager yet; kept in memory only", setting->setting_id);
      return;
    }
    auto serialized_setting = setting->Serialize();
    auto content_dir = kernel_state_->content_manager()->ResolveGameUserContentPath();
    std::error_code ec;
    std::filesystem::create_directories(content_dir, ec);
    if (ec) {
      REXSYS_WARN("Profile setting {:08X}: the folder {} could not be made ({}); kept in memory only",
                  setting->setting_id, rex::path_to_utf8(content_dir), ec.message());
      return;
    }
    auto setting_id = fmt::format("{:08X}", setting->setting_id);
    auto file_path = content_dir / setting_id;
    auto file = rex::filesystem::OpenFile(file_path, "wb");
    if (!file) {
      REXSYS_WARN("Profile setting {:08X}: {} could not be opened for writing (errno {}); kept in memory only",
                  setting->setting_id, rex::path_to_utf8(file_path), errno);
      return;
    }
    const size_t wrote = fwrite(serialized_setting.data(), 1, serialized_setting.size(), file);
    const int closed = fclose(file);
    if (wrote != serialized_setting.size() || closed != 0) {
      REXSYS_WARN("Profile setting {:08X}: {} written short ({} of {} bytes{}); kept in memory", setting->setting_id,
                  rex::path_to_utf8(file_path), wrote, serialized_setting.size(), closed ? ", the close failed" : "");
    }
  } else {
    REXSYS_WARN("Attempting to save unsupported profile setting to disk");
  }
}

}
}
}
