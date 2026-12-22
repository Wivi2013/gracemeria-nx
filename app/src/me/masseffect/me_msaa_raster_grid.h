#pragma once
#include <cstdint>

namespace me::native {

struct MsaaRasterGrid {
  bool valid;
  uint32_t grid_x;
  uint32_t grid_y;
};

constexpr MsaaRasterGrid GetMsaaRasterGrid(bool enabled, uint32_t msaa, bool depth_only) {
  if (msaa > 2) return {false, 0, 0};
  return {true, enabled && depth_only && msaa == 2 ? 2u : 1u, 1u};
}

}
