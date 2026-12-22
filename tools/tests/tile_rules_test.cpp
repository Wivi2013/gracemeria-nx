#include "renut_engine/gpu/render/tile_rules.h"

#include <cstdio>

using renut::gpu::TileWindowCoords;

namespace {

int failures = 0;

void Check(bool ok, const char *what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++failures;
  }
}

}

int main() {
  Check(TileWindowCoords(true, false, true, 0x00), "transform off: screen coordinates");
  Check(TileWindowCoords(true, false, true, 0x30 | 0x100 | 0x200), "z bits and the format bits do not matter");
  bool any_on = true;
  for (uint32_t bits = 1; bits < 16; ++bits)
    any_on = any_on && !TileWindowCoords(true, false, true, bits);
  Check(any_on, "any of x / y scale or offset on: not by this rule");
  Check(!TileWindowCoords(false, false, true, 0), "not one tile");
  Check(!TileWindowCoords(true, true, true, 0), "already screen-wide");
  Check(!TileWindowCoords(true, false, false, 0), "the key off");
  if (failures) {
    std::printf("tile_rules: %d failed\n", failures);
    return 1;
  }
  std::printf("tile_rules: all pass\n");
  return 0;
}
