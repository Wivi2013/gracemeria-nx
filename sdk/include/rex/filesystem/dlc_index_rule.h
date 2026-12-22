#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace rex::filesystem {

constexpr bool DlcPackageUsesIndex(bool key_on, bool is_marketplace_content, bool read_in_place) {
  return key_on && is_marketplace_content && !read_in_place;
}

inline std::string DlcIndexFileName(std::string_view package_name) {
  constexpr size_t kMaxName = 64;
  std::string clean;
  bool changed = package_name.empty();
  uint32_t hash = 2166136261u;
  for (char c : package_name) {
    hash = (hash ^ static_cast<uint8_t>(c)) * 16777619u;
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
                    c == '_' || c == '-';
    if (!ok) changed = true;
    if (clean.size() < kMaxName) {
      clean.push_back(ok ? c : '_');
    } else {
      changed = true;
    }
  }
  if (clean == "." || clean == "..") changed = true;
  if (changed) {
    static const char* const hex = "0123456789abcdef";
    clean.push_back('_');
    for (int shift = 28; shift >= 0; shift -= 4) clean.push_back(hex[(hash >> shift) & 15]);
  }
  return "vfs_index_dlc_" + clean + ".bin";
}

}
