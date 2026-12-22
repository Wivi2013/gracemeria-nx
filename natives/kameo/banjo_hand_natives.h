namespace banjo::hand {

enum : uint32_t {
  kMemcpy,
  kMemset,
  kConstants,
  kMatrix,
  kNatives
};
extern uint8_t g_state[kNatives];
uint8_t Init(uint32_t which);
[[gnu::always_inline]] inline bool On(uint32_t which) {
  const uint8_t state = g_state[which];
  if (state == 2) [[likely]] return true;
  return state == 0 && Init(which) == 2;
}

namespace n_8255D400 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kMemcpy)) [[unlikely]] return false;
  const uint32_t dst = ctx.r3.u32, src = ctx.r4.u32, n = ctx.r5.u32, slot = ctx.r1.u32 - 8u;
  s.Hand(kMemcpy, n);
  if (n) {
    if (uint32_t(dst - src - 1u) < n - 1u) [[unlikely]] return false;
    if (!detail::Straight(dst, n) || !detail::Straight(src, n)) [[unlikely]] return false;
    if (uint64_t(uint32_t(slot + 7u - dst)) < uint64_t(n) + 7u) [[unlikely]] return false;
  }
  if (!s.Note(slot, 8)) [[unlikely]] return true;
  const uint64_t saved = __builtin_bswap64(ctx.r3.u64);
  std::memcpy(::banjo::hot::Raw(base, slot), &saved, 8);
  if (n == 0) return true;
  if (!s.Note(dst, n)) [[unlikely]] return true;
  ::banjo::hot::Card(base, dst, n);
  uint8_t* d = ::banjo::hot::Raw(base, dst);
  const uint8_t* p = ::banjo::hot::Raw(base, src);
  if (n <= 64) {
    detail::CopySmall(d, p, n);
  } else if (n <= 128) {
    detail::CopyMedium(d, p, n);
  } else if (uint32_t(src - dst) < n) {
    std::memmove(d, p, n);
  } else {
    std::memcpy(d, p, n);
  }
  return true;
}

}

namespace n_82554238 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kMemset)) [[unlikely]] return false;
  if (ctx.r5.u64 >> 32) [[unlikely]] return false;
  const uint32_t dst = ctx.r3.u32, n = ctx.r5.u32;
  s.Hand(kMemset, n);
  if (n == 0) return true;
  if (!detail::Straight(dst, n)) [[unlikely]] return false;
  if (n >= 16) {
    uint32_t step;
    std::memcpy(&step, ::banjo::hot::Raw(base, 0x82720314u), 4);
    if (__builtin_bswap32(step) != 16u) [[unlikely]] return false;
  }
  if (!s.Note(dst, n)) [[unlikely]] return true;
  ::banjo::hot::Card(base, dst, n);
  uint8_t* d = ::banjo::hot::Raw(base, dst);
  if (n <= 64) {
    detail::FillSmall(d, ctx.r4.u8, n);
  } else {
    std::memset(d, int(ctx.r4.u8), n);
  }
  return true;
}

}

namespace constants {

template <class S>
[[gnu::always_inline]] inline bool Upload(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s,
                                          uint32_t first, uint32_t mask_offset) {
  if (!On(kConstants)) [[unlikely]] return false;
  if (ctx.r6.u64 >> 32) [[unlikely]] return false;
  const uint32_t count = ctx.r6.u32, src = ctx.r5.u32, device = ctx.r3.u32, sp = ctx.r1.u32;
  const uint32_t mask = device + mask_offset;
  const uint32_t dst = (((ctx.r4.u32 + first) << 4) + device) & ~15u;
  s.Hand(kConstants, count);
  if (mask > 0xFFFFFFF7u) [[unlikely]] return false;
  if (count > 0x0FFFFFFFu) [[unlikely]] return false;
  const uint32_t bytes = count << 4;
  if (count) {
    if (!detail::Straight(dst, bytes) || !detail::Straight(src, bytes)) [[unlikely]] return false;
    if (uint32_t(src - dst) < bytes || uint32_t(dst - src) < bytes) [[unlikely]] return false;
    if (uint32_t(sp - 32u - dst) < bytes || uint32_t(dst - (sp - 32u)) < 80u) [[unlikely]] return false;
  }
  const uint32_t r4_be = __builtin_bswap32(ctx.r4.u32), r6_be = __builtin_bswap32(count), r3_be = __builtin_bswap32(device);
  if (!s.Note(sp + 28u, 4)) [[unlikely]] return true;
  std::memcpy(::banjo::hot::Raw(base, sp + 28u), &r4_be, 4);
  if (!s.Note(sp + 44u, 4)) [[unlikely]] return true;
  std::memcpy(::banjo::hot::Raw(base, sp + 44u), &r6_be, 4);
  if (!s.Note(sp - 32u, 4)) [[unlikely]] return true;
  std::memcpy(::banjo::hot::Raw(base, sp - 32u), &r3_be, 4);
  if (count) {
    if (!s.Note(dst, bytes)) [[unlikely]] return true;
    ::banjo::hot::Card(base, dst, bytes);
    uint8_t* d = ::banjo::hot::Raw(base, dst);
    const uint8_t* p = ::banjo::hot::Raw(base, src);
    if (count <= 8) {
      const uint8_t* const end = p + bytes;
      do {
        detail::S16(d, detail::L16(p));
        d += 16;
        p += 16;
      } while (p != end);
    } else {
      std::memcpy(d, p, bytes);
    }
  }
  const uint64_t low = ctx.r4.u32 >> 2;
  const uint32_t last = uint32_t(ctx.r4.u64 + ctx.r6.u64 - 1u);
  const uint64_t blocks = ((uint64_t(last >> 2) - low) & 0xFFFFFFFFull) & 0x7F;
  const uint64_t run = uint64_t(int64_t(INT64_MIN) >> (blocks > 0x3F ? 0x3F : blocks));
  const uint64_t bits = (low & 0x40) ? 0 : (run >> (low & 0x7F));
  if (!s.Note(mask, 8)) [[unlikely]] return true;
  ::banjo::hot::Card(base, mask, 8);
  uint64_t m;
  std::memcpy(&m, ::banjo::hot::Raw(base, mask), 8);
  m |= __builtin_bswap64(bits);
  std::memcpy(::banjo::hot::Raw(base, mask), &m, 8);
  return true;
}

}

namespace n_820C9C38 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return constants::Upload(ctx, base, s, 120, 16);
}
}

namespace n_820C9D80 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return constants::Upload(ctx, base, s, 376, 24);
}
}

namespace matrix {

[[gnu::always_inline]] inline bool Ready([[maybe_unused]] uint32_t a, [[maybe_unused]] uint32_t b, [[maybe_unused]] uint32_t out) {
#if defined(__aarch64__)
  if (!On(kMatrix)) [[unlikely]] return false;
  return detail::Straight(a & ~15u, 64) && detail::Straight(b & ~15u, 64) && detail::Straight(out & ~15u, 64);
#else
  return false;
#endif
}

template <bool kTranspose, class S>
[[gnu::always_inline]] inline void Apply(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s, uint32_t reg_a,
                                         uint32_t reg_b, uint32_t reg_out) {
#if defined(__aarch64__)
  const uint32_t a = reg_a & ~15u, b = reg_b & ~15u, out = reg_out & ~15u;
  s.Hand(kMatrix, 64);
  const uint8_t* const pa = ::banjo::hot::Raw(base, a);
  const uint8_t* const pb = ::banjo::hot::Raw(base, b);
  const auto row = [](const uint8_t* p) { return vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(p))); };
  const float32x4_t a0 = row(pa), a1 = row(pa + 16), a2 = row(pa + 32), a3 = row(pa + 48);
  const float32x4_t b0 = row(pb), b1 = row(pb + 16), b2 = row(pb + 32), b3 = row(pb + 48);
  ctx.fpscr.enableFlushMode();
  const auto times = [&](float32x4_t r) {
    return vaddq_f32(vaddq_f32(vmulq_laneq_f32(a3, r, 3), vmulq_laneq_f32(a2, r, 2)),
                     vaddq_f32(vmulq_laneq_f32(a1, r, 1), vmulq_laneq_f32(a0, r, 0)));
  };
  float32x4_t r0 = times(b0), r1 = times(b1), r2 = times(b2), r3 = times(b3);
  if constexpr (kTranspose) {
    const float32x4x2_t low = vtrnq_f32(r0, r1), high = vtrnq_f32(r2, r3);
    r0 = vcombine_f32(vget_low_f32(low.val[0]), vget_low_f32(high.val[0]));
    r1 = vcombine_f32(vget_low_f32(low.val[1]), vget_low_f32(high.val[1]));
    r2 = vcombine_f32(vget_high_f32(low.val[0]), vget_high_f32(high.val[0]));
    r3 = vcombine_f32(vget_high_f32(low.val[1]), vget_high_f32(high.val[1]));
  }
  if (!s.Note(out, 64)) [[unlikely]] return;
  ::banjo::hot::Card(base, out, 64);
  uint8_t* const d = ::banjo::hot::Raw(base, out);
  vst1q_u8(d, vrev32q_u8(vreinterpretq_u8_f32(r0)));
  vst1q_u8(d + 16, vrev32q_u8(vreinterpretq_u8_f32(r1)));
  vst1q_u8(d + 32, vrev32q_u8(vreinterpretq_u8_f32(r2)));
  vst1q_u8(d + 48, vrev32q_u8(vreinterpretq_u8_f32(r3)));
#else
  (void)ctx;
  (void)base;
  (void)reg_a;
  (void)reg_b;
  (void)reg_out;
#endif
}

}

namespace n_820E0CE0 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!matrix::Ready(ctx.r3.u32, ctx.r4.u32, ctx.r5.u32)) [[unlikely]] return false;
  matrix::Apply<false>(ctx, base, s, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32);
  return true;
}
}

namespace n_820E0DC8 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!matrix::Ready(ctx.r3.u32, ctx.r4.u32, ctx.r5.u32)) [[unlikely]] return false;
  matrix::Apply<true>(ctx, base, s, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32);
  return true;
}
}

}
