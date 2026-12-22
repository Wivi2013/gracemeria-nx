#pragma once

REX_EXTERN(__imp__sub_82531F88);

namespace bejeweled3::hot::h_8255EF98 {

template <bool kLog>
inline void Body(PPCContext& ctx, uint8_t* base) {
  REX_FUNC_PROLOGUE();
  const PPCRegister r31 = ctx.r3, r30 = ctx.r4, r29 = ctx.r5, r28 = ctx.r6;
  const uint64_t lr = ctx.lr;
  PPCRegister r1 = ctx.r1;
  const uint32_t ea = -128 + r1.u32;
  REX_CHAIN_STORE(REX_STORE_U32(ea, r1.u32));
  r1.u32 = ea;
  PPCRegister r3, r9, r10, r11;
  r3.u64 = REX_LOAD_D_U32(r31.u32, 116);
  r10.u64 = REX_LOAD_D_U32(r3.u32, 392);
  r9.u64 = ((uint32_t)(r29.u32 << 4));
  r11.s64 = static_cast<int64_t>(r30.u64 * static_cast<uint64_t>(148));
  r10.u64 = REX_LOAD_U32(r10.u32 + r9.u32);
  r11.u64 = r10.u64 + r11.u64;
  r3.u64 = REX_LOAD_D_U32(r11.u32, 32);
  ctx.r9 = r9;
  ctx.r10 = r10;
  ctx.lr = 0x8255EFBC;
  ctx.r12.u64 = lr;
  if (r3.u32 == r28.u32) {
    r1.s64 = r1.s64 + 128;
    ctx.r1 = r1;
    ctx.r3 = r3;
    ctx.r11 = r11;
    return;
  }
  r11.u64 = REX_LOAD_D_U32(r31.u32, 0);
  r11.u64 = REX_LOAD_D_U32(r11.u32, 336);
  ctx.r1 = r1;
  ctx.r3 = r31;
  ctx.r11 = r11;
  ctx.lr = 0x8255EFD8;
  REX_CALL_INDIRECT_FUNC(r11.u32);
  ctx.r6 = r28;
  ctx.r3.u64 = REX_LOAD_D_U32(r31.u32, 116);
  ctx.r5 = r29;
  ctx.r4 = r30;
  ctx.lr = 0x8255EFEC;
  __imp__sub_82531F88(ctx, base);
  ctx.r1.s64 = ctx.r1.s64 + 128;
}

inline void Native(PPCContext& ctx, uint8_t* base) { Body<false>(ctx, base); }

}
