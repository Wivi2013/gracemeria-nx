#pragma once

#include <cstdint>

// Tables in the game's read-only data, which are at other addresses on another disc. main.cpp sets them: it is compiled
// with the player's own game, the renderer is not (tools/editions).
extern "C" const uint32_t gracemeria_format_table_address;
extern "C" const uint32_t gracemeria_full_viewport_address;
