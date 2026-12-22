namespace banjo::hand {

enum : uint32_t {
  kMemcpy = 0,
  kMemset = 1,
  kConstants = 2,
  kFlush = 3,
  kAudioFilter = 4,
  kXAudioMix = 5,
  kMatCopy = 6,
  kMatMul = 7,
  kMatTranslation = 8,
  kMatIdentity = 9,
  kMatCompare = 10,
  kCopyWords = 11,
  kStringHash = 12,
  kVec4Update = 13,
  kMatProduct = 14,
  kVecSet = 15,
  kSphereBox = 16,
  kRotate = 17,
  kTransform = 18,
  kIntegrate = 19,
  kSine = 20,
  kXformChain = 21,
  kBoxTest = 22,
  kXlateMul = 23,
  kHexicMatrixProduct = 24,
  kHexicConstants = 25,
  kHexicMatrixCopy = 26,
  kNatives = 27
};
extern uint8_t g_state[kNatives];
uint8_t Init(uint32_t which);
[[gnu::always_inline]] inline bool On(uint32_t which) {
  const uint8_t state = g_state[which];
  if (state == 2) [[likely]] return true;
  return state == 0 && Init(which) == 2;
}

}

namespace banjo::hand {

namespace hexic2 {
#if defined(__aarch64__)
[[gnu::always_inline]] inline float32x4_t LoadRev(const uint8_t* p) {
  const uint8x16_t v = vrev64q_u8(vld1q_u8(p));
  return vreinterpretq_f32_u8(vextq_u8(v, v, 8));
}
[[gnu::always_inline]] inline void StoreRev(uint8_t* p, float32x4_t x) {
  const uint8x16_t v = vrev64q_u8(vreinterpretq_u8_f32(x));
  vst1q_u8(p, vextq_u8(v, v, 8));
}
[[gnu::always_inline]] inline float32x4_t Dots(float32x4_t a, float32x4_t b, float32x4_t c, float32x4_t d, float32x4_t e, float32x4_t f,
                                               float32x4_t g, float32x4_t h) {
  return vpaddq_f32(vpaddq_f32(vmulq_f32(a, b), vmulq_f32(c, d)), vpaddq_f32(vmulq_f32(e, f), vmulq_f32(g, h)));
}
template <bool kTransposed, class S>
[[gnu::always_inline]] inline bool MatrixProduct(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!On(kHexicMatrixProduct) || ::banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) == 256) [[unlikely]] return false;
  const uint32_t a = ctx.r3.u32 & ~15u, b = ctx.r4.u32 & ~15u, dst = ctx.r5.u32 & ~15u;
  if (!detail::Straight(dst, 64) || !detail::Straight(a, 64) || !detail::Straight(b, 64)) [[unlikely]] return false;
  s.Hand(kHexicMatrixProduct, 64);
  const uint8_t* pa = ::banjo::hot::Raw(base, a);
  const uint8_t* pb = ::banjo::hot::Raw(base, b);
  ctx.fpscr.enableFlushMode();
  __asm__ __volatile__("" ::: "memory");
  const float32x4_t a0 = LoadRev(pa), a1 = LoadRev(pa + 16), a2 = LoadRev(pa + 32), a3 = LoadRev(pa + 48);
  const float32x4_t b0 = LoadRev(pb), b1 = LoadRev(pb + 16), b2 = LoadRev(pb + 32), b3 = LoadRev(pb + 48);
  const float32x4_t t0 = vzip1q_f32(a3, a1), t1 = vzip1q_f32(a2, a0), t2 = vzip2q_f32(a3, a1), t3 = vzip2q_f32(a2, a0);
  const float32x4_t c3 = vzip1q_f32(t0, t1), c2 = vzip2q_f32(t0, t1), c1 = vzip1q_f32(t2, t3), c0 = vzip2q_f32(t2, t3);
  float32x4_t r0, r1, r2, r3;
  if constexpr (kTransposed) {
    r0 = Dots(b3, c0, b2, c0, b1, c0, b0, c0);
    r1 = Dots(b3, c1, b2, c1, b1, c1, b0, c1);
    r2 = Dots(b3, c2, b2, c2, b1, c2, b0, c2);
    r3 = Dots(b3, c3, b2, c3, b1, c3, b0, c3);
  } else {
    r0 = Dots(b0, c3, b0, c2, b0, c1, b0, c0);
    r1 = Dots(b1, c3, b1, c2, b1, c1, b1, c0);
    r2 = Dots(b2, c3, b2, c2, b2, c1, b2, c0);
    r3 = Dots(b3, c3, b3, c2, b3, c1, b3, c0);
  }
  if (!s.Note(dst, 64)) [[unlikely]] return true;
  ::banjo::hot::Card(base, dst, 64);
  uint8_t* d = ::banjo::hot::Raw(base, dst);
  StoreRev(d, r0);
  StoreRev(d + 16, r1);
  StoreRev(d + 32, r2);
  StoreRev(d + 48, r3);
  ctx.r7.s64 = ctx.r4.s64 + 32;
  ctx.r8.s64 = ctx.r4.s64 + 16;
  ctx.r9.s64 = ctx.r5.s64 + 48;
  ctx.r10.s64 = ctx.r5.s64 + 32;
  return true;
}
#else
template <bool kTransposed, class S>
[[gnu::always_inline]] inline bool MatrixProduct(PPCContext&, uint8_t*, S&) {
  return false;
}
#endif
}

namespace n_923B9060 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return hexic2::MatrixProduct<false>(ctx, base, s);
}
}

namespace n_923B9148 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return hexic2::MatrixProduct<true>(ctx, base, s);
}
}

namespace constants_hexic2 {
template <class S>
[[gnu::always_inline]] inline bool Upload(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s, uint32_t first, uint32_t mask_offset) {
  if (!On(kHexicConstants) || ::banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) == 256) [[unlikely]] return false;
  if (ctx.r6.u64 >> 32) [[unlikely]] return false;
  const uint32_t count = ctx.r6.u32, src = ctx.r5.u32, device = ctx.r3.u32, mask = device + mask_offset, sp = ctx.r1.u32;
  const uint32_t dst = (((ctx.r4.u32 + first) << 4) + device) & ~15u;
  if (mask > 0xFFFFFFF7u || count > 0x0FFFFFFFu) [[unlikely]] return false;
  const uint32_t bytes = count << 4;
  if (count) {
    if (!detail::Straight(dst, bytes) || !detail::Straight(src, bytes)) [[unlikely]] return false;
    if (uint32_t(src - dst) < bytes || uint32_t(dst - src) < bytes) [[unlikely]] return false;
  }
  s.Hand(kHexicConstants, count);
  if (!s.Note(sp + 48, 8)) [[unlikely]] return true;
  const uint64_t r7_be = __builtin_bswap64(ctx.r7.u64);
  std::memcpy(::banjo::hot::Raw(base, sp + 48), &r7_be, 8);
  if (!s.Note(sp - 64, 4)) [[unlikely]] return true;
  const uint32_t r3_be = __builtin_bswap32(device);
  std::memcpy(::banjo::hot::Raw(base, sp - 64), &r3_be, 4);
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
  if (!s.Note(mask, 8)) [[unlikely]] return true;
  ::banjo::hot::Card(base, mask, 8);
  uint64_t m;
  std::memcpy(&m, ::banjo::hot::Raw(base, mask), 8);
  m |= r7_be;
  std::memcpy(::banjo::hot::Raw(base, mask), &m, 8);
  return true;
}
}

namespace n_9211A0A0 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return constants_hexic2::Upload(ctx, base, s, 112, 0);
}
}

namespace n_9211A1A8 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return constants_hexic2::Upload(ctx, base, s, 368, 8);
}
}

namespace n_923B8E00 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kHexicMatrixCopy) || ::banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) == 256) [[unlikely]] return false;
  const uint32_t src = ctx.r3.u32, dst = ctx.r4.u32;
  if (src == dst) return true;
  if (!detail::Straight(src, 64) || !detail::Straight(dst, 64)) [[unlikely]] return false;
  if (uint32_t(dst - src) < 64u || uint32_t(src - dst) < 64u) [[unlikely]] return false;
  const uint8_t* p = ::banjo::hot::Raw(base, src);
  uint32_t snan = 0;
  for (uint32_t k = 0; k < 64; k += 4) {
    uint32_t w;
    std::memcpy(&w, p + k, 4);
    w = __builtin_bswap32(w);
    snan |= uint32_t((w & 0x7FC00000u) == 0x7F800000u) & uint32_t((w & 0x003FFFFFu) != 0);
  }
  if (snan) [[unlikely]] return false;
  s.Hand(kHexicMatrixCopy, 64);
  if (!s.Note(dst, 64)) [[unlikely]] return true;
  ::banjo::hot::Card(base, dst, 64);
  detail::CopySmall(::banjo::hot::Raw(base, dst), p, 64);
  return true;
}
}

}

namespace banjo::hand {

enum : uint32_t {
  kMatrixProduct = 0,
  kConstants = 1,
  kMatrixCopy = 2,
  kNatives = 3
};
extern uint8_t g_state[kNatives];
uint8_t Init(uint32_t which);
[[gnu::always_inline]] inline bool On(uint32_t which) {
  const uint8_t state = g_state[which];
  if (state == 2) [[likely]] return true;
  return state == 0 && Init(which) == 2;
}

namespace hexic2 {
#if defined(__aarch64__)
[[gnu::always_inline]] inline float32x4_t LoadRev(const uint8_t* p) {
  const uint8x16_t v = vrev64q_u8(vld1q_u8(p));
  return vreinterpretq_f32_u8(vextq_u8(v, v, 8));
}
[[gnu::always_inline]] inline void StoreRev(uint8_t* p, float32x4_t x) {
  const uint8x16_t v = vrev64q_u8(vreinterpretq_u8_f32(x));
  vst1q_u8(p, vextq_u8(v, v, 8));
}
[[gnu::always_inline]] inline float32x4_t Dots(float32x4_t a, float32x4_t b, float32x4_t c, float32x4_t d, float32x4_t e, float32x4_t f,
                                               float32x4_t g, float32x4_t h) {
  return vpaddq_f32(vpaddq_f32(vmulq_f32(a, b), vmulq_f32(c, d)), vpaddq_f32(vmulq_f32(e, f), vmulq_f32(g, h)));
}
template <bool kTransposed, class S>
[[gnu::always_inline]] inline bool MatrixProduct(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!On(kMatrixProduct) || ::banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) == 81) [[unlikely]] return false;
  const uint32_t a = ctx.r3.u32 & ~15u, b = ctx.r4.u32 & ~15u, dst = ctx.r5.u32 & ~15u;
  if (!detail::Straight(dst, 64) || !detail::Straight(a, 64) || !detail::Straight(b, 64)) [[unlikely]] return false;
  s.Hand(kMatrixProduct, 64);
  const uint8_t* pa = ::banjo::hot::Raw(base, a);
  const uint8_t* pb = ::banjo::hot::Raw(base, b);
  ctx.fpscr.enableFlushMode();
  __asm__ __volatile__("" ::: "memory");
  const float32x4_t a0 = LoadRev(pa), a1 = LoadRev(pa + 16), a2 = LoadRev(pa + 32), a3 = LoadRev(pa + 48);
  const float32x4_t b0 = LoadRev(pb), b1 = LoadRev(pb + 16), b2 = LoadRev(pb + 32), b3 = LoadRev(pb + 48);
  const float32x4_t t0 = vzip1q_f32(a3, a1), t1 = vzip1q_f32(a2, a0), t2 = vzip2q_f32(a3, a1), t3 = vzip2q_f32(a2, a0);
  const float32x4_t c3 = vzip1q_f32(t0, t1), c2 = vzip2q_f32(t0, t1), c1 = vzip1q_f32(t2, t3), c0 = vzip2q_f32(t2, t3);
  float32x4_t r0, r1, r2, r3;
  if constexpr (kTransposed) {
    r0 = Dots(b3, c0, b2, c0, b1, c0, b0, c0);
    r1 = Dots(b3, c1, b2, c1, b1, c1, b0, c1);
    r2 = Dots(b3, c2, b2, c2, b1, c2, b0, c2);
    r3 = Dots(b3, c3, b2, c3, b1, c3, b0, c3);
  } else {
    r0 = Dots(b0, c3, b0, c2, b0, c1, b0, c0);
    r1 = Dots(b1, c3, b1, c2, b1, c1, b1, c0);
    r2 = Dots(b2, c3, b2, c2, b2, c1, b2, c0);
    r3 = Dots(b3, c3, b3, c2, b3, c1, b3, c0);
  }
  if (!s.Note(dst, 64)) [[unlikely]] return true;
  ::banjo::hot::Card(base, dst, 64);
  uint8_t* d = ::banjo::hot::Raw(base, dst);
  StoreRev(d, r0);
  StoreRev(d + 16, r1);
  StoreRev(d + 32, r2);
  StoreRev(d + 48, r3);
  ctx.r7.s64 = ctx.r4.s64 + 32;
  ctx.r8.s64 = ctx.r4.s64 + 16;
  ctx.r9.s64 = ctx.r5.s64 + 48;
  ctx.r10.s64 = ctx.r5.s64 + 32;
  return true;
}
#else
template <bool kTransposed, class S>
[[gnu::always_inline]] inline bool MatrixProduct(PPCContext&, uint8_t*, S&) {
  return false;
}
#endif
}

namespace constants {
template <class S>
[[gnu::always_inline]] inline bool Upload(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s, uint32_t first, uint32_t mask_offset) {
  if (!On(kConstants) || ::banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) == 81) [[unlikely]] return false;
  if (ctx.r6.u64 >> 32) [[unlikely]] return false;
  const uint32_t count = ctx.r6.u32, src = ctx.r5.u32, device = ctx.r3.u32, mask = device + mask_offset, sp = ctx.r1.u32;
  const uint32_t dst = (((ctx.r4.u32 + first) << 4) + device) & ~15u;
  if (mask > 0xFFFFFFF7u || count > 0x0FFFFFFFu) [[unlikely]] return false;
  const uint32_t bytes = count << 4;
  if (count) {
    if (!detail::Straight(dst, bytes) || !detail::Straight(src, bytes)) [[unlikely]] return false;
    if (uint32_t(src - dst) < bytes || uint32_t(dst - src) < bytes) [[unlikely]] return false;
  }
  s.Hand(kConstants, count);
  if (!s.Note(sp + 48, 8)) [[unlikely]] return true;
  const uint64_t r7_be = __builtin_bswap64(ctx.r7.u64);
  std::memcpy(::banjo::hot::Raw(base, sp + 48), &r7_be, 8);
  if (!s.Note(sp - 64, 4)) [[unlikely]] return true;
  const uint32_t r3_be = __builtin_bswap32(device);
  std::memcpy(::banjo::hot::Raw(base, sp - 64), &r3_be, 4);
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
  if (!s.Note(mask, 8)) [[unlikely]] return true;
  ::banjo::hot::Card(base, mask, 8);
  uint64_t m;
  std::memcpy(&m, ::banjo::hot::Raw(base, mask), 8);
  m |= r7_be;
  std::memcpy(::banjo::hot::Raw(base, mask), &m, 8);
  return true;
}
}

namespace n_9211A0A0 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return constants::Upload(ctx, base, s, 112, 0);
}
}

namespace n_9211A1A8 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return constants::Upload(ctx, base, s, 368, 8);
}
}

namespace n_923B8E00 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kMatrixCopy) || ::banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) == 81) [[unlikely]] return false;
  const uint32_t src = ctx.r3.u32, dst = ctx.r4.u32;
  if (src == dst) return true;
  if (!detail::Straight(src, 64) || !detail::Straight(dst, 64)) [[unlikely]] return false;
  if (uint32_t(dst - src) < 64u || uint32_t(src - dst) < 64u) [[unlikely]] return false;
  const uint8_t* p = ::banjo::hot::Raw(base, src);
  uint32_t snan = 0;
  for (uint32_t k = 0; k < 64; k += 4) {
    uint32_t w;
    std::memcpy(&w, p + k, 4);
    w = __builtin_bswap32(w);
    snan |= uint32_t((w & 0x7FC00000u) == 0x7F800000u) & uint32_t((w & 0x003FFFFFu) != 0);
  }
  if (snan) [[unlikely]] return false;
  s.Hand(kMatrixCopy, 64);
  if (!s.Note(dst, 64)) [[unlikely]] return true;
  ::banjo::hot::Card(base, dst, 64);
  detail::CopySmall(::banjo::hot::Raw(base, dst), p, 64);
  return true;
}
}

}
