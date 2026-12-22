#include <rex/hook.h>
#include <rex/types.h>

#include <cstdint>

#include <cstring>

#include "renut_engine/renut_logging.h"

REX_EXTERN(__imp__sub_822EDC90);
REX_EXTERN(__imp__sub_822DA088);

namespace {

constexpr uint32_t kEnvMapPool = 0x82E1B754;
constexpr uint32_t kPoolFree = 12;
constexpr uint32_t kGameCount = 1024;
constexpr uint32_t kEntrySize = 76;
constexpr uint32_t kCount = 4096;
constexpr uint32_t kLowWater = 256;

bool g_warned = false;

uint32_t Load32(const uint8_t *base, uint32_t va) {
  uint32_t v;
  std::memcpy(&v, base + va, 4);
  return rex::byte_swap(v);
}

}

REX_HOOK_RAW(sub_822EDC90) {
  if (ctx.r3.u32 == kGameCount && ctx.r4.u32 == kEntrySize) {
    ctx.r3.u64 = kCount;
    RNUT_INFO("Shared environment maps: room for {} (the game's {})", kCount, kGameCount);
  }
  __imp__sub_822EDC90(ctx, base);
}

REX_HOOK_RAW(sub_822DA088) {
  __imp__sub_822DA088(ctx, base);
  const uint32_t pool = Load32(base, kEnvMapPool);
  if (!pool)
    return;
  const uint32_t free = Load32(base, pool + kPoolFree);
  if (free < kLowWater && !g_warned) {
    g_warned = true;
    RNUT_WARN("Shared environment maps: only {} of {} left", free, kCount);
  }
}
