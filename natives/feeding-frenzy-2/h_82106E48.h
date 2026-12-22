#pragma once

namespace feedingfrenzy2::hot::h_82106E48 {

template <bool kLog>
inline void Body(PPCContext& ctx, uint8_t* base) {
  const uint32_t self = ctx.r3.u32;
  const uint64_t start = REX_LOAD_D_U32(self, 12), count = REX_LOAD_D_U32(self, 16);
  const uint64_t end = count + start;
  const uint32_t index = uint32_t(int64_t(end) - 1);
  if (uint32_t(start) > uint32_t(end) || index > uint32_t(end) || index < uint32_t(start) || self == 0 ||
      !(index < uint32_t(end))) {
    n_82106E48::Native(ctx, base);
    return;
  }
  PPCRegister r1 = ctx.r1;
  const uint64_t lr = ctx.lr;
  REX_STORE_D_U32(r1.u32, -8, uint32_t(lr));
  const uint32_t frame = -112 + r1.u32;
  REX_CHAIN_STORE(REX_STORE_U32(frame, r1.u32));
  r1.u32 = frame;
  REX_STORE_D_U32(frame, 84, self);
  REX_STORE_D_U32(frame, 88, index);
  REX_STORE_D_U32(frame, 80, 0u);
  const uint64_t capacity = REX_LOAD_D_U32(self, 8);
  uint64_t slot = index;
  if (!(uint32_t(capacity) > index)) slot = slot - capacity;
  const uint64_t storage = REX_LOAD_D_U32(self, 4);
  const uint32_t offset = uint32_t(uint32_t(slot) << 2);
  ctx.r3.u64 = REX_LOAD_U32(uint32_t(storage) + offset);
  ctx.r7.u64 = index;
  ctx.r8.u64 = self;
  ctx.r9.u64 = count;
  ctx.r10.u64 = offset;
  ctx.r11.u64 = storage;
  r1.s64 = r1.s64 + 112;
  const uint64_t r12 = REX_LOAD_D_U32(r1.u32, -8);
  ctx.lr = r12;
  ctx.r1 = r1;
  ctx.r12.u64 = r12;
}

inline void Native(PPCContext& ctx, uint8_t* base) { Body<false>(ctx, base); }

}
