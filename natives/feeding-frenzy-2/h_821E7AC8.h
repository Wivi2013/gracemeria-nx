#pragma once

namespace feedingfrenzy2::hot::h_821E7AC8 {

template <bool kLog>
inline void Body(PPCContext& ctx, uint8_t* base) {
  const uint32_t self = ctx.r3.u32;
  const uint64_t mask = ctx.r4.u64;
  const uint64_t w264 = REX_LOAD_D_U32(self, 264);
  const uint64_t w268 = REX_LOAD_D_U32(self, 268);
  const uint64_t lacks = w268 & ~w264;
  if (uint32_t(lacks & mask) == 0) {
    ctx.r9.u64 = w268;
    ctx.r10.u64 = w264;
    ctx.r11.u64 = lacks;
    return;
  }
  const uint32_t begin = REX_LOAD_D_U32(self, 312), end = REX_LOAD_D_U32(self, 316);
  if (begin > end || ((end - begin) & 3u) != 0) {
    n_821E7AC8::Native(ctx, base);
    return;
  }
  uint32_t acc = uint32_t((w268 & ~mask) | w264);
  REX_STORE_D_U32(self, 268, acc);
  for (uint32_t p = begin; p != end; p += 4) {
    const uint32_t child = REX_LOAD_D_U32(p, 0);
    acc = uint32_t(REX_LOAD_D_U32(child, 268)) | acc;
    REX_STORE_D_U32(self, 268, acc);
  }
  ctx.r7.u64 = begin;
  ctx.r8.u64 = end;
  ctx.r9.u64 = end;
  ctx.r10.u64 = end;
  ctx.r11.s64 = ctx.r3.s64 + 308;
  const uint32_t object = REX_LOAD_D_U32(self, 12);
  ctx.r3.u64 = object;
  if (object == 0) return;
  ctx.r11.u64 = REX_LOAD_D_U32(REX_LOAD_D_U32(object, 0), 348);
  const PPCCRRegister entry_cr0 = ctx.cr0, entry_cr6 = ctx.cr6;
  const PPCRegister entry_ctr = ctx.ctr;
  const PPCXERRegister entry_xer = ctx.xer;
  PPCXERRegister xer{};
  PPCCRRegister cr0{}, cr6{};
  PPCRegister ctr{};
  cr0.compare<uint32_t>(object, 0, xer);
  cr6.compare<uint32_t>(end, end, xer);
  ctr.u64 = ctx.r11.u64;
  ctx.cr0 = cr0;
  ctx.cr6 = cr6;
  ctx.ctr = ctr;
  ctx.xer = xer;
  REX_CALL_INDIRECT_FUNC(ctr.u32);
  ctx.cr0 = entry_cr0;
  ctx.cr6 = entry_cr6;
  ctx.ctr = entry_ctr;
  ctx.xer = entry_xer;
}

inline void Native(PPCContext& ctx, uint8_t* base) { Body<false>(ctx, base); }

}
