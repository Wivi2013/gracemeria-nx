#pragma once

#include <algorithm>
#include <cstdint>
#include <map>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rex::codegen::switch_bound {

struct RegWrites {
  uint32_t gpr = 0;
  uint8_t cr = 0;
};

constexpr uint32_t kCallClobberedGprs = 0x00001FF9;

inline RegWrites regWrites(uint32_t w) {
  RegWrites r;
  const uint32_t op = w >> 26, rt = (w >> 21) & 31, ra = (w >> 16) & 31;
  const uint32_t xo = (w >> 1) & 0x3FF, xo9 = (w >> 1) & 0x1FF;
  const bool rc = w & 1;
  auto gpr = [&](uint32_t reg) { r.gpr |= 1u << reg; };
  auto call = [&]() {
    r.gpr |= kCallClobberedGprs;
    r.cr = 0xFF;
  };
  switch (op) {
    case 18:
    case 16:
      if (w & 1)
        call();
      return r;
    case 17:
      call();
      return r;
    case 19:
      if ((xo == 16 || xo == 528) && (w & 1))
        call();
      else if (xo == 0 || xo == 33 || xo == 129 || xo == 193 || xo == 225 || xo == 257 || xo == 289 ||
               xo == 417 || xo == 449)
        r.cr = 1u << (rt >> 2);
      return r;
    case 7: case 8: case 12: case 14: case 15:
      gpr(rt);
      return r;
    case 13:
      gpr(rt);
      r.cr = 1;
      return r;
    case 24: case 25: case 26: case 27:
      if (w != 0x60000000)
        gpr(ra);
      return r;
    case 28: case 29:
      gpr(ra);
      r.cr = 1;
      return r;
    case 20: case 21: case 23: case 30:
      gpr(ra);
      if (rc)
        r.cr = 1;
      return r;
    case 10: case 11:
      r.cr = 1u << (rt >> 2);
      return r;
    case 32: case 34: case 40: case 42:
      gpr(rt);
      return r;
    case 33: case 35: case 41: case 43:
      gpr(rt);
      gpr(ra);
      return r;
    case 46:
      r.gpr |= ~0u << rt;
      return r;
    case 58:
      gpr(rt);
      if ((w & 3) == 1)
        gpr(ra);
      return r;
    case 37: case 39: case 45: case 49: case 51: case 53: case 55:
      gpr(ra);
      return r;
    case 62:
      if ((w & 3) == 1)
        gpr(ra);
      return r;
    case 2: case 3: case 4: case 36: case 38: case 44: case 47: case 48: case 50: case 52: case 54: case 59:
    case 63:
      return r;
    case 31:
      break;
    default:
      gpr(rt);
      gpr(ra);
      return r;
  }
  switch (xo) {
    case 467:
    case 4: case 68:
    case 86: case 278: case 246: case 54: case 1014: case 982: case 470:
    case 151: case 215: case 407: case 149: case 662: case 918: case 660:
    case 663: case 727: case 983: case 919:
    case 103: case 359: case 519: case 551: case 7: case 39: case 71: case 6: case 38:
    case 231: case 487: case 647: case 679: case 135: case 167: case 199:
    case 535: case 599:
    case 598: case 854:
      return r;
    case 0: case 32:
    case 512:
      r.cr = 1u << (rt >> 2);
      return r;
    case 144:
      r.cr = 0xFF;
      return r;
    case 150: case 214:
      r.cr = 1;
      return r;
    case 183: case 247: case 439: case 181: case 695: case 759: case 567: case 631:
      gpr(ra);
      return r;
    case 23: case 87: case 279: case 343: case 21: case 341: case 20: case 84: case 534: case 790: case 532:
    case 339: case 371: case 19: case 83:
      gpr(rt);
      return r;
    case 55: case 119: case 311: case 375: case 53: case 373:
      gpr(rt);
      gpr(ra);
      return r;
    case 28: case 60: case 124: case 284: case 316: case 412: case 444: case 476:
    case 24: case 536: case 792: case 824: case 27: case 539: case 794:
    case 954: case 922: case 986: case 26: case 58:
      gpr(ra);
      if (rc)
        r.cr = 1;
      return r;
    default:
      break;
  }
  if (((w >> 2) & 0x1FF) == 413) {
    gpr(ra);
    if (rc)
      r.cr = 1;
    return r;
  }
  switch (xo9) {
    case 266: case 40: case 104: case 235: case 491: case 459: case 138: case 202: case 136: case 10:
    case 8: case 75: case 11: case 234: case 200: case 232: case 233: case 457: case 489: case 73: case 9:
      gpr(rt);
      if (rc)
        r.cr = 1;
      return r;
    default:
      break;
  }
  gpr(rt);
  gpr(ra);
  return r;
}

inline bool keepsRegister(uint32_t w) {
  const uint32_t op = w >> 26, rs = (w >> 21) & 31, ra = (w >> 16) & 31, rb = (w >> 11) & 31, xo = (w >> 1) & 0x3FF;
  if (op == 21)
    return rs == ra && (w & 0xFFFE) == 0x003E;
  return op == 31 && (xo == 444 || xo == 28) && rs == ra && rb == ra;
}

struct PureWrite {
  uint8_t rd = 0;
  uint8_t reads = 0;
  bool ra_zero = false;
  bool load = false;
};
inline bool pureWrite(uint32_t w, PureWrite& p) {
  const uint32_t op = w >> 26, rt = (w >> 21) & 31, ra = (w >> 16) & 31, xo = (w >> 1) & 0x3FF;
  switch (op) {
    case 14: case 15:
      p = {uint8_t(rt), 2, true, false};
      return true;
    case 7:
      p = {uint8_t(rt), 2, false, false};
      return true;
    case 21: case 24: case 25: case 26: case 27: case 28: case 29:
      p = {uint8_t(ra), 1, false, false};
      return true;
    case 32: case 34: case 40: case 42:
      p = {uint8_t(rt), 2, true, true};
      return true;
    case 31:
      break;
    default:
      return false;
  }
  switch (xo) {
    case 23: case 87: case 279: case 343:
      p = {uint8_t(rt), 6, true, true};
      return true;
    case 266: case 40: case 235:
      p = {uint8_t(rt), 6, false, false};
      return true;
    case 28: case 444: case 316: case 24: case 536:
      p = {uint8_t(ra), 5, false, false};
      return true;
    case 954: case 922: case 26:
      p = {uint8_t(ra), 1, false, false};
      return true;
    default:
      return false;
  }
}

inline bool mayWriteMemory(uint32_t w) {
  const uint32_t op = w >> 26, xo = (w >> 1) & 0x3FF;
  switch (op) {
    case 7: case 8: case 10: case 11: case 12: case 13: case 14: case 15: case 20: case 21: case 23: case 24: case 25:
    case 26: case 27: case 28: case 29: case 30:
    case 32: case 33: case 34: case 35: case 40: case 41: case 42: case 43: case 46: case 58:
    case 48: case 49: case 50: case 51: case 59: case 63:
      return false;
    case 16: case 18: case 19:
      return (w & 1) && !(op == 19 && xo != 16 && xo != 528);
    case 31:
      break;
    default:
      return true;
  }
  PureWrite p;
  if (pureWrite(w, p))
    return false;
  switch (xo) {
    case 0: case 32: case 467: case 339: case 371: case 19: case 144: case 512: case 4: case 68:
    case 21: case 20: case 84: case 534: case 790: case 341: case 535: case 599: case 598: case 854:
    case 86: case 278: case 246: case 54: case 982: case 60: case 124: case 284: case 412: case 476: case 792: case 824:
    case 27: case 539: case 794: case 986: case 58: case 104: case 138: case 202: case 136: case 10: case 8: case 75:
    case 11: case 234: case 200: case 232: case 233: case 457: case 489: case 459: case 491: case 73: case 9:
      return false;
    default:
      return true;
  }
}

inline bool isUnconditionalTransfer(uint32_t w) {
  const uint32_t op = w >> 26;
  if (w & 1)
    return false;
  if (op == 18)
    return true;
  const uint32_t bo = (w >> 21) & 31;
  if (op == 16 || (op == 19 && (((w >> 1) & 0x3FF) == 16 || ((w >> 1) & 0x3FF) == 528)))
    return (bo & 0x14) == 0x14;
  return false;
}

template <typename ReadWord>
uint32_t straightLineSwitchBound(ReadWord&& read, uint32_t bctr, uint32_t lower_bound, uint8_t index_reg, int limit,
                                 bool* from_compare = nullptr) {
  if (from_compare)
    *from_compare = false;
  auto branch_target = [](uint32_t addr, uint32_t w) {
    const uint32_t sign = (w >> 26) == 18 ? 0x02000000u : 0x8000u;
    const uint32_t disp = w & ((sign << 1) - 4);
    const uint32_t offset = (disp & sign) ? disp - (sign << 1) : disp;
    return (w & 2) ? offset : addr + offset;
  };
  std::vector<std::pair<uint32_t, uint32_t>> run;
  for (uint32_t addr = bctr; static_cast<int>(run.size()) < limit && addr >= lower_bound + 4;) {
    addr -= 4;
    uint32_t w = 0;
    if (!read(addr, w))
      break;
    if (isUnconditionalTransfer(w)) {
      uint32_t before = 0;
      const uint32_t out = (w >> 26) == 18 ? branch_target(addr, w) : bctr;
      if ((w >> 26) != 18 || (out > addr - 4 && out <= bctr) || addr < lower_bound + 4 || !read(addr - 4, before) ||
          (before >> 26) != 16 || (before & 1) || branch_target(addr - 4, before) != addr + 4)
        break;
    }
    run.emplace_back(addr, w);
  }
  std::reverse(run.begin(), run.end());
  if (run.empty())
    return 0;
  const uint32_t run_start = run.front().first;

  struct CrDef {
    bool cmpl = false;
    uint32_t value = 0;
    uint32_t imm = 0;
    uint32_t reg = 0;
    uint32_t addr = 0;
    bool operator==(const CrDef& o) const { return cmpl == o.cmpl && value == o.value && imm == o.imm; }
  };
  struct Bound {
    uint32_t cases = 0;
    bool compare = false;
  };
  using Expr = std::tuple<uint32_t, uint32_t, uint32_t, uint32_t, uint32_t>;
  struct State {
    uint32_t value[32];
    CrDef cr[8];
    std::unordered_map<uint32_t, Bound> bound;
    uint32_t memory = 0;
    std::map<Expr, uint32_t> expr;
  };
  State st;
  uint32_t next_value = 32;
  for (uint32_t i = 0; i < 32; ++i)
    st.value[i] = i;
  std::unordered_map<uint32_t, std::vector<State>> pending;

  auto add_bound = [&](uint32_t v, uint32_t cases, bool compare) {
    auto it = st.bound.find(v);
    if (it == st.bound.end() || cases < it->second.cases || (cases == it->second.cases && compare))
      st.bound[v] = {cases, compare};
  };
  auto limit_of = [&](uint32_t w, const CrDef& c, bool taken) -> uint32_t {
    const uint32_t bo = (w >> 21) & 31, bi = (w >> 16) & 31;
    if ((bo & 0x10) || !(bo & 0x04) || !c.cmpl)
      return 0;
    const bool set = ((bo & 0x08) != 0) == taken;
    if ((bi & 3) == 1 && !set)
      return c.imm + 1;
    if ((bi & 3) == 0 && set)
      return c.imm;
    return 0;
  };

  auto loop_back = [&](uint32_t target, uint32_t w, bool taken) {
    const CrDef check = st.cr[((w >> 16) & 31) >> 2];
    const uint32_t cases =
        check.cmpl && check.addr >= target && st.value[check.reg] == check.value && pending.empty()
            ? limit_of(w, check, taken)
            : 0;
    for (uint32_t g = 0; g < 32; ++g)
      st.value[g] = next_value++;
    for (auto& c : st.cr)
      c = {};
    st.bound.clear();
    st.expr.clear();
    st.memory = next_value++;
    pending.clear();
    if (cases)
      add_bound(st.value[check.reg], cases, true);
  };

  for (size_t at = 0; at < run.size(); ++at) {
    const uint32_t addr = run[at].first, w = run[at].second;
    if (auto it = pending.find(addr); it != pending.end()) {
      for (const State& other : it->second) {
        for (uint32_t g = 0; g < 32; ++g)
          if (st.value[g] != other.value[g])
            st.value[g] = next_value++;
        for (uint32_t f = 0; f < 8; ++f)
          if (!(st.cr[f] == other.cr[f]))
            st.cr[f] = {};
        std::unordered_map<uint32_t, Bound> both;
        for (const auto& [v, b] : st.bound)
          if (auto o = other.bound.find(v); o != other.bound.end())
            both[v] = {std::max(b.cases, o->second.cases), b.compare && o->second.compare};
        st.bound = std::move(both);
        if (st.memory != other.memory)
          st.memory = next_value++;
        std::erase_if(st.expr, [&](const auto& e) {
          auto o = other.expr.find(e.first);
          return o == other.expr.end() || o->second != e.second;
        });
      }
      pending.erase(it);
    }
    const uint32_t op = w >> 26, rt = (w >> 21) & 31, ra = (w >> 16) & 31, rb = (w >> 11) & 31;
    const uint32_t xo = (w >> 1) & 0x3FF;
    if (op == 18 && !(w & 1))
      continue;
    if (op == 16 && !(w & 1)) {
      const uint32_t target = branch_target(addr, w);
      if (target == addr + 8 && at + 1 < run.size() && isUnconditionalTransfer(run[at + 1].second)) {
        const uint32_t out = branch_target(addr + 4, run[at + 1].second);
        const CrDef& c = st.cr[ra >> 2];
        if (out >= run_start && out <= addr)
          loop_back(out, w, true);
        else if (const uint32_t cases = limit_of(w, c, true))
          add_bound(c.value, cases, true);
        continue;
      }
      if (target >= run_start && target <= bctr) {
        if (target <= addr) {
          loop_back(target, w, false);
          continue;
        }
        pending[target].push_back(st);
        continue;
      }
    }
    if ((op == 16 || (op == 19 && xo == 16)) && !(w & 1)) {
      const CrDef& c = st.cr[ra >> 2];
      if (const uint32_t cases = limit_of(w, c, false))
        add_bound(c.value, cases, true);
      continue;
    }
    if (op == 10 && !((w >> 21) & 1)) {
      st.cr[rt >> 2] = {true, st.value[ra], w & 0xFFFF, ra, addr};
      continue;
    }
    if (op == 31 && xo == 444 && rt == rb) {
      st.value[ra] = st.value[rt];
      if (w & 1)
        st.cr[0] = {};
      continue;
    }
    const RegWrites writes = regWrites(w);
    for (uint32_t f = 0; f < 8; ++f)
      if (writes.cr & (1u << f))
        st.cr[f] = {};
    if (keepsRegister(w))
      continue;
    PureWrite pure;
    const bool is_pure = pureWrite(w, pure);
    Expr expr;
    if (is_pure) {
      const uint32_t fields = op == 31 ? 0xFC0007FFu : 0xFC00FFFFu;
      const uint32_t none = ~0u;
      expr = {w & fields, (pure.reads & 1) ? st.value[rt] : none,
              (pure.reads & 2) ? ((pure.ra_zero && !ra) ? none - 1 : st.value[ra]) : none,
              (pure.reads & 4) ? st.value[rb] : none, pure.load ? st.memory : none};
    }
    for (uint32_t g = 0; g < 32; ++g)
      if (writes.gpr & (1u << g))
        st.value[g] = next_value++;
    if (is_pure) {
      auto [it, added] = st.expr.try_emplace(expr, st.value[pure.rd]);
      if (!added)
        st.value[pure.rd] = it->second;
    } else if (mayWriteMemory(w)) {
      st.memory = next_value++;
    }
    const uint32_t sh = (w >> 11) & 31, mb = (w >> 6) & 31, me = (w >> 1) & 31;
    if (op == 21 && sh == 0 && me == 31 && mb > 0)
      add_bound(st.value[ra], 1u << (32 - mb), false);
    if (op == 28 && ((w & 0xFFFF) & ((w & 0xFFFF) + 1)) == 0)
      add_bound(st.value[ra], (w & 0xFFFF) + 1, false);
  }
  if (!pending.empty())
    return 0;
  auto it = st.bound.find(st.value[index_reg & 31]);
  if (it == st.bound.end())
    return 0;
  if (from_compare)
    *from_compare = it->second.compare;
  return it->second.cases;
}

}
