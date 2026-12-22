#pragma once

#include <cstdint>

#include <rex/memory.h>
#include <rex/ppc/context.h>

namespace rex::kernel::levels {

inline constexpr uint32_t kPcrIrql = 0x18;
inline constexpr uint8_t kDispatchLevel = 2;

[[gnu::always_inline]] inline void RaiseToDispatch(PPCContext& ctx, uint8_t* base) {
  uint8_t* const irql = rex::memory::GuestPtr<uint8_t*>(base, ctx.r13.u32 + kPcrIrql);
  const uint8_t old = *irql;
  *irql = kDispatchLevel;
  ctx.r3.u64 = old;
}

[[gnu::always_inline]] inline void Lower(PPCContext& ctx, uint8_t* base) {
  *rex::memory::GuestPtr<uint8_t*>(base, ctx.r13.u32 + kPcrIrql) = uint8_t(ctx.r3.u32);
}

}

#define tiny___imp__KeRaiseIrqlToDpcLevel ::rex::kernel::levels::RaiseToDispatch
#define tiny___imp__KfLowerIrql ::rex::kernel::levels::Lower
