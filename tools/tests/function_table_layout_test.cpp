#include "rex/codegen/function_table_layout.h"

#include <cstdint>
#include <cstdio>

using namespace rex::codegen;

namespace {

int failures = 0;

void Check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++failures;
  }
}

uint32_t TableSize(uint32_t code_size) { return (code_size + 0x10000u) * 2u; }

}

int main() {
  {
    TablePlacement p = PlaceFunctionTables({{0x82000000u, 0x82200000u, TableSize(0x100000u)}});
    Check(p.failed == SIZE_MAX && p.base.size() == 1 && p.base[0] == 0, "one module: its table stays");
  }
  {
    TablePlacement p = PlaceFunctionTables({});
    Check(p.failed == SIZE_MAX && p.base.empty(), "no module: nothing");
  }
  {
    TablePlacement p = PlaceFunctionTables({{0x82000000u, 0x82200000u, TableSize(0x100000u)},
                                           {0x84000000u, 0x84200000u, TableSize(0x100000u)}});
    Check(p.failed == SIZE_MAX && p.base[0] == 0 && p.base[1] == 0, "far apart: both stay");
  }
  {
    const uint32_t main_table = TableSize(0x119748u);
    const uint32_t game_table = TableSize(0x164318Cu);
    TablePlacement p = PlaceFunctionTables({{0x82000000u, 0x821C0000u, main_table + 0x110000u},
                                           {0x82300000u, 0x83EC0000u, game_table},
                                           {0x88000000u, 0x880B0000u, TableSize(0x5E86Cu)}});
    Check(p.failed == SIZE_MAX, "FIFA Street: placed");
    Check(p.base[0] != 0 && (p.base[0] & 0xFFFFu) == 0, "the launcher's table moved, 64 KB aligned");
    Check(p.base[1] == 0, "the game module's own table stays");
    Check(p.base[2] == 0, "the third module's own table stays");
    const uint64_t game_end = uint64_t(0x83EC0000u) + game_table;
    Check(p.base[0] >= 0x880B0000u + TableSize(0x5E86Cu) || p.base[0] >= game_end,
          "past every image and every table that stays");
  }
  {
    TablePlacement p = PlaceFunctionTables({{0x82000000u, 0x82100000u, 0x300000u},
                                           {0x82200000u, 0x82300000u, 0x300000u},
                                           {0x82400000u, 0x82500000u, 0x10000u}});
    Check(p.failed == SIZE_MAX, "two moved: placed");
    Check(p.base[0] != 0 && p.base[1] != 0 && p.base[2] == 0, "the two that run into images move, the third stays");
    const uint64_t a0 = p.base[0], a1 = p.base[1];
    Check(a0 + 0x300000u <= a1 || a1 + 0x300000u <= a0, "the two moved tables do not overlap");
    Check((a0 & 0xFFFFu) == 0 && (a1 & 0xFFFFu) == 0, "both 64 KB aligned");
  }
  {
    TablePlacement p = PlaceFunctionTables({{0x82000000u, 0x82100000u, 0x300000u},
                                           {0x82200000u, 0x8FFF0000u, 0x300000u}});
    Check(p.failed == 0, "no room before 0x90000000: the first module is the failed one");
  }
  {
    TablePlacement p = PlaceFunctionTables({{0x82000000u, 0x82100000u, 0x300000u},
                                           {0x82200000u, 0x82300000u, 0x10000u},
                                           {0x82300000u, 0x90000000u - 0x1000u, 0x10000u}});
    Check(p.failed != SIZE_MAX || (p.base[0] != 0 && p.base[0] >= 0x90000000u - 0x1000u), "an image in the way: failed or past it");
  }
  if (failures == 0) std::printf("all pass\n");
  return failures ? 1 : 0;
}
