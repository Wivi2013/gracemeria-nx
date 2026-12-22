#pragma once

#include <string_view>

namespace rex::system {

constexpr std::string_view ModuleFileName(std::string_view path) {
  size_t at = std::string_view::npos;
  for (size_t i = 0; i < path.size(); ++i)
    if (path[i] == char(0x5C) || path[i] == '/')
      at = i;
  return at == std::string_view::npos ? path : path.substr(at + 1);
}

constexpr bool SameModuleFile(std::string_view a, std::string_view b) {
  const std::string_view na = ModuleFileName(a), nb = ModuleFileName(b);
  if (na.empty() || na.size() != nb.size())
    return false;
  for (size_t i = 0; i < na.size(); ++i) {
    char x = na[i], y = nb[i];
    if (x >= 'A' && x <= 'Z') x = char(x - 'A' + 'a');
    if (y >= 'A' && y <= 'Z') y = char(y - 'A' + 'a');
    if (x != y)
      return false;
  }
  return true;
}

}
