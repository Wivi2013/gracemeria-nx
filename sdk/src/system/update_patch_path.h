#pragma once

#include <string>
#include <string_view>

namespace rex::system {

inline std::string UpdatePatchAtModulePath(std::string_view entry_path, std::string_view file) {
  size_t first = 0;
  while (first < entry_path.size() && (entry_path[first] == '\\' || entry_path[first] == '/')) ++first;
  std::string rel(entry_path.substr(first));
  for (char& c : rel) {
    if (c == '/') c = '\\';
  }
  if (rel.empty()) return {};
  auto lower = [](char c) { return (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c; };
  if (rel.size() == file.size()) {
    bool same = true;
    for (size_t i = 0; i < rel.size() && same; ++i) same = lower(rel[i]) == lower(file[i]);
    if (same) return {};
  }
  size_t start = 0;
  while (start <= rel.size()) {
    const size_t end = rel.find('\\', start);
    const std::string_view part =
        std::string_view(rel).substr(start, (end == std::string::npos ? rel.size() : end) - start);
    if (part == "..") return {};
    if (end == std::string::npos) break;
    start = end + 1;
  }
  return "update:\\" + rel + "p";
}

}
