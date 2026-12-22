#include <rex/ppc/context.h>
#include <rex/ppc/diet_ops.h>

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
  kTransforms = 24,
  kBufferReset = 25,
  kNatives = 26
};
extern uint8_t g_state[kNatives];
uint8_t Init(uint32_t which);
[[gnu::always_inline]] inline bool On(uint32_t which) {
  const uint8_t state = g_state[which];
  if (state == 2) [[likely]] return true;
  return state == 0 && Init(which) == 2;
}

namespace n_824FBC50 {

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

namespace n_824FBB50 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kMemset)) [[unlikely]] return false;
  if (ctx.r5.u64 >> 32) [[unlikely]] return false;
  const uint32_t dst = ctx.r3.u32, n = ctx.r5.u32;
  s.Hand(kMemset, n);
  if (n == 0) return true;
  if (!detail::Straight(dst, n)) [[unlikely]] return false;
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

namespace transforms {

[[gnu::always_inline]] inline uint32_t Word(const uint8_t* p) {
  uint32_t w;
  std::memcpy(&w, p, 4);
  return __builtin_bswap32(w);
}
[[gnu::always_inline]] inline float Float(const uint8_t* p) {
  const uint32_t w = Word(p);
  float f;
  std::memcpy(&f, &w, 4);
  return f;
}
[[gnu::always_inline]] inline uint32_t Bits(float f) {
  uint32_t w;
  std::memcpy(&w, &f, 4);
  return w;
}
[[gnu::always_inline]] inline void PutWord(uint8_t* p, uint32_t w) {
  w = __builtin_bswap32(w);
  std::memcpy(p, &w, 4);
}
[[gnu::always_inline]] inline bool Low(uint32_t a, uint32_t n) { return uint64_t(a) + n <= 0xE0000000ull; }

[[gnu::always_inline]] inline uint32_t Top(PPCContext& __restrict ctx, uint8_t* base) {
  const uint32_t src = ctx.r4.u32, dst = ctx.r5.u32, slot = ctx.r1.u32 - 16u;
  if (!src || !dst || (slot & 3u) || !Low(ctx.r3.u32 + 4u, 4)) [[unlikely]] return 0;
  const uint32_t stack = Word(base + uint32_t(ctx.r3.u32 + 4u));
  if (!stack || !Low(stack + 4096u, 4)) [[unlikely]] return 0;
  const int32_t index = int32_t(Word(base + uint32_t(stack + 4096u)));
  if (index >= 63 || index < 0) [[unlikely]] return 0;
  const uint32_t matrix = stack + (uint32_t(index) << 6);
  if (!matrix || !Low(matrix, 64) || !Low(src, 12) || !Low(dst, 12) || !Low(slot, 12)) [[unlikely]] return 0;
  if (uint32_t(dst - slot + 11u) < 23u) [[unlikely]] return 0;
  return matrix;
}

template <class S>
[[gnu::always_inline]] inline void Store(PPCContext& __restrict ctx, uint8_t* base, S& s, uint32_t x, uint32_t y,
                                         uint32_t z) {
  const uint32_t slot = ctx.r1.u32 - 16u, dst = ctx.r5.u32;
  if (!s.Note(slot, 12)) [[unlikely]] return;
  ::banjo::hot::Card(base, slot, 12);
  PutWord(base + slot, x);
  PutWord(base + slot + 4u, y);
  PutWord(base + slot + 8u, z);
  if (!s.Note(dst, 12)) [[unlikely]] return;
  ::banjo::hot::Card(base, dst, 12);
  PutWord(base + dst + 8u, z);
  PutWord(base + dst + 4u, y);
  PutWord(base + dst, x);
}

}

namespace n_822D9CB0 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kTransforms)) [[unlikely]] return false;
  const uint32_t matrix = transforms::Top(ctx, base);
  if (!matrix) [[unlikely]] return false;
  s.Hand(kTransforms, 0);
  const uint8_t* p = base + ctx.r4.u32;
  const uint8_t* m = base + matrix;
  ctx.fpscr.enableFlushMode();
  const float x = transforms::Float(p), y = transforms::Float(p + 4), z = transforms::Float(p + 8);
  float v[4];
  for (int c = 0; c < 4; ++c) {
    float a = transforms::Float(m + 32 + 4 * c) * z + transforms::Float(m + 48 + 4 * c);
    a = y * transforms::Float(m + 16 + 4 * c) + a;
    v[c] = x * transforms::Float(m + 4 * c) + a;
  }
  const float w = v[3];
  const float r0 = 1.0f / w;
  const float e0 = -(w * r0 - 1.0f);
  const float r1 = r0 * e0 + r0;
  const float e1 = -(w * r1 - 1.0f);
  const float r2 = r1 * e1 + r1;
  const float r = r1 == r1 ? r2 : r0;
  const uint32_t rx = transforms::Bits(v[0] * r), ry = transforms::Bits(v[1] * r), rz = transforms::Bits(v[2] * r);
  transforms::Store(ctx, base, s, rx, ry, rz);
  ctx.r3.u64 = ctx.r1.u64 - 16;
  ctx.r4.u64 = ctx.r1.u64 - 16;
  ctx.r10.u64 = ctx.r1.u64 - 16;
  ctx.r6.u64 = ry;
  ctx.r7.u64 = rx;
  ctx.r8.u64 = rz;
  ctx.r9.u64 = 8;
  return true;
}

}

namespace n_822D9DD8 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kTransforms)) [[unlikely]] return false;
  const uint32_t matrix = transforms::Top(ctx, base);
  if (!matrix) [[unlikely]] return false;
  s.Hand(kTransforms, 1);
  const uint8_t* p = base + ctx.r4.u32;
  const uint8_t* m = base + matrix;
  ctx.fpscr.enableFlushMode();
  const float x = transforms::Float(p), y = transforms::Float(p + 4), z = transforms::Float(p + 8);
  uint32_t v[3];
  for (int c = 0; c < 3; ++c) {
    float a = z * transforms::Float(m + 32 + 4 * c);
    a = y * transforms::Float(m + 16 + 4 * c) + a;
    v[c] = transforms::Bits(x * transforms::Float(m + 4 * c) + a);
  }
  transforms::Store(ctx, base, s, v[0], v[1], v[2]);
  ctx.r3.u64 = 4;
  ctx.r4.u64 = v[1];
  ctx.r6.u64 = v[0];
  ctx.r7.u64 = v[2];
  ctx.r8.u64 = 8;
  ctx.r9.u64 = ctx.r1.u64 - 16;
  ctx.r10.u64 = 16;
  return true;
}

}

namespace n_823EAFD8 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kBufferReset)) [[unlikely]] return false;
  const uint32_t block = ctx.r3.u32;
  if (!transforms::Low(block, 96) || (block & 3u)) [[unlikely]] return false;
  const uint8_t* b = base + block;
  const uint32_t count = transforms::Word(b + 64), length = transforms::Word(b + 72);
  if (count == 0) [[unlikely]] return false;
  const uint32_t buffers = count < 16 ? count : 16;
  const uint32_t stores = length > 1 ? length : 1;
  if (stores > 0x04000000u) [[unlikely]] return false;
  for (uint32_t i = 0; i < buffers; ++i) {
    const uint32_t p = transforms::Word(b + 4 * i);
    if (!transforms::Low(p, 4 * stores)) [[unlikely]] return false;
    if (uint64_t(p) + 4 * stores > block && p < block + 96u) [[unlikely]] return false;
  }
  s.Hand(kBufferReset, length);
  const double f13 = rex::ppc::SingleToDoubleAnyMode(transforms::Word(base + 0x82035340u));
  const double f0 = rex::ppc::SingleToDoubleAnyMode(transforms::Word(base + 0x820007CCu));
  const uint32_t first = __builtin_bswap32(transforms::Bits(rex::ppc::DoubleToSingleAnyMode(f13)));
  const uint32_t rest = __builtin_bswap32(transforms::Bits(rex::ppc::DoubleToSingleAnyMode(f0)));
  uint32_t last = 0;
  for (uint32_t i = 0; i < buffers; ++i) {
    if (!s.Note(block + 72u, 4)) [[unlikely]] return true;
    ::banjo::hot::Card(base, block + 72u, 4);
    const uint32_t p = transforms::Word(b + 4 * i);
    if (!s.Note(p, 4 * stores)) [[unlikely]] return true;
    ::banjo::hot::Card(base, p, 4 * stores);
    uint8_t* d = base + p;
    std::memcpy(d, &first, 4);
    uint32_t k = 1;
#if defined(__aarch64__)
    const uint32x4_t r4 = vdupq_n_u32(rest);
    for (; k + 4 <= stores; k += 4) vst1q_u8(d + 4 * k, vreinterpretq_u8_u32(r4));
#endif
    for (; k < stores; ++k) std::memcpy(d + 4 * k, &rest, 4);
    if (!s.Note(block + 80u + i, 1)) [[unlikely]] return true;
    ::banjo::hot::Card(base, block + 80u + i, 1);
    base[block + 80u + i] = 0;
    last = p + 4 * (stores - 1);
  }
  ctx.f13.f64 = f13;
  ctx.r6.u64 = length;
  ctx.r7.u64 = 0;
  ctx.r8.u64 = ctx.r3.u64 + 4ull * count;
  ctx.r9.u64 = count;
  ctx.r10.u64 = last;
  return true;
}

}

namespace n_827E7A40 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return n_824FBB50::Native(ctx, base, s);
}

}

namespace n_827E6F50 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return n_824FBC50::Native(ctx, base, s);
}

}

}

namespace banjo::hand {

}

namespace banjo::hand {

enum : uint32_t {
  kMemcpy = 0, kMemset = 1, kConstants = 2, kFlush = 3, kAudioFilter = 4, kXAudioMix = 5, kTransforms = 6, kBufferReset = 7,
  kNatives = 8
};
extern uint8_t g_state[kNatives];
uint8_t Init(uint32_t which);
[[gnu::always_inline]] inline bool On(uint32_t which) {
  const uint8_t state = g_state[which];
  if (state == 2) [[likely]] return true;
  return state == 0 && Init(which) == 2;
}

namespace n_8222CB90 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return flush::Runs<S, 4, 144>(ctx, base, s);
}
}

}
