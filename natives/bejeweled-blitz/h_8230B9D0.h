#pragma once

#include "renut_engine/gpu/banjo_renut_select.h"

namespace bejeweledblitz::hot::h_8230B9D0 {

inline void Native(PPCContext& ctx, uint8_t* base) {
  constexpr uint32_t kRenderTargets = 0x3148;
  if (!::banjo::renut_gpu::Active()) [[unlikely]] {
    n_8230B9D0::Native(ctx, base);
    return;
  }
  const uint32_t self = ctx.r3.u32;
  const uint32_t device = REX_LOAD_D_U32(self, 364);
  const uint32_t surface = device ? REX_LOAD_D_U32(device, kRenderTargets) : 0u;
  if (!surface || REX_LOAD_D_U32(surface, 4) == 0) [[unlikely]] {
    n_8230B9D0::Native(ctx, base);
    return;
  }
  PPCRegister l_r1 = ctx.r1;
  const uint32_t ea = -128 + l_r1.u32;
  REX_CHAIN_STORE(REX_STORE_U32(ea, l_r1.u32));
  l_r1.u32 = ea;
  l_r1.s64 = l_r1.s64 + 128;
  const uint32_t changed = surface != REX_LOAD_D_U32(self, 288) ? 1u : 0u;
  ctx.r12.u64 = ctx.lr;
  ctx.r4.s64 = 0;
  ctx.r10.s64 = int64_t(uint64_t(surface)) + -1;
  ctx.r11.u64 = changed;
  ctx.r3.u64 = changed;
  ctx.r1 = l_r1;
  ctx.lr = 0x8230BA58;
}

}
