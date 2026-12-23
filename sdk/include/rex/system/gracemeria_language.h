#pragma once

#include <cstdint>
#include <string_view>

// Ace Combat 6's languages. The USA/Japan disc holds seven text slots; its program only ever picks 0 or 1.
namespace gracemeria::language {

// 0 Japanese, 1 English, 2 a second English, 3 German, 4 Italian, 5 French, 6 Spanish.
constexpr uint32_t kTextSlots = 7;

// The text slot for a console language (XGetLanguage's numbers); game_slot is the one the game picked.
constexpr uint32_t TextSlot(uint32_t console_language, uint32_t game_slot) {
  switch (console_language) {
    case 3:
      return 3;
    case 4:
      return 5;
    case 5:
      return 6;
    case 6:
      return 4;
    default:
      return game_slot;
  }
}

// The DATA.TBL file with a slot's menu text and fonts.
constexpr uint32_t MenuTextFile(uint32_t slot) {
  return (slot < kTextSlots ? slot : 1) + 2;
}

constexpr bool RegionIsJapan(std::string_view region) {
  constexpr std::string_view kJapan = "japan";
  if (region.size() != kJapan.size())
    return false;
  for (size_t i = 0; i < kJapan.size(); ++i)
    if ((region[i] | 0x20) != kJapan[i])
      return false;
  return true;
}

}
