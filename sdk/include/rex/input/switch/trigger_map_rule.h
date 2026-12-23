#pragma once

#include <algorithm>
#include <cstdint>

namespace rex::input::nx {

struct TriggerButtons {
  uint64_t zl, zr;      // the bits of ZL and ZR
  uint64_t held;        // the buttons the game may see
  uint64_t hidden;      // buttons kept from the game (a menu combo, the controller applet)
  uint8_t left, right;  // the travel of ZL and ZR
};

// One Xbox trigger's value for the Switch buttons assigned to it: ZL and ZR give their travel, any other button the
// whole trigger.
constexpr uint8_t MapTrigger(uint64_t assigned, const TriggerButtons& b) {
  if (b.held & assigned & ~(b.zl | b.zr)) return 0xFF;
  const uint64_t seen = assigned & ~b.hidden;
  return std::max<uint8_t>((seen & b.zl) ? b.left : 0, (seen & b.zr) ? b.right : 0);
}

}
