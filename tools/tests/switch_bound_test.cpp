#include "rex/codegen/switch_bound.h"

#include <cstdio>
#include <vector>

using rex::codegen::switch_bound::straightLineSwitchBound;

namespace {

int failures = 0;

void Check(bool ok, const char *what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++failures;
  }
}

uint32_t cmplwi(int cr, int ra, int imm) { return (10u << 26) | (uint32_t(cr) << 23) | (uint32_t(ra) << 16) | (imm & 0xFFFF); }
uint32_t bc(int bo, int bi, int disp_bytes) { return (16u << 26) | (uint32_t(bo) << 21) | (uint32_t(bi) << 16) | (disp_bytes & 0xFFFC); }
uint32_t bgt(int cr, int disp) { return bc(12, cr * 4 + 1, disp); }
uint32_t ble(int cr, int disp) { return bc(4, cr * 4 + 1, disp); }
uint32_t blt(int cr, int disp) { return bc(12, cr * 4 + 0, disp); }
uint32_t bge(int cr, int disp) { return bc(4, cr * 4 + 0, disp); }
uint32_t mr(int ra, int rs) { return (31u << 26) | (uint32_t(rs) << 21) | (uint32_t(ra) << 16) | (uint32_t(rs) << 11) | (444u << 1); }
uint32_t clrlwi(int ra, int rs, int mb) { return (21u << 26) | (uint32_t(rs) << 21) | (uint32_t(ra) << 16) | (31u << 1) | (uint32_t(mb) << 6); }
uint32_t addi(int rt, int ra, int imm) { return (14u << 26) | (uint32_t(rt) << 21) | (uint32_t(ra) << 16) | (imm & 0xFFFF); }
uint32_t bl(int disp) { return (18u << 26) | (disp & 0x03FFFFFC) | 1u; }
uint32_t b(int disp) { return (18u << 26) | (disp & 0x03FFFFFC); }
const uint32_t nop = 0x60000000u;

uint32_t Bound(const std::vector<uint32_t> &w, int index_reg, uint32_t base = 0x1000) {
  auto read = [&](uint32_t addr, uint32_t &word) {
    if (addr < base || addr >= base + 4 * w.size())
      return false;
    word = w[(addr - base) / 4];
    return true;
  };
  return straightLineSwitchBound(read, base + 4 * uint32_t(w.size()), base, uint8_t(index_reg), 64);
}

}

int main() {
  Check(Bound({cmplwi(6, 10, 67), bgt(6, 0x100)}, 10) == 68, "cmplwi 67 / bgt: 68 cases");
  Check(Bound({cmplwi(7, 3, 5), bge(7, 0x100)}, 3) == 5, "cmplwi 5 / bge: 5 cases");
  Check(Bound({cmplwi(6, 10, 67), bgt(6, 0x100), mr(11, 10)}, 11) == 68, "bound follows mr");
  Check(Bound({clrlwi(11, 11, 29), addi(11, 0, 1), cmplwi(6, 10, 67), bgt(6, 0x100), mr(11, 10)}, 11) == 68,
        "a stale clrlwi before the reload is not the bound (68, not 8)");
  Check(Bound({cmplwi(6, 10, 67), bgt(6, 0x100), addi(10, 10, 1)}, 10) == 0, "the register rewritten after the bound: 0");
  Check(Bound({nop, clrlwi(4, 4, 29)}, 4) == 8, "clrlwi 29: 8 cases");
  Check(Bound({clrlwi(5, 4, 29), mr(6, 5)}, 6) == 8, "clrlwi then mr: 8 cases");
  Check(Bound({cmplwi(6, 10, 67), bgt(6, 0x100), bl(0x400)}, 10) == 0, "a call loses a bound on a volatile register");
  Check(Bound({cmplwi(6, 9, 67), bgt(6, 0x100)}, 10) == 0, "a compare of another register: 0");
  Check(Bound({nop, nop}, 3) == 0, "nothing: 0");
  Check(Bound({cmplwi(6, 10, 67), bgt(6, 0x100), b(0x200), nop}, 10) == 0, "the walk stops at an unconditional branch");

  const uint32_t rotlwi0 = (21u << 26) | (11u << 21) | (11u << 16) | (31u << 1);
  auto lwz = [](int rt, int ra, int d) { return (32u << 26) | (uint32_t(rt) << 21) | (uint32_t(ra) << 16) | (d & 0xFFFF); };
  auto stw = [](int rs, int ra, int d) { return (36u << 26) | (uint32_t(rs) << 21) | (uint32_t(ra) << 16) | (d & 0xFFFF); };
  auto lbzx = [](int rt, int ra, int rb) { return (31u << 26) | (uint32_t(rt) << 21) | (uint32_t(ra) << 16) | (uint32_t(rb) << 11) | (87u << 1); };
  Check(Bound({cmplwi(6, 11, 7), bgt(6, 0x100), rotlwi0}, 11) == 8, "Katamari sub_827F79B8: rotlwi r11,r11,0 keeps the index (8)");
  Check(Bound({lwz(11, 1, 104), cmplwi(6, 11, 13), bgt(6, 0x100), lwz(11, 1, 104)}, 11) == 14, "Kameo sub_82607008: the index loaded again (14)");
  Check(Bound({stw(11, 1, 104), lwz(11, 1, 104), stw(5, 1, 104), cmplwi(6, 11, 13), bgt(6, 0x100), lwz(11, 1, 104)}, 11) == 0,
        "a store between the two loads: 0");
  Check(Bound({lwz(11, 1, 104), cmplwi(6, 11, 13), bgt(6, 0x100), bl(0x400), lwz(11, 1, 104)}, 11) == 0, "a call between them: 0");
  Check(Bound({lwz(11, 3, 4), cmplwi(6, 11, 13), bgt(6, 0x100), addi(3, 3, 8), lwz(11, 3, 4)}, 11) == 0, "another address: 0");
  Check(Bound({lwz(11, 1, 104), cmplwi(6, 11, 13), bgt(6, 0x100), lwz(11, 1, 108)}, 11) == 0, "another offset: 0");
  Check(Bound({addi(31, 31, 1), lwz(11, 31, 0), cmplwi(6, 11, 8), bgt(6, -12), lbzx(0, 12, 11)}, 11) == 9,
        "Banjo sub_82CDC520: the default case continues the loop (9)");
  Check(Bound({lwz(11, 30, 4), cmplwi(6, 11, 7), bgt(6, -4)}, 11) == 8, "RR6 sub_82243DB8: the check branches to itself (8)");
  Check(Bound({cmplwi(6, 11, 7), addi(31, 31, 1), bgt(6, -4)}, 11) == 0, "the compare outside the loop: 0");
  Check(Bound({addi(31, 31, 1), cmplwi(6, 11, 7), addi(11, 11, 1), bgt(6, -12)}, 11) == 0, "the index written after the compare: 0");
  Check(Bound({cmplwi(6, 5, 1), bgt(6, 16), addi(31, 31, 1), cmplwi(6, 11, 7), bgt(6, -8)}, 11) == 0, "another way in after the loop: 0");
  Check(Bound({cmplwi(6, 11, 1), ble(6, 8), b(0x100), nop}, 11) == 2, "ble over the branch to the default case (2)");
  Check(Bound({cmplwi(6, 11, 2), blt(6, 8), b(0x100), nop}, 11) == 2, "blt over it (2)");
  Check(Bound({cmplwi(6, 11, 1), bgt(6, 8), b(0x100), nop}, 11) == 0, "bgt over it is no upper limit: 0");
  Check(Bound({nop, cmplwi(6, 11, 1), ble(6, 8), b(-12), nop}, 11) == 2, "the default case goes back to the loop (2)");
  Check(Bound({cmplwi(6, 11, 1), ble(6, 8), b(8), nop, nop}, 11) == 0, "both ways reach the bctr: 0");
  {
    bool from_compare = false;
    std::vector<uint32_t> w = {clrlwi(4, 4, 29), nop};
    auto read = [&](uint32_t addr, uint32_t &word) {
      if (addr < 0x1000 || addr >= 0x1000 + 4 * w.size())
        return false;
      word = w[(addr - 0x1000) / 4];
      return true;
    };
    Check(straightLineSwitchBound(read, 0x1008, 0x1000, 4, 64, &from_compare) == 8 && !from_compare, "a mask's bound says so");
    w = {cmplwi(6, 4, 7), bgt(6, 0x100)};
    Check(straightLineSwitchBound(read, 0x1008, 0x1000, 4, 64, &from_compare) == 8 && from_compare, "a compare's bound says so");
  }

  if (failures)
    return 1;
  std::printf("switch_bound: all pass\n");
  return 0;
}
