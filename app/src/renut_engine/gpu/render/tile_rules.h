#pragma once

#include <cstdint>

namespace renut::gpu {

constexpr bool TileWindowCoords(bool one_tile, bool screen_wide, bool key_on, uint32_t vte) {
  return one_tile && !screen_wide && key_on && (vte & 0x0Fu) == 0;
}

}
