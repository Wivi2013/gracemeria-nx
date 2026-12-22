#pragma once

#include <string>

namespace rex::filesystem {

inline const std::string& CacheIdKey(bool absolute_on, const std::string& relative, const std::string& absolute) {
  return absolute_on && !absolute.empty() ? absolute : relative;
}

}
