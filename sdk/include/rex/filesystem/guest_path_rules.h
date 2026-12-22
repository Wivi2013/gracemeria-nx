#pragma once
#include <cstddef>
#include <string_view>

namespace rex::filesystem {

inline bool IsBareRelativeGuestPath(std::string_view path) {
  if (path.empty() || path.front() == '\\' || path.front() == '/')
    return false;
  const size_t separator = path.find_first_of("\\/");
  const std::string_view first = path.substr(0, separator);
  if (first.empty() || first.find(':') != std::string_view::npos)
    return false;
  if (first == "." || first == "..")
    return false;
  return true;
}

inline bool IsDiscVolumeRoot(std::string_view path) {
  if (path.size() < 2 || (path[0] != 'd' && path[0] != 'D') || path[1] != ':')
    return false;
  for (size_t i = 2; i < path.size(); ++i)
    if (path[i] != '\\' && path[i] != '/')
      return false;
  return true;
}

}
