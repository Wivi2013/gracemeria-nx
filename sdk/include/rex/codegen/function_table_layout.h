#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace rex::codegen {

struct TableModule {
  uint32_t image_base = 0;
  uint32_t image_end = 0;
  uint32_t table_size = 0;
};

struct TablePlacement {
  std::vector<uint32_t> base;
  size_t failed = SIZE_MAX;
  uint64_t failed_base = 0;
};

constexpr uint64_t kFunctionTableLimit = 0x90000000ull;

inline TablePlacement PlaceFunctionTables(const std::vector<TableModule>& modules) {
  TablePlacement out;
  out.base.assign(modules.size(), 0);
  auto overlaps_image = [&](size_t self, uint64_t start, uint64_t end) {
    for (size_t j = 0; j < modules.size(); ++j) {
      if (j != self && start < modules[j].image_end && end > modules[j].image_base) return true;
    }
    return false;
  };
  std::vector<bool> moved(modules.size(), false);
  uint64_t high = 0;
  for (size_t i = 0; i < modules.size(); ++i) {
    const uint64_t table_end = uint64_t(modules[i].image_end) + modules[i].table_size;
    moved[i] = overlaps_image(i, modules[i].image_end, table_end);
    high = std::max<uint64_t>(high, moved[i] ? modules[i].image_end : table_end);
  }
  for (size_t i = 0; i < modules.size(); ++i) {
    if (!moved[i]) continue;
    const uint64_t base = (high + 0xFFFF) & ~uint64_t(0xFFFF);
    const uint64_t end = base + modules[i].table_size;
    if (end > kFunctionTableLimit || overlaps_image(i, base, end)) {
      out.failed = i;
      out.failed_base = base;
      return out;
    }
    out.base[i] = static_cast<uint32_t>(base);
    high = end;
  }
  return out;
}

}
