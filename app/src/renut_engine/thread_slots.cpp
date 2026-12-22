#include <rex/hook.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xthread.h>
#include <rex/types.h>

#include <cstdint>

#include "renut_engine/renut_logging.h"

REX_EXTERN(__imp__sub_8220F350);

namespace {

constexpr uint32_t kTableVa = 0x82E0BAD0;
constexpr uint32_t kEntrySize = 12;
constexpr uint32_t kEntryHandleOffset = 0;
constexpr uint32_t kEntryThreadIdOffset = 4;
constexpr uint32_t kEntryCount = 27;
constexpr uint32_t kFirstSharedEntry = 6;
constexpr uint32_t kNoSlot = 27;
constexpr uint32_t kFreeThreadId = 0xFFFFFFFF;

uint32_t Load32(const uint8_t *base, uint32_t va) {
  return rex::byte_swap(*reinterpret_cast<const uint32_t *>(base + va));
}

void Store32(uint8_t *base, uint32_t va, uint32_t value) {
  *reinterpret_cast<uint32_t *>(base + va) = rex::byte_swap(value);
}

uint32_t FreeExitedThreads(uint8_t *base) {
  uint32_t freed = 0;
  for (uint32_t i = kFirstSharedEntry; i < kEntryCount; ++i) {
    const uint32_t entry = kTableVa + i * kEntrySize;
    const uint32_t thread_id = Load32(base, entry + kEntryThreadIdOffset);
    if (thread_id == kFreeThreadId)
      continue;
    const auto thread = REX_KERNEL_STATE()->GetThreadByID(thread_id);
    if (thread && thread->is_running())
      continue;
    Store32(base, entry + kEntryHandleOffset, 0);
    Store32(base, entry + kEntryThreadIdOffset, kFreeThreadId);
    ++freed;
  }
  return freed;
}

}

REX_HOOK_RAW(sub_8220F350) {
  const uint32_t thread_id = ctx.r3.u32;
  __imp__sub_8220F350(ctx, base);
  if (ctx.r3.u32 != kNoSlot)
    return;
  const uint32_t freed = FreeExitedThreads(base);
  RNUT_INFO("Threads: the game's thread table was full; {} entries of exited threads freed",
            freed);
  if (!freed)
    return;
  ctx.r3.u64 = thread_id;
  __imp__sub_8220F350(ctx, base);
}
