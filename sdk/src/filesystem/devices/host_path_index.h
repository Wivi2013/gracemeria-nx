#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace rex::filesystem::vfs_index {

struct LightEntry {
  std::string name;
  bool is_directory = false;
  uint64_t size = 0;
};

bool ListLight(const std::string& path, std::vector<LightEntry>* output);

#if defined(__SWITCH__)
bool ListLightSwitch(const std::string& path, std::vector<LightEntry>* output);
#endif

}
