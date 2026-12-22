#pragma once

namespace zumasrevenge::hot::h_821C5098 {

template <bool kLog>
inline void Body(PPCContext& ctx, uint8_t* base) {
  const uint32_t first = ctx.r3.u32, last = ctx.r4.u32, dest = ctx.r5.u32;
  const uint32_t span = last - first;
  auto straddles = [](uint32_t a, uint32_t len) { return (a >= 0xE0000000u) != (a + len - 1 >= 0xE0000000u); };
  if (!g_enh_825EA270.active || first == last || span % 36 != 0 || dest == 0 ||
      uint64_t(dest) + span > 0x100000000ull || uint64_t(first) + span > 0x100000000ull || straddles(first, span) ||
      straddles(dest, span) || (first < dest + span && dest < first + span)) [[unlikely]] {
    n_821C5098::Native(ctx, base);
    return;
  }
  REX_FUNC_PROLOGUE();
  const uint32_t count = span / 36;
  PPCRegister l_r12 = ctx.r12;
  REX_DEAD_DEF(r12, l_r12.u64 = ctx.lr);
  const uint32_t ea = ctx.r1.u32 - 112;
  REX_CHAIN_STORE(REX_STORE_U32(ea, ctx.r1.u32));
  if constexpr (kLog) ::zumasrevenge::hot::LogBefore(base, dest, span);
  std::memcpy(Raw(base, dest), Raw(base, first), span);
  ctx.r4.u64 = ctx.r3.u64 + uint64_t(36) * (count - 1);
  ctx.r3.u64 = ctx.r5.u64 + uint64_t(36) * count;
  ctx.r5.s64 = 36;
  ctx.r12 = l_r12;
  ctx.lr = 0x821C50D0;
}

inline void Native(PPCContext& ctx, uint8_t* base) { Body<false>(ctx, base); }
inline void NativeLogged(PPCContext& ctx, uint8_t* base) { Body<true>(ctx, base); }

}
