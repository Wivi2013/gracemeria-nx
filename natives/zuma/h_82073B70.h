#pragma once

namespace zuma::hot::h_82073B70 {

inline const uint8_t* ContiguousHost(uint8_t* base, uint64_t address, uint64_t size) {
  const uint64_t end = address + size;
  if (end > 0x100000000ull) return nullptr;
  const bool low = address < 0xE0000000ull, high_end = end > 0xE0000000ull;
  if (low && high_end) return nullptr;
  return base + uint32_t(address) + REX_PHYS_HOST_OFFSET(uint32_t(address));
}

template <bool kLog>
inline void Body(PPCContext& ctx, uint8_t* base) {
  const uint32_t self = ctx.r3.u32;
  const uint64_t r4 = ctx.r4.u64, r5 = ctx.r5.u64, r6 = ctx.r6.u64, r7 = ctx.r7.u64;
  const uint64_t size = REX_LOAD_D_U32(self, 20);
  if (uint32_t(size) < uint32_t(r4)) {
    n_82073B70::Native(ctx, base);
    return;
  }
  uint64_t n = size - r4;
  if (!(uint32_t(n) < uint32_t(r5))) n = r5;
  const uint64_t m = uint32_t(n) < uint32_t(r7) ? n : r7;
  const uint64_t capacity = REX_LOAD_D_U32(self, 24);
  const uint64_t data = uint32_t(capacity) < 16 ? uint64_t(ctx.r3.s64 + 4) : uint64_t(REX_LOAD_D_U32(self, 4));
  const uint64_t p = data + r4;
  const uint32_t steps = uint32_t(m);
  const uint8_t* hp = nullptr;
  const uint8_t* hq = nullptr;
  if (steps) {
    hp = ContiguousHost(base, uint32_t(p), steps);
    hq = ContiguousHost(base, uint32_t(r6), steps);
    if (!hp || !hq || (p >> 32) || (r6 >> 32)) {
      n_82073B70::Native(ctx, base);
      return;
    }
  }

  const uint64_t r12 = ctx.lr;
  ctx.lr = 0x82073B78;
  PPCRegister r1 = ctx.r1;
  const uint32_t ea = uint32_t(-128) + r1.u32;
  if constexpr (kLog) {
    REX_CHAIN_STORE(ZUMA_LOG_STORE_U32(ea, r1.u32));
  } else {
    REX_CHAIN_STORE(REX_STORE_U32(ea, r1.u32));
  }
  r1.u32 = ea;

  uint64_t r8 = m, r9 = 0, r10 = r6, r11 = p, out_r7 = r7;
  if (steps) {
    r8 = p + m;
    uint32_t i = 0;
    while (i + 8 <= steps) {
      uint64_t a, b;
      std::memcpy(&a, hp + i, 8);
      std::memcpy(&b, hq + i, 8);
      if (a != b) {
        i += uint32_t(__builtin_ctzll(a ^ b) >> 3);
        break;
      }
      i += 8;
    }
    while (i < steps && hp[i] == hq[i]) ++i;
    if (i < steps) {
      r9 = uint64_t(hp[i]) - uint64_t(hq[i]);
      out_r7 = hq[i];
      r10 = r6 + i;
      r11 = p + i;
    } else {
      r9 = 0;
      out_r7 = hq[steps - 1];
      r10 = r6 + steps;
      r11 = p + steps;
    }
  }
  if (uint32_t(r9) == 0) {
    if (uint32_t(n) < uint32_t(r7)) {
      r9 = ~0ull;
    } else {
      r11 = uint32_t(r7 - n) == 0 ? 1 : 0;
      r9 = r11 ^ 1;
    }
  }
  r1.s64 = r1.s64 + 128;
  ctx.r1 = r1;
  ctx.r3.u64 = r9;
  ctx.r7.u64 = out_r7;
  ctx.r8.u64 = r8;
  ctx.r9.u64 = r9;
  ctx.r10.u64 = r10;
  ctx.r11.u64 = r11;
  ctx.r12.u64 = r12;
}

inline void Verified(PPCContext& ctx, uint8_t* base) {
  if (uint32_t(REX_LOAD_D_U32(ctx.r3.u32, 20)) < ctx.r4.u32) {
    n_82073B70::Native(ctx, base);
    return;
  }
  PPCContext reference = ctx;
  const uint32_t slot = ctx.r1.u32 - 128u;
  uint32_t before, by_native, by_copy;
  std::memcpy(&before, REX_RAW_ADDR(slot), 4);
  Body<false>(ctx, base);
  std::memcpy(&by_native, REX_RAW_ADDR(slot), 4);
  std::memcpy(REX_RAW_ADDR(slot), &before, 4);
  n_82073B70::Native(reference, base);
  std::memcpy(&by_copy, REX_RAW_ADDR(slot), 4);
  ::zuma::enhancements::VerifyCheck();
  const bool same = ctx.r1.u64 == reference.r1.u64 && ctx.r3.u64 == reference.r3.u64 &&
                    ctx.r7.u64 == reference.r7.u64 && ctx.r8.u64 == reference.r8.u64 &&
                    ctx.r9.u64 == reference.r9.u64 && ctx.r10.u64 == reference.r10.u64 &&
                    ctx.r11.u64 == reference.r11.u64 && ctx.r12.u64 == reference.r12.u64 &&
                    ctx.lr == reference.lr && by_native == by_copy;
  if (!same) [[unlikely]] {
    ::zuma::enhancements::VerifyDifference();
    REXLOG_ERROR("[hot] DIFFERENCE: h_82073B70 (string compare) against its copy: r3 {:X}/{:X} r7 {:X}/{:X} "
                 "r8 {:X}/{:X} r9 {:X}/{:X} r10 {:X}/{:X} r11 {:X}/{:X} r12 {:X}/{:X} r1 {:X}/{:X} chain {:X}/{:X}",
                 ctx.r3.u64, reference.r3.u64, ctx.r7.u64, reference.r7.u64, ctx.r8.u64, reference.r8.u64,
                 ctx.r9.u64, reference.r9.u64, ctx.r10.u64, reference.r10.u64, ctx.r11.u64, reference.r11.u64,
                 ctx.r12.u64, reference.r12.u64, ctx.r1.u64, reference.r1.u64, by_native, by_copy);
    ctx = reference;
  }
}

inline void Native(PPCContext& ctx, uint8_t* base) {
  if (::zuma::enhancements::g_verify_mode) [[unlikely]] {
    Verified(ctx, base);
    return;
  }
  Body<false>(ctx, base);
}
inline void NativeLogged(PPCContext& ctx, uint8_t* base) { Body<true>(ctx, base); }

}
