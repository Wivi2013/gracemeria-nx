#pragma once

namespace feedingfrenzy::hot::h_82256198 {

template <bool kLog>
inline void Body(PPCContext& ctx, uint8_t* base) {
  PPCRegister r1 = ctx.r1, r3 = ctx.r3, r4 = ctx.r4, r9 = ctx.r9, r10 = ctx.r10, r11 = ctx.r11, r12;
  const auto trap = [&]() {
    ctx.r1 = r1;
    ctx.r9 = r9;
    ctx.r10 = r10;
    ctx.r11 = r11;
    ctx.r12 = r12;
    ppc_trap(ctx, base, 22);
    r1 = ctx.r1;
    r3 = ctx.r3;
    r4 = ctx.r4;
    r9 = ctx.r9;
    r10 = ctx.r10;
    r11 = ctx.r11;
    r12 = ctx.r12;
  };
  r12.u64 = ctx.lr;
  ctx.lr = 0x822561A0;
  const uint32_t frame = -128 + r1.u32;
  REX_CHAIN_STORE(REX_STORE_U32(frame, r1.u32));
  r1.u32 = frame;
  const uint32_t self = r3.u32;
  const uint64_t mask = r4.u64;
  r11.u64 = REX_LOAD_D_U32(self, 108);
  r10.u64 = REX_LOAD_D_U32(self, 112);
  r9.u64 = (r10.u64 & ~r11.u64) & mask;
  if (r9.s32 != 0) {
    r10.u64 = r10.u64 & ~mask;
    const uint32_t vec = self + 296;
    uint64_t acc = r10.u64 | r11.u64;
    REX_STORE_D_U32(self, 112, uint32_t(acc));
    r10.u64 = REX_LOAD_D_U32(vec, 4);
    r11.u64 = REX_LOAD_D_U32(vec, 8);
    if (r10.u32 > r11.u32) trap();
    const uint32_t begin = r10.u32, end = r11.u32;
    if (begin > end) trap();
    uint64_t p = begin;
    while (uint32_t(end - uint32_t(p)) != 0) {
      if (!(uint32_t(p) < end)) trap();
      ctx.lr = 0x82256234;
      const uint32_t child = REX_LOAD_D_U32(uint32_t(p), 0);
      acc = uint64_t(REX_LOAD_D_U32(child, 112)) | uint64_t(uint32_t(acc));
      REX_STORE_D_U32(self, 112, uint32_t(acc));
      if (!(uint32_t(p) < end)) trap();
      p = uint64_t(int64_t(p) + 4);
    }
    r9.u64 = begin;
    r11.u64 = end;
    r10.u64 = 0;
    r3.u64 = REX_LOAD_D_U32(self, 12);
    if (r3.u32 != 0) {
      r11.u64 = REX_LOAD_D_U32(r3.u32, 0);
      r4.u64 = mask;
      r11.u64 = REX_LOAD_D_U32(r11.u32, 224);
      ctx.lr = 0x82256278;
      ctx.r1 = r1;
      ctx.r3 = r3;
      ctx.r4 = r4;
      ctx.r9 = r9;
      ctx.r10 = r10;
      ctx.r11 = r11;
      ctx.r12 = r12;
      REX_CALL_INDIRECT_FUNC(r11.u32);
      r1 = ctx.r1;
      r3 = ctx.r3;
      r4 = ctx.r4;
      r9 = ctx.r9;
      r10 = ctx.r10;
      r11 = ctx.r11;
      r12 = ctx.r12;
    }
  }
  r1.s64 = r1.s64 + 128;
  ctx.r1 = r1;
  ctx.r3 = r3;
  ctx.r9 = r9;
  ctx.r10 = r10;
  ctx.r11 = r11;
  ctx.r12 = r12;
}

inline void Native(PPCContext& ctx, uint8_t* base) { Body<false>(ctx, base); }

}
