#pragma once

#include "../sa2_hot_common.h"
#include "../../../generated/hot/n_82141700.h"

namespace sa2::hot::n_store_slot {

inline void Native(PPCContext& ctx, uint8_t* base) {
  const uint32_t sel = ctx.r5.u32;
  if (sel > 24) [[unlikely]] {
    ::sa2::hot::n_82141700::Native(ctx, base);
    return;
  }
  if (sel & 3) return;
  static constexpr uint16_t kOffset[7] = {1580, 1584, 1588, 1592, 1572, 1568, 1576};
  const uint32_t a = ctx.r3.u32 + kOffset[sel >> 2];
  const uint32_t v = __builtin_bswap32(ctx.r4.u32);
  std::memcpy(Raw(base, a), &v, 4);
  Card(base, a, 4);
}

}
