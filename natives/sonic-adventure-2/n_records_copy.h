#pragma once

#include "../sa2_hot_common.h"
#include "../../../generated/hot/n_82963590.h"

namespace sa2::hot::n_records_copy {

inline void Native(PPCContext& ctx, uint8_t* base) {
  const uint64_t r3 = ctx.r3.u64, r4 = ctx.r4.u64, r5 = ctx.r5.u64;
  if (uint32_t(r4) == 0 || int32_t(uint32_t(r5)) <= 0) {
    ctx.r8.u64 = r4;
    return;
  }
  const uint32_t n = uint32_t(r5);
  const uint64_t bytes = 24ull * n;
  const uint64_t src = uint32_t(r4), dst = uint64_t(uint32_t(r3)) + 4;
  const bool wraps = src + bytes > 0x100000000ull || dst + bytes > 0x100000000ull;
  const bool overlap = src < dst + bytes && dst < src + bytes;
  const bool phys = PhysOff(uint32_t(src)) != PhysOff(uint32_t(src + bytes - 1)) ||
                    PhysOff(uint32_t(dst)) != PhysOff(uint32_t(dst + bytes - 1));
  if (wraps || overlap || phys) {
    ::sa2::hot::n_82963590::Native(ctx, base);
    return;
  }
  std::memcpy(Raw(base, uint32_t(dst)), Raw(base, uint32_t(src)), size_t(bytes));
  Card(base, uint32_t(dst), uint32_t(bytes));
  const uint32_t last_word = Ld32(base, uint32_t(src + bytes - 4));
  const uint32_t count = __builtin_bswap32(uint32_t(r5));
  std::memcpy(Raw(base, uint32_t(r3)), &count, 4);
  Card(base, uint32_t(r3), 4);
  ctx.r6.u64 = r5 - n;
  ctx.r7.u64 = r3 + 4 + bytes;
  ctx.r8.u64 = r4 + bytes;
  ctx.r9.u64 = last_word;
  const uint64_t last_record = r3 + 4 + 24ull * (n - 1) - 4;
  ctx.r10.u64 = (last_record & 0xFFFFFFFF00000000ull) | uint32_t(uint32_t(last_record) + 24u);
}

}
