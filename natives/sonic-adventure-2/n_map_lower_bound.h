#pragma once

#include "../sa2_hot_common.h"

namespace sa2::hot::n_map_lower_bound {

inline uint8_t Ld8(const uint8_t* base, uint32_t a) { return *Raw(base, a); }
inline void St32(uint8_t* base, uint32_t a, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(Raw(base, a), &v, 4);
}

inline void Native(PPCContext& ctx, uint8_t* base) {
  const uint32_t r1 = ctx.r1.u32, r3 = ctx.r3.u32, r4 = ctx.r4.u32, r5 = ctx.r5.u32;
  const uint32_t head = Ld32(base, r4 + 4);
  uint32_t cand = head;
  uint32_t node = Ld32(base, head + 4);
  uint32_t r9 = Ld8(base, node + 33);
  uint32_t r8 = ctx.r8.u32;
  bool r8_set = false;
  if (r9 == 0) {
    const uint32_t key = Ld32(base, r5);
    r9 = key;
    uint32_t nil;
    do {
      const uint32_t nkey = Ld32(base, node + 12);
      const uint32_t left = Ld32(base, node + 0);
      const uint32_t right = Ld32(base, node + 8);
      const bool go_right = nkey < key;
      cand = go_right ? cand : node;
      node = go_right ? right : left;
      nil = Ld8(base, node + 33);
    } while (nil == 0);
    r8 = nil;
    r8_set = true;
  }
  const uint32_t head2 = Ld32(base, r4 + 4);
  St32(base, r1 - 16, cand);
  if (cand != head2) {
    r9 = Ld32(base, r5);
    r8 = Ld32(base, cand + 12);
    r8_set = true;
    if (!(r9 < r8)) {
      St32(base, r3, cand);
      Card(base, r3, 4);
      ctx.r10.u64 = cand;
      ctx.r9.u64 = r9;
      ctx.r8.u64 = r8;
      return;
    }
  }
  St32(base, r1 - 12, head2);
  St32(base, r3, head2);
  Card(base, r3, 4);
  ctx.r10.u64 = cand;
  ctx.r9.u64 = r9;
  if (r8_set) ctx.r8.u64 = r8;
}

}
