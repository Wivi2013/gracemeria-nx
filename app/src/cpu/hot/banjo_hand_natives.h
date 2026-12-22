#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>

#include <rex/ppc/context.h>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#include "cpu/banjo_hot_common.h"
#ifndef REX_FMADDS
#include <rex/ppc/fma_single.h>
#define REX_FMADDS(a, b, c) rex::ppc::FmaddsSingle((a), (b), (c))
#endif
#include <rex/ppc/diet_ops.h>
#include <rex/ppc/vec_batch2.h>
#include <rex/ppc/vec_matrix.h>
#include "cpu/hot/renut_pack.h"

#if defined(SSASR_NO_AB)
#include "renut_engine/gpu/ssasr_no_ab.h"
#else
#include <atomic>
#include <rex/latched_switch.h>
namespace banjo::renut_gpu {
extern std::atomic<int> g_ab_off;
}
#endif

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
  kNatives = 24
};
extern uint8_t g_state[kNatives];
uint8_t Init(uint32_t which);
[[gnu::always_inline]] inline bool On(uint32_t which) {
  const uint8_t state = g_state[which];
  if (state == 2) [[likely]] return true;
  return state == 0 && Init(which) == 2;
}

namespace detail {

struct B16 {
  uint8_t b[16];
};
[[gnu::always_inline]] inline B16 L16(const uint8_t* p) {
  B16 v;
  std::memcpy(v.b, p, 16);
  return v;
}
[[gnu::always_inline]] inline void S16(uint8_t* p, const B16& v) { std::memcpy(p, v.b, 16); }

[[gnu::always_inline]] inline void CopySmall(uint8_t* d, const uint8_t* s, uint32_t n) {
  if (n >= 16) {
    if (n > 32) {
      const B16 a = L16(s), b = L16(s + 16), c = L16(s + n - 32), e = L16(s + n - 16);
      S16(d, a);
      S16(d + 16, b);
      S16(d + n - 32, c);
      S16(d + n - 16, e);
    } else {
      const B16 a = L16(s), e = L16(s + n - 16);
      S16(d, a);
      S16(d + n - 16, e);
    }
  } else if (n >= 8) {
    uint64_t a, e;
    std::memcpy(&a, s, 8);
    std::memcpy(&e, s + n - 8, 8);
    std::memcpy(d, &a, 8);
    std::memcpy(d + n - 8, &e, 8);
  } else if (n >= 4) {
    uint32_t a, e;
    std::memcpy(&a, s, 4);
    std::memcpy(&e, s + n - 4, 4);
    std::memcpy(d, &a, 4);
    std::memcpy(d + n - 4, &e, 4);
  } else if (n >= 2) {
    uint16_t a, e;
    std::memcpy(&a, s, 2);
    std::memcpy(&e, s + n - 2, 2);
    std::memcpy(d, &a, 2);
    std::memcpy(d + n - 2, &e, 2);
  } else {
    *d = *s;
  }
}

[[gnu::always_inline]] inline void CopyMedium(uint8_t* d, const uint8_t* s, uint32_t n) {
  const B16 a = L16(s), b = L16(s + 16), c = L16(s + 32), e = L16(s + 48);
  const B16 f = L16(s + n - 64), g = L16(s + n - 48), h = L16(s + n - 32), i = L16(s + n - 16);
  S16(d, a);
  S16(d + 16, b);
  S16(d + 32, c);
  S16(d + 48, e);
  S16(d + n - 64, f);
  S16(d + n - 48, g);
  S16(d + n - 32, h);
  S16(d + n - 16, i);
}

[[gnu::always_inline]] inline void FillSmall(uint8_t* d, uint8_t v, uint32_t n) {
  if (n >= 16) {
    B16 x;
    std::memset(x.b, v, 16);
    S16(d, x);
    S16(d + n - 16, x);
    if (n > 32) {
      S16(d + 16, x);
      S16(d + n - 32, x);
    }
  } else {
    const uint64_t x = uint64_t(v) * 0x0101010101010101ull;
    if (n >= 8) {
      std::memcpy(d, &x, 8);
      std::memcpy(d + n - 8, &x, 8);
    } else if (n >= 4) {
      std::memcpy(d, &x, 4);
      std::memcpy(d + n - 4, &x, 4);
    } else if (n >= 2) {
      std::memcpy(d, &x, 2);
      std::memcpy(d + n - 2, &x, 2);
    } else {
      *d = v;
    }
  }
}

[[gnu::always_inline]] inline bool Straight(uint32_t a, uint32_t n) {
  if (uint64_t(a) + n > 0x100000000ull) return false;
  return ::banjo::hot::PhysOff(a) == ::banjo::hot::PhysOff(a + n - 1u);
}

template <class S>
[[gnu::always_inline]] inline bool StoreWordsOfVector(uint8_t* base, S& s, uint32_t e0, const PPCVRegister& v) {
  if (!s.Note(e0, 16u)) return false;
  simde__m128i h = simde_mm_load_si128((const simde__m128i*)v.u8);
  switch ((e0 >> 2) & 3u) {
    case 1:
      h = simde_mm_shuffle_epi32(h, 0x93);
      break;
    case 2:
      h = simde_mm_shuffle_epi32(h, 0x4E);
      break;
    case 3:
      h = simde_mm_shuffle_epi32(h, 0x39);
      break;
    default:
      break;
  }
  simde_mm_storeu_si128((simde__m128i*)REX_RAW_ADDR(e0), REX_BSWAP128(h));
  REX_CARD(e0);
  REX_CARD(e0 + 4u);
  REX_CARD(e0 + 8u);
  REX_CARD(e0 + 12u);
  return true;
}

}

namespace n_82C111C0 {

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

namespace n_82C116F0 {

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

namespace constants {

template <class S>
[[gnu::always_inline]] inline bool Upload(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s,
                                          uint32_t first, uint32_t mask_offset) {
  if (!On(kConstants)) [[unlikely]] return false;
  if (ctx.r6.u64 >> 32) [[unlikely]] return false;
  const uint32_t count = ctx.r6.u32, src = ctx.r5.u32, mask = ctx.r3.u32 + mask_offset;
  const uint32_t dst = (((ctx.r4.u32 + first) << 4) + ctx.r3.u32) & ~15u;
  s.Hand(kConstants, count);
  if (mask > 0xFFFFFFF7u) [[unlikely]] return false;
  if (count > 0x0FFFFFFFu) [[unlikely]] return false;
  const uint32_t bytes = count << 4;
  if (count) {
    if (!detail::Straight(dst, bytes) || !detail::Straight(src, bytes)) [[unlikely]] return false;
    if (uint32_t(src - dst) < bytes || uint32_t(dst - src) < bytes) [[unlikely]] return false;
  }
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
  m |= __builtin_bswap64(ctx.r7.u64);
  std::memcpy(::banjo::hot::Raw(base, mask), &m, 8);
  return true;
}

}

namespace n_821FE108 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return constants::Upload(ctx, base, s, 120, 0);
}
}

namespace n_821FE230 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return constants::Upload(ctx, base, s, 376, 8);
}
}

namespace flush {

[[gnu::always_inline]] inline uint32_t Load32(uint8_t* base, uint32_t a) {
  uint32_t v;
  std::memcpy(&v, ::banjo::hot::Raw(base, a), 4);
  return __builtin_bswap32(v);
}
[[gnu::always_inline]] inline void Store32(uint8_t* p, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(p, &v, 4);
}
[[gnu::always_inline]] inline bool Overlap(uint32_t a, uint32_t n, uint32_t b, uint32_t m) {
  return uint64_t(a) < uint64_t(b) + m && uint64_t(b) < uint64_t(a) + n;
}

template <class S, uint32_t kUnit, uint32_t kFrame>
[[gnu::always_inline]] inline bool Runs(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kFlush)) [[unlikely]] return false;
  uint64_t m = ctx.r4.u64;
  if (m == 0) [[unlikely]] return false;
  const uint32_t device = ctx.r3.u32, reg0 = ctx.r5.u32, src = ctx.r6.u32, frame = ctx.r1.u32 - kFrame;
  constexpr uint32_t kShadow = 64u * kUnit;
  if (device > 0xFFFFE000u || frame > 0xFFFFE000u || src > 0xFFFFE000u) [[unlikely]] return false;
  if (kUnit == 64 && (src & 15u)) [[unlikely]] return false;
#if !defined(REX_BACK_CHAIN_ELIDE)
  if (!s.Note(frame, 4)) [[unlikely]] return true;
  Store32(::banjo::hot::Raw(base, frame), ctx.r1.u32);
#endif
  const uint32_t start = Load32(base, device + 48), limit = Load32(base, device + 52);
  constexpr uint32_t kWordsPerBit = kUnit / 4;
  const uint32_t bits = uint32_t(__builtin_popcountll(m));
  if (uint64_t(start) + 16u * bits + 4u * kWordsPerBit * bits + 12u >= limit) [[unlikely]] return false;
  if (limit > 0xFFFFFFE0u || (kUnit == 64 && (start & 3u))) [[unlikely]] return false;
  const uint32_t window = limit - start + 8u;
  if (Overlap(start, window, src, kShadow) || Overlap(start, window, device + 48, 8)) [[unlikely]] return false;
  if (::banjo::hot::PhysOff(start) != ::banjo::hot::PhysOff(limit + 7u) ||
      ::banjo::hot::PhysOff(src) != ::banjo::hot::PhysOff(src + kShadow - 1u))
    [[unlikely]] return false;
  s.Hand(kFlush, bits);
  uint8_t* const buffer = ::banjo::hot::Raw(base, start);
  const uint8_t* const shadow = ::banjo::hot::Raw(base, src);
  uint32_t wp = start;
  uint32_t bit = 0;
  do {
    const uint32_t zeros = uint32_t(__builtin_clzll(m));
    m <<= zeros;
    bit += zeros;
    const uint32_t length = ~m ? uint32_t(__builtin_clzll(~m)) : 64u;
    const uint32_t words = length * kWordsPerBit, bytes = words * 4u;
    uint32_t pads = 0;
    if (kUnit == 64) {
      const uint32_t at = wp & 15u;
      pads = at == 4 ? 1u : at == 0 ? 2u : at == 12 ? 3u : 0u;
    }
    const uint32_t run_bytes = 4u * pads + 4u + bytes;
    if (!s.Note(wp + 4u, run_bytes)) [[unlikely]] return true;
    ::banjo::hot::Card(base, wp + 4u, run_bytes);
    uint8_t* d = buffer + (wp - start) + 4;
    for (uint32_t k = 0; k < pads; ++k) {
      Store32(d, 0x80000000u);
      d += 4;
    }
    Store32(d, (((words - 1u) << 16) & 0xFFFF0000u) | (reg0 + bit * kWordsPerBit));
    d += 4;
    const uint8_t* p = shadow + size_t(bit) * kUnit;
    if (bytes <= 64) {
      detail::CopySmall(d, p, bytes);
    } else {
      std::memcpy(d, p, bytes);
    }
    wp += run_bytes;
    bit += length;
    m = length == 64 ? 0 : m << length;
  } while (m);
  if (!s.Note(device + 48, 4)) [[unlikely]] return true;
  ::banjo::hot::Card(base, device + 48, 4);
  Store32(::banjo::hot::Raw(base, device + 48), wp);
  return true;
}

}

namespace n_821FBC70 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return flush::Runs<S, 4, 144>(ctx, base, s);
}
}

namespace n_821FC1C8 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return flush::Runs<S, 64, 176>(ctx, base, s);
}
}

namespace audio_filter {

[[gnu::always_inline]] inline uint32_t Load32(uint8_t* base, uint32_t a) {
  uint32_t v;
  std::memcpy(&v, ::banjo::hot::Raw(base, a), 4);
  return __builtin_bswap32(v);
}
[[gnu::always_inline]] inline float LoadF(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  v = __builtin_bswap32(v);
  float f;
  std::memcpy(&f, &v, 4);
  return f;
}
[[gnu::always_inline]] inline void StoreF(uint8_t* p, float f) {
  uint32_t v;
  std::memcpy(&v, &f, 4);
  v = __builtin_bswap32(v);
  std::memcpy(p, &v, 4);
}
[[gnu::always_inline]] inline void Store32(uint8_t* p, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(p, &v, 4);
}
[[gnu::always_inline]] inline bool Overlap(uint32_t a, uint32_t n, uint32_t b, uint32_t m) {
  return uint64_t(a) < uint64_t(b) + m && uint64_t(b) < uint64_t(a) + n;
}

template <int kMode, uint32_t N>
[[gnu::always_inline]] inline void ChannelsN(uint8_t* samples, float q, float freq, float* low, float* band) {
  float l[N], b[N];
  for (uint32_t c = 0; c < N; ++c) {
    l[c] = low[c];
    b[c] = band[c];
  }
  const double dq = double(q), dfreq = double(freq), ndfreq = -dfreq;
  for (uint32_t i = 0; i < 256; ++i) {
    for (uint32_t c = 0; c < N; ++c) {
      uint8_t* at = samples + 1024u * c + 4u * i;
      const double d = double(LoadF(at) - l[c]);
      const float h = float(REX_FMADDS(dq, double(b[c]), -d));
      b[c] = float(REX_FMADDS(ndfreq, double(h), double(b[c])));
      l[c] = float(REX_FMADDS(dfreq, double(b[c]), double(l[c])));
      StoreF(at, kMode > 0 ? -h : kMode < 0 ? l[c] : b[c]);
    }
  }
  for (uint32_t c = 0; c < N; ++c) {
    low[c] = l[c];
    band[c] = b[c];
  }
}

template <int kMode>
[[gnu::always_inline]] inline void Channels(uint8_t* samples, uint32_t nch, float q, float freq, float* low,
                                            float* band) {
  switch (nch) {
  case 1: ChannelsN<kMode, 1>(samples, q, freq, low, band); break;
  case 2: ChannelsN<kMode, 2>(samples, q, freq, low, band); break;
  case 3: ChannelsN<kMode, 3>(samples, q, freq, low, band); break;
  case 4: ChannelsN<kMode, 4>(samples, q, freq, low, band); break;
  case 5: ChannelsN<kMode, 5>(samples, q, freq, low, band); break;
  default: ChannelsN<kMode, 6>(samples, q, freq, low, band); break;
  }
}

template <class S>
[[gnu::always_inline]] inline bool Run(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kAudioFilter)) [[unlikely]] return false;
  const uint32_t self = ctx.r3.u32, fb = ctx.r4.u32, sp = ctx.r1.u32, frame = sp - 112u;
  if (fb == 0 || self > 0xFFFFE000u || fb > 0xFFFFE000u || sp > 0xFFFFE000u || sp < 0x1000u) [[unlikely]]
    return false;
  const uint32_t w0 = Load32(base, fb + 12), w1 = Load32(base, fb + 16), samples = Load32(base, fb + 20);
  const uint32_t nch = (w0 >> 16) & 0xFFu;
  if (nch > 6) [[unlikely]] return false;
  if (::banjo::hot::PhysOff(self + 20) != ::banjo::hot::PhysOff(self + 83) ||
      ::banjo::hot::PhysOff(frame) != ::banjo::hot::PhysOff(sp - 1))
    [[unlikely]] return false;
  const uint32_t bytes = 1024u * nch;
  if (nch) {
    if (samples > 0xFFFFFFFFu - bytes || ::banjo::hot::PhysOff(samples) != ::banjo::hot::PhysOff(samples + bytes - 1) ||
        Overlap(samples, bytes, self + 20, 64) || Overlap(samples, bytes, frame, 112))
      [[unlikely]] return false;
  }
  s.Hand(kAudioFilter, nch);
#if !defined(REX_LR_MOVES_ELIDE)
  if (!s.Note(sp - 8, 4)) [[unlikely]] return true;
  Store32(::banjo::hot::Raw(base, sp - 8), uint32_t(ctx.lr));
#endif
#if !defined(REX_NV_SAVES_ELIDE)
  if (!s.Note(sp - 16, 8)) [[unlikely]] return true;
  std::memset(::banjo::hot::Raw(base, sp - 16), 0, 8);
#endif
#if !defined(REX_BACK_CHAIN_ELIDE)
  if (!s.Note(frame, 4)) [[unlikely]] return true;
  Store32(::banjo::hot::Raw(base, frame), sp);
#endif
  if (!s.Note(frame + 80, 12)) [[unlikely]] return true;
  ::banjo::hot::Card(base, frame + 80, 12);
  uint8_t* const out = ::banjo::hot::Raw(base, frame + 80);
  Store32(out, w0);
  Store32(out + 4, w1);
  Store32(out + 8, samples);
  uint8_t* const f = ::banjo::hot::Raw(base, self);
  float low[6], band[6];
  if (f[24] != 0) {
    ctx.fpscr.disableFlushMode();
    if (!s.Note(self + 32, 48)) [[unlikely]] return true;
    ::banjo::hot::Card(base, self + 32, 48);
    std::memset(f + 32, 0, 48);
  }
  if (nch) {
    ctx.fpscr.disableFlushMode();
    for (uint32_t c = 0; c < nch; ++c) {
      low[c] = LoadF(f + 32 + 4 * c);
      band[c] = LoadF(f + 56 + 4 * c);
    }
    const float q = LoadF(f + 28), freq = LoadF(f + 80);
    const int32_t mode = int32_t(Load32(base, self + 20));
    if (!s.Note(samples, bytes) || !s.Note(self + 32, 4 * nch) || !s.Note(self + 56, 4 * nch)) [[unlikely]]
      return true;
    ::banjo::hot::Card(base, samples, bytes);
    ::banjo::hot::Card(base, self + 32, 4 * nch);
    ::banjo::hot::Card(base, self + 56, 4 * nch);
    uint8_t* const p = ::banjo::hot::Raw(base, samples);
    if (mode > 0)
      Channels<1>(p, nch, q, freq, low, band);
    else if (mode < 0)
      Channels<-1>(p, nch, q, freq, low, band);
    else
      Channels<0>(p, nch, q, freq, low, band);
    for (uint32_t c = 0; c < nch; ++c) {
      StoreF(f + 32 + 4 * c, low[c]);
      StoreF(f + 56 + 4 * c, band[c]);
    }
  }
  ctx.r3.u64 = 0;
  return true;
}

}

namespace n_82B6B258 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return audio_filter::Run(ctx, base, s);
}
}

namespace n_rex_XAudioMixFrameBufferChannel {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kXAudioMix)) [[unlikely]] return false;
  const uint32_t dst = ctx.r3.u32, src = ctx.r4.u32, gain = ctx.r5.u32 & ~15u, step = ctx.r6.u32 & ~15u;
  if (((dst | src) & 15u) || !detail::Straight(dst, 1024) || !detail::Straight(src, 1024) ||
      !detail::Straight(gain, 16) || !detail::Straight(step, 16)) [[unlikely]]
    return false;
  s.Hand(kXAudioMix, 256);
#if !defined(REX_NV_SAVES_ELIDE)
  {
    const uint32_t slot = ctx.r1.u32 - 8u;
    if (!s.Note(slot, 8)) [[unlikely]] return true;
    std::memset(::banjo::hot::Raw(base, slot), 0, 8);
  }
#endif
  ctx.fpscr.enableFlushMode();
  if (!s.Note(dst, 1024)) [[unlikely]] return true;
  ::banjo::hot::Card(base, dst, 1024);
  uint8_t* d = ::banjo::hot::Raw(base, dst);
  const uint8_t* p = ::banjo::hot::Raw(base, src);
#if defined(__aarch64__)
  auto load = [](const uint8_t* at) { return vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(at))); };
  auto store = [](uint8_t* at, float32x4_t v) { vst1q_u8(at, vrev32q_u8(vreinterpretq_u8_f32(v))); };
  const float32x4_t sv = load(::banjo::hot::Raw(base, step));
  const float32x4_t s2 = vaddq_f32(sv, sv);
  float32x4_t g0 = load(::banjo::hot::Raw(base, gain));
  float32x4_t g1 = vaddq_f32(g0, sv);
  float32x4_t g2 = vaddq_f32(g0, s2);
  float32x4_t g3 = vaddq_f32(g0, vaddq_f32(s2, sv));
  const float32x4_t s4 = vaddq_f32(s2, s2);
#if defined(REX_VMX_FUSED_MADD)
  auto madd = [](float32x4_t a, float32x4_t g, float32x4_t b) { return vfmaq_f32(b, a, g); };
#else
  auto madd = [](float32x4_t a, float32x4_t g, float32x4_t b) { return vaddq_f32(vmulq_f32(a, g), b); };
#endif
  for (uint32_t block = 0; block < 16; ++block, d += 64, p += 64) {
    const float32x4_t a0 = load(p), a1 = load(p + 16), a2 = load(p + 32), a3 = load(p + 48);
    const float32x4_t b0 = load(d), b1 = load(d + 16), b2 = load(d + 32), b3 = load(d + 48);
    store(d, madd(a0, g0, b0));
    store(d + 16, madd(a1, g1, b1));
    store(d + 32, madd(a2, g2, b2));
    store(d + 48, madd(a3, g3, b3));
    g0 = vaddq_f32(g0, s4);
    g1 = vaddq_f32(g1, s4);
    g2 = vaddq_f32(g2, s4);
    g3 = vaddq_f32(g3, s4);
  }
#else
  auto load = [](const uint8_t* at, float out[4]) {
    for (uint32_t k = 0; k < 4; ++k)
      out[k] = audio_filter::LoadF(at + 4 * k);
  };
  float sv[4], g[4][4], s4[4];
  load(::banjo::hot::Raw(base, step), sv);
  load(::banjo::hot::Raw(base, gain), g[0]);
  for (uint32_t k = 0; k < 4; ++k) {
    const float s2 = sv[k] + sv[k];
    g[1][k] = g[0][k] + sv[k];
    g[2][k] = g[0][k] + s2;
    g[3][k] = g[0][k] + (s2 + sv[k]);
    s4[k] = s2 + s2;
  }
  for (uint32_t block = 0; block < 16; ++block, d += 64, p += 64) {
    float a[4][4], b[4][4];
    for (uint32_t v = 0; v < 4; ++v) {
      load(p + 16 * v, a[v]);
      load(d + 16 * v, b[v]);
    }
    for (uint32_t v = 0; v < 4; ++v) {
      for (uint32_t k = 0; k < 4; ++k) {
        const float product = a[v][k] * g[v][k];
        audio_filter::StoreF(d + 16 * v + 4 * k, product + b[v][k]);
        g[v][k] = g[v][k] + s4[k];
      }
    }
  }
#endif
  return true;
}

}

namespace katamari {

[[gnu::always_inline]] inline bool KOn(uint32_t which) {
  return On(which) && ::banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) != 69;
}

[[gnu::always_inline]] inline bool Snan(uint32_t w) { return (w & 0x7FC00000u) == 0x7F800000u && (w & 0x003FFFFFu); }

[[gnu::always_inline]] inline uint32_t LoadW(const uint8_t* p) {
  uint32_t w;
  std::memcpy(&w, p, 4);
  return __builtin_bswap32(w);
}

[[gnu::always_inline]] inline double WidenF(uint32_t w) { return ::rex::ppc::SingleToDoublePure(w); }

[[gnu::always_inline]] inline simde__m128i Reverse16(simde__m128i v) {
  return simde_mm_shuffle_epi8(v, simde_mm_set_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15));
}
[[gnu::always_inline]] inline simde__m128i LoadV(const uint8_t* p) {
  return Reverse16(simde_mm_loadu_si128(reinterpret_cast<const simde__m128i*>(p)));
}
[[gnu::always_inline]] inline void StoreV(uint8_t* p, simde__m128i v) {
  simde_mm_storeu_si128(reinterpret_cast<simde__m128i*>(p), Reverse16(v));
}
[[gnu::always_inline]] inline simde__m128i Dp(simde__m128i a, simde__m128i b) {
  return simde_mm_castps_si128(simde_mm_dp_ps(simde_mm_castsi128_ps(a), simde_mm_castsi128_ps(b), 0xFF));
}
[[gnu::always_inline]] inline void PutV(PPCVRegister& r, simde__m128i v) {
  simde_mm_store_si128(reinterpret_cast<simde__m128i*>(r.u8), v);
}
[[gnu::always_inline]] inline simde__m128i MatRow(simde__m128i b, simde__m128i a0, simde__m128i a1, simde__m128i a2,
                                                  simde__m128i a3) {
  return simde_mm_castps_si128(::rex::ppc::VecMatRow(simde_mm_castsi128_ps(b), simde_mm_castsi128_ps(a3), simde_mm_castsi128_ps(a2),
                                                     simde_mm_castsi128_ps(a1), simde_mm_castsi128_ps(a0)));
}
[[gnu::always_inline]] inline simde__m128i DpPair(simde__m128i a, simde__m128i x, simde__m128i y) {
  return simde_mm_castps_si128(::rex::ppc::DpPair(::rex::ppc::DpProd<0xFF>(simde_mm_castsi128_ps(a), simde_mm_castsi128_ps(x)),
                                                  ::rex::ppc::DpProd<0xFF>(simde_mm_castsi128_ps(a), simde_mm_castsi128_ps(y))));
}
[[gnu::always_inline]] inline simde__m128i SnanLanes(simde__m128i w) {
  const simde__m128i exp = simde_mm_cmpeq_epi32(simde_mm_and_si128(w, simde_mm_set1_epi32(0x7FC00000)), simde_mm_set1_epi32(0x7F800000));
  const simde__m128i none = simde_mm_cmpeq_epi32(simde_mm_and_si128(w, simde_mm_set1_epi32(0x003FFFFF)), simde_mm_setzero_si128());
  return simde_mm_andnot_si128(none, exp);
}
[[gnu::always_inline]] inline bool AnyLane(simde__m128i m) {
#if defined(__aarch64__)
  return vmaxvq_u32(vreinterpretq_u32_s64(simde__m128i_to_neon_i64(m))) != 0;
#else
  return simde_mm_testz_si128(m, m) == 0;
#endif
}
[[gnu::always_inline]] inline bool SnanBytes(const uint8_t* p) {
  const simde__m128i exp = simde_mm_set1_epi32(0x0000C07F), inf = simde_mm_set1_epi32(0x0000807F);
  const simde__m128i mant = simde_mm_set1_epi32(int32_t(0xFFFF3F00u)), zero = simde_mm_setzero_si128();
  simde__m128i any = zero;
  for (int k = 0; k < 4; ++k) {
    const simde__m128i w = simde_mm_loadu_si128(reinterpret_cast<const simde__m128i*>(p + 16 * k));
    any = simde_mm_or_si128(any, simde_mm_andnot_si128(simde_mm_cmpeq_epi32(simde_mm_and_si128(w, mant), zero),
                                                       simde_mm_cmpeq_epi32(simde_mm_and_si128(w, exp), inf)));
  }
  return AnyLane(any);
}

template <class S>
[[gnu::always_inline]] inline bool MatMul(PPCContext& __restrict ctx, uint8_t* base, S& s, uint32_t a_va,
                                          uint32_t which) {
  if (!KOn(which)) [[unlikely]] return false;
  const uint32_t dst = ctx.r3.u32, b_va = ctx.r4.u32;
  if (!detail::Straight(dst, 64) || !detail::Straight(a_va, 64) || !detail::Straight(b_va, 64)) [[unlikely]]
    return false;
  s.Hand(which, 64);
  const uint8_t* pa = ::banjo::hot::Raw(base, a_va);
  const uint8_t* pb = ::banjo::hot::Raw(base, b_va);
#if !defined(RENUT_HAND_MATRIX_DOTS)
  const simde__m128i a0 = LoadV(pa), a1 = LoadV(pa + 16), a2 = LoadV(pa + 32), a3 = LoadV(pa + 48);
  const simde__m128i b0 = LoadV(pb), b1 = LoadV(pb + 16), b2 = LoadV(pb + 32), b3 = LoadV(pb + 48);
  const simde__m128i t8 = simde_mm_unpackhi_epi32(a2, a0), t6 = simde_mm_unpacklo_epi32(a2, a0);
  const simde__m128i t7 = simde_mm_unpackhi_epi32(a3, a1), t5 = simde_mm_unpacklo_epi32(a3, a1);
  const simde__m128i c10 = simde_mm_unpackhi_epi32(t7, t8), c9 = simde_mm_unpackhi_epi32(t5, t6);
  const simde__m128i c8 = simde_mm_unpacklo_epi32(t7, t8), c7 = simde_mm_unpacklo_epi32(t5, t6);
  ctx.fpscr.enableFlushMode();
  const simde__m128i v0 = MatRow(b0, a0, a1, a2, a3), v13 = MatRow(b1, a0, a1, a2, a3);
  const simde__m128i v12 = MatRow(b2, a0, a1, a2, a3), v11 = MatRow(b3, a0, a1, a2, a3);
  const simde__m128i v1 = Dp(b0, c8), v2 = Dp(b1, c9), v3 = Dp(b0, c9), v4 = Dp(b2, c10);
  const simde__m128i v5 = DpPair(b2, c7, c8), v6 = DpPair(b1, c9, c10);
  const simde__m128i v7 = Dp(b3, c7), v8 = Dp(b3, c8), v9 = Dp(b3, c9), v10 = DpPair(b3, c7, c8);
#else
  simde__m128i v12 = LoadV(pa), v11 = LoadV(pa + 16), v10 = LoadV(pa + 32), v9 = LoadV(pa + 48);
  simde__m128i v0 = LoadV(pb), v13 = LoadV(pb + 16);
  simde__m128i v8 = simde_mm_unpackhi_epi32(v10, v12);
  simde__m128i v6 = simde_mm_unpacklo_epi32(v10, v12);
  simde__m128i v7 = simde_mm_unpackhi_epi32(v9, v11);
  simde__m128i v5 = simde_mm_unpacklo_epi32(v9, v11);
  v12 = LoadV(pb + 32);
  v11 = LoadV(pb + 48);
  v10 = simde_mm_unpackhi_epi32(v7, v8);
  v9 = simde_mm_unpackhi_epi32(v5, v6);
  v8 = simde_mm_unpacklo_epi32(v7, v8);
  v7 = simde_mm_unpacklo_epi32(v5, v6);
  ctx.fpscr.enableFlushMode();
  v6 = Dp(v0, v10);
  simde__m128i v3 = Dp(v0, v9);
  simde__m128i v1 = Dp(v0, v8);
  v0 = Dp(v0, v7);
  v5 = Dp(v13, v10);
  simde__m128i v2 = Dp(v13, v9);
  const simde__m128i v31 = Dp(v13, v8);
  v13 = Dp(v13, v7);
  simde__m128i v4 = Dp(v12, v10);
  const simde__m128i v30 = Dp(v12, v7);
  const simde__m128i v29 = Dp(v12, v8);
  v12 = Dp(v12, v9);
  v7 = Dp(v11, v7);
  v8 = Dp(v11, v8);
  v9 = Dp(v11, v9);
  v11 = Dp(v11, v10);
  v10 = simde_mm_unpackhi_epi32(v3, v6);
  v0 = simde_mm_unpackhi_epi32(v0, v1);
  v6 = simde_mm_unpackhi_epi32(v2, v5);
  v0 = simde_mm_unpackhi_epi32(v0, v10);
  v13 = simde_mm_unpackhi_epi32(v13, v31);
  v5 = simde_mm_unpackhi_epi32(v30, v29);
  v12 = simde_mm_unpackhi_epi32(v12, v4);
  v13 = simde_mm_unpackhi_epi32(v13, v6);
  v10 = simde_mm_unpackhi_epi32(v7, v8);
  v12 = simde_mm_unpackhi_epi32(v5, v12);
  v11 = simde_mm_unpackhi_epi32(v9, v11);
  v11 = simde_mm_unpackhi_epi32(v10, v11);
#endif
  if (!s.Note(dst, 64)) [[unlikely]] return true;
  ::banjo::hot::Card(base, dst, 64);
  uint8_t* d = ::banjo::hot::Raw(base, dst);
  StoreV(d, v0);
  StoreV(d + 16, v13);
  StoreV(d + 32, v12);
  StoreV(d + 48, v11);
  ctx.r8.s64 = 64;
  ctx.r9.s64 = 16;
  ctx.r10.s64 = 32;
  PutV(ctx.v0, v0);
  PutV(ctx.v1, v1);
  PutV(ctx.v2, v2);
  PutV(ctx.v3, v3);
  PutV(ctx.v4, v4);
  PutV(ctx.v5, v5);
  PutV(ctx.v6, v6);
  PutV(ctx.v7, v7);
  PutV(ctx.v8, v8);
  PutV(ctx.v9, v9);
  PutV(ctx.v10, v10);
  PutV(ctx.v11, v11);
  PutV(ctx.v12, v12);
  PutV(ctx.v13, v13);
  return true;
}

}

namespace n_82759C98 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kMatCopy)) [[unlikely]] return false;
  const uint32_t dst = ctx.r3.u32, src = ctx.r4.u32;
  if (uint32_t(dst - src - 1u) < 63u) [[unlikely]] return false;
  if (!detail::Straight(dst, 64) || !detail::Straight(src, 64)) [[unlikely]] return false;
  const uint8_t* p = ::banjo::hot::Raw(base, src);
#if !defined(RENUT_HAND_SNAN_WORDS)
  if (katamari::SnanBytes(p)) [[unlikely]] return false;
#else
  uint32_t nan = 0;
  for (uint32_t k = 0; k < 16; ++k) nan |= uint32_t(katamari::Snan(katamari::LoadW(p + 4 * k)));
  if (nan) [[unlikely]] return false;
#endif
  s.Hand(kMatCopy, 64);
  if (!s.Note(dst, 64)) [[unlikely]] return true;
  ::banjo::hot::Card(base, dst, 64);
  detail::CopySmall(::banjo::hot::Raw(base, dst), p, 64);
  return true;
}

}

namespace n_827598C0 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return katamari::MatMul(ctx, base, s, ctx.r3.u32, kMatMul);
}

}

namespace n_82759780 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return katamari::MatMul(ctx, base, s, ctx.r5.u32, kMatMul);
}

}

namespace n_82759D20 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kMatTranslation)) [[unlikely]] return false;
  const uint32_t dst = ctx.r3.u32, src = ctx.r4.u32;
  if (!detail::Straight(dst, 64) || !detail::Straight(src, 12)) [[unlikely]] return false;
  if (uint32_t(src - dst) < 64u || uint32_t(dst - src) < 12u) [[unlikely]] return false;
  if (uint32_t(0x82000B34u + 7u - dst) < 64u + 7u) [[unlikely]] return false;
  const uint32_t one = katamari::LoadW(::banjo::hot::Raw(base, 0x82000B38u));
  const uint32_t zero = katamari::LoadW(::banjo::hot::Raw(base, 0x82000B34u));
  const uint8_t* p = ::banjo::hot::Raw(base, src);
  const uint32_t x = katamari::LoadW(p), y = katamari::LoadW(p + 4), z = katamari::LoadW(p + 8);
  if (katamari::Snan(one) | katamari::Snan(zero) | katamari::Snan(x) | katamari::Snan(y) | katamari::Snan(z))
    [[unlikely]] return false;
  s.Hand(kMatTranslation, 64);
  const uint32_t words[16] = {one, zero, zero, zero, zero, one, zero, zero, zero, zero, one, zero, x, y, z, one};
  if (!s.Note(dst, 64)) [[unlikely]] return true;
  ::banjo::hot::Card(base, dst, 64);
  uint8_t* d = ::banjo::hot::Raw(base, dst);
  for (uint32_t k = 0; k < 16; ++k) {
    const uint32_t be = __builtin_bswap32(words[k]);
    std::memcpy(d + 4 * k, &be, 4);
  }
  ctx.f13.f64 = katamari::WidenF(one);
  return true;
}

}

namespace n_827E7A40 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return n_82C116F0::Native(ctx, base, s);
}

}

namespace n_827E6F50 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return n_82C111C0::Native(ctx, base, s);
}

}

namespace n_827595D0 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kMatIdentity)) [[unlikely]] return false;
  const uint32_t dst = ctx.r3.u32;
  if (!detail::Straight(dst, 64)) [[unlikely]] return false;
  if (uint32_t(0x82000B34u + 7u - dst) < 64u + 7u) [[unlikely]] return false;
  const uint32_t one = katamari::LoadW(::banjo::hot::Raw(base, 0x82000B38u));
  const uint32_t zero = katamari::LoadW(::banjo::hot::Raw(base, 0x82000B34u));
  if (katamari::Snan(one) | katamari::Snan(zero)) [[unlikely]] return false;
  s.Hand(kMatIdentity, 64);
  if (!s.Note(dst, 64)) [[unlikely]] return true;
  ::banjo::hot::Card(base, dst, 64);
  uint8_t* d = ::banjo::hot::Raw(base, dst);
  const uint32_t be_one = __builtin_bswap32(one), be_zero = __builtin_bswap32(zero);
  for (uint32_t k = 0; k < 16; ++k) std::memcpy(d + 4 * k, (k % 5 == 0) ? &be_one : &be_zero, 4);
  ctx.f13.f64 = katamari::WidenF(one);
  return true;
}

}

namespace n_82759A00 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!katamari::KOn(kMatCompare)) [[unlikely]] return false;
  const uint32_t a_va = ctx.r3.u32, b_va = ctx.r4.u32, slot = ctx.r1.u32 - 16u;
  if (!detail::Straight(a_va, 64) || !detail::Straight(b_va, 64) || !detail::Straight(slot, 4)) [[unlikely]]
    return false;
  if (uint32_t(slot + 3u - a_va) < 64u + 3u || uint32_t(slot + 3u - b_va) < 64u + 3u) [[unlikely]] return false;
  s.Hand(kMatCompare, 64);
  ctx.fpscr.disableFlushMode();
  const uint8_t* pa = ::banjo::hot::Raw(base, a_va);
  const uint8_t* pb = ::banjo::hot::Raw(base, b_va);
  const uint32_t eps_bits = 0x350637BDu;
  float eps_f;
  std::memcpy(&eps_f, &eps_bits, 4);
  const double eps = double(eps_f);
  uint32_t k = 0, masked = 0;
  double a_k = 0.0, abs_k = 0.0;
  bool all = true;
  for (;; ++k) {
    float fa, fb;
    const uint32_t wa = katamari::LoadW(pa + 4 * k), wb = katamari::LoadW(pb + 4 * k);
    std::memcpy(&fa, &wa, 4);
    std::memcpy(&fb, &wb, 4);
    a_k = double(fa);
    const double diff = REX_FSUBS(double(fb), a_k);
    const float single = float(diff);
    uint32_t bits;
    std::memcpy(&bits, &single, 4);
    masked = bits & 0x7FFFFFFFu;
    float abs_f;
    std::memcpy(&abs_f, &masked, 4);
    abs_k = double(abs_f);
    if (!(abs_k < eps)) {
      all = false;
      break;
    }
    if (k == 15) break;
  }
  if (!s.Note(slot, 4)) [[unlikely]] return true;
  const uint32_t be = __builtin_bswap32(masked);
  std::memcpy(::banjo::hot::Raw(base, slot), &be, 4);
  ctx.f13.f64 = abs_k;
  if (k != 0) ctx.f12.f64 = a_k;
  ctx.r3.u64 = all ? 1u : 0u;
  return true;
}

}

namespace n_827E73A8 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kCopyWords)) [[unlikely]] return false;
  if (ctx.r5.u64 >> 32) [[unlikely]] return false;
  const uint32_t dst = ctx.r3.u32, src = ctx.r4.u32, n = ctx.r5.u32;
  s.Hand(kCopyWords, n);
  if (n == 0) return true;
  if (uint32_t(dst - src - 1u) < n - 1u) [[unlikely]] return false;
  if (!detail::Straight(dst, n) || !detail::Straight(src, n)) [[unlikely]] return false;
  if (!s.Note(dst, n)) [[unlikely]] return true;
  ::banjo::hot::Card(base, dst, n);
  uint8_t* d = ::banjo::hot::Raw(base, dst);
  const uint8_t* p = ::banjo::hot::Raw(base, src);
  if (n <= 64)
    detail::CopySmall(d, p, n);
  else if (n <= 128)
    detail::CopyMedium(d, p, n);
  else
    std::memmove(d, p, n);
  return true;
}

}

namespace n_8266AF60 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!katamari::KOn(kStringHash)) [[unlikely]] return false;
  const uint32_t at = ctx.r3.u32;
  if (!detail::Straight(at, 4)) [[unlikely]] return false;
  const uint32_t str = katamari::LoadW(::banjo::hot::Raw(base, at));
  if (str >= 0xDFFF0000u) [[unlikely]] return false;
  const uint8_t* p = ::banjo::hot::Raw(base, str);
  uint64_t r8 = ctx.r8.u64, r9 = 0, r10 = p[0];
  uint32_t k = 0;
  while (r10 != 0) {
    r9 = r10 + r9;
    ++k;
    r8 = uint32_t(uint32_t(r9) << 10);
    r9 = r8 + r9;
    if (k >= 0x10000u) [[unlikely]] return false;
    r10 = p[k];
    r8 = uint32_t(r9) >> 6;
    r9 = r8 ^ r9;
  }
  s.Hand(kStringHash, k);
  uint64_t r11 = uint32_t(uint32_t(r9) << 3);
  r11 = r9 + r11;
  r10 = uint32_t(r11) >> 11;
  r11 = r10 ^ r11;
  r10 = uint32_t(uint32_t(r11) << 15);
  ctx.r3.u64 = r10 + r11;
  ctx.r8.u64 = r8;
  ctx.r9.u64 = r9;
  ctx.r10.u64 = r10;
  return true;
}

}

namespace n_8271FAD0 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!katamari::KOn(kVec4Update)) [[unlikely]] return false;
  if (ctx.r4.s32 == -1) return true;
  const uint32_t holder = ctx.r3.u32 + 372u, src = ctx.r5.u32;
  if (!detail::Straight(holder, 4) || !detail::Straight(src, 16)) [[unlikely]] return false;
  const uint32_t table_ptr = katamari::LoadW(::banjo::hot::Raw(base, holder)) + 16u;
  if (!detail::Straight(table_ptr, 4)) [[unlikely]] return false;
  const uint64_t r10a = uint32_t(ctx.r4.u32 << 3);
  const uint64_t r10b = ctx.r4.u64 + r10a;
  const uint32_t offset = uint32_t(uint32_t(r10b) << 3);
  const uint32_t el = uint32_t(uint64_t(katamari::LoadW(::banjo::hot::Raw(base, table_ptr))) + offset);
  if (!detail::Straight(el, 70)) [[unlikely]] return false;
  if (uint32_t(src - el) < 70u || uint32_t(el - src) < 16u) [[unlikely]] return false;
  ctx.fpscr.disableFlushMode();
  s.Hand(kVec4Update, 16);
  const uint8_t* ps = ::banjo::hot::Raw(base, src);
  uint8_t* pe = ::banjo::hot::Raw(base, el);
  uint32_t ws[4], we[4];
  for (uint32_t k = 0; k < 4; ++k) {
    ws[k] = katamari::LoadW(ps + 4 * k);
    we[k] = katamari::LoadW(pe + 4 * k);
  }
  auto widen = [](uint32_t w) {
    float f;
    std::memcpy(&f, &w, 4);
    return double(f);
  };
  bool equal = true;
  uint32_t k = 0;
  for (; k < 4; ++k) {
    ctx.f13.f64 = widen(we[k]);
    if (k) ctx.f12.f64 = widen(ws[k]);
    if (!(ctx.f13.f64 == (k ? ctx.f12.f64 : widen(ws[0])))) {
      equal = false;
      break;
    }
  }
  if (equal) {
    const uint32_t state = katamari::LoadW(pe + 64);
    if (state == 4u) {
      ctx.r10.u64 = state;
      return true;
    }
  }
  if (!s.Note(el, 16) || !s.Note(el + 64u, 6)) [[unlikely]] return true;
  ::banjo::hot::Card(base, el, 70);
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t be = __builtin_bswap32(::rex::ppc::QuietSingleBits(ws[i]));
    std::memcpy(pe + 4 * i, &be, 4);
  }
  const uint32_t four = __builtin_bswap32(4u);
  std::memcpy(pe + 64, &four, 4);
  uint16_t count;
  std::memcpy(&count, pe + 68, 2);
  const uint64_t next = uint64_t(__builtin_bswap16(count)) + 1u;
  const uint16_t be16 = __builtin_bswap16(uint16_t(next));
  std::memcpy(pe + 68, &be16, 2);
  ctx.r10.u64 = next;
  return true;
}

}

namespace katamari {

[[gnu::always_inline]] inline bool Overlap(uint32_t a, uint32_t n, uint32_t b, uint32_t m) {
  return uint32_t(a - b) < m || uint32_t(b - a) < n;
}

[[gnu::always_inline]] inline void StoreW(uint8_t* p, uint32_t w) {
  const uint32_t be = __builtin_bswap32(w);
  std::memcpy(p, &be, 4);
}

[[gnu::always_inline]] inline uint32_t FloatBits(double d) {
  const float f = float(d);
  uint32_t w;
  std::memcpy(&w, &f, 4);
  return w;
}

[[gnu::always_inline]] inline double Round1(double d) { return double(float(d)); }

#if defined(REX_FPCR_ONE_MODE) && defined(REX_FPCR_SET_AT_START)
#define KATAMARI_NO_MODE_SWITCH 1
#endif
#if defined(KATAMARI_NO_MODE_SWITCH)
[[gnu::always_inline]] inline void Fence() {}
#else
[[gnu::always_inline]] inline void Fence() { __asm__ __volatile__("" ::: "memory"); }
#endif

template <class T>
[[gnu::always_inline]] inline void Pin([[maybe_unused]] T& x) {
#if defined(KATAMARI_NO_MODE_SWITCH)
#elif defined(__aarch64__)
  __asm__ __volatile__("" : "+w"(x));
#elif defined(__x86_64__) || defined(_M_X64)
  __asm__ __volatile__("" : "+x"(x));
#endif
}
[[gnu::always_inline]] inline void PinW([[maybe_unused]] uint32_t& x) {
#if !defined(KATAMARI_NO_MODE_SWITCH)
  __asm__ __volatile__("" : "+r"(x));
#endif
}

}

namespace n_827596B0 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!katamari::KOn(kMatProduct)) [[unlikely]] return false;
  const uint32_t dst = ctx.r3.u32 & ~15u, a = ctx.r4.u32 & ~15u, b = ctx.r5.u32 & ~15u;
  if (!detail::Straight(dst, 64) || !detail::Straight(a, 64) || !detail::Straight(b, 64)) [[unlikely]] return false;
  s.Hand(kMatProduct, 64);
  using katamari::Dp;
  using katamari::LoadV;
  const uint8_t* pa = ::banjo::hot::Raw(base, a);
  const uint8_t* pb = ::banjo::hot::Raw(base, b);
  ctx.fpscr.enableFlushMode();
  katamari::Fence();
#if !defined(RENUT_HAND_MATRIX_DOTS)
  const simde__m128i b0 = LoadV(pb), b1 = LoadV(pb + 16), b2 = LoadV(pb + 32), b3 = LoadV(pb + 48);
  const simde__m128i row0 = katamari::MatRow(LoadV(pa), b0, b1, b2, b3), row1 = katamari::MatRow(LoadV(pa + 16), b0, b1, b2, b3);
  const simde__m128i row2 = katamari::MatRow(LoadV(pa + 32), b0, b1, b2, b3), row3 = katamari::MatRow(LoadV(pa + 48), b0, b1, b2, b3);
#else
  simde__m128i v11 = LoadV(pb), v0 = LoadV(pa), v10 = LoadV(pb + 16), v9 = LoadV(pb + 32), v8 = LoadV(pb + 48);
  simde__m128i v5 = simde_mm_unpacklo_epi32(v9, v11);
  simde__m128i v7 = simde_mm_unpackhi_epi32(v9, v11);
  simde__m128i v13 = LoadV(pa + 16);
  simde__m128i v6 = simde_mm_unpackhi_epi32(v8, v10);
  simde__m128i v12 = LoadV(pa + 32);
  simde__m128i v4 = simde_mm_unpacklo_epi32(v8, v10);
  v11 = LoadV(pa + 48);
  v10 = simde_mm_unpackhi_epi32(v6, v7);
  v9 = simde_mm_unpacklo_epi32(v6, v7);
  v8 = simde_mm_unpackhi_epi32(v4, v5);
  v7 = simde_mm_unpacklo_epi32(v4, v5);
  v6 = Dp(v0, v10);
  v5 = Dp(v0, v9);
  v4 = Dp(v0, v8);
  v0 = Dp(v0, v7);
  simde__m128i v3 = Dp(v13, v9);
  const simde__m128i v2 = Dp(v13, v7);
  const simde__m128i v1 = Dp(v13, v8);
  v13 = Dp(v13, v10);
  v6 = simde_mm_unpackhi_epi32(v4, v6);
  v4 = Dp(v12, v9);
  v0 = simde_mm_unpackhi_epi32(v0, v5);
  v9 = Dp(v11, v9);
  v5 = simde_mm_unpackhi_epi32(v2, v3);
  v3 = Dp(v12, v8);
  v8 = Dp(v11, v8);
  v0 = simde_mm_unpackhi_epi32(v0, v6);
  v6 = Dp(v12, v7);
  v12 = Dp(v12, v10);
  v13 = simde_mm_unpackhi_epi32(v1, v13);
  v7 = Dp(v11, v7);
  v11 = Dp(v11, v10);
  const simde__m128i row0 = v0;
  const simde__m128i row1 = simde_mm_unpackhi_epi32(v5, v13);
  v10 = simde_mm_unpackhi_epi32(v6, v4);
  v13 = simde_mm_unpackhi_epi32(v3, v12);
  v12 = simde_mm_unpackhi_epi32(v7, v9);
  v0 = simde_mm_unpackhi_epi32(v8, v11);
  const simde__m128i row2 = simde_mm_unpackhi_epi32(v10, v13);
  const simde__m128i row3 = simde_mm_unpackhi_epi32(v12, v0);
#endif
  if (!s.Note(dst, 64)) [[unlikely]] return true;
  ::banjo::hot::Card(base, dst, 64);
  uint8_t* d = ::banjo::hot::Raw(base, dst);
  katamari::StoreV(d, row0);
  katamari::StoreV(d + 16, row1);
  katamari::StoreV(d + 32, row2);
  katamari::StoreV(d + 48, row3);
  return true;
}

}

namespace n_8270FE40 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!katamari::KOn(kVecSet)) [[unlikely]] return false;
  const uint32_t obj = ctx.r3.u32, dst = obj + 4168u, flag = obj + 3604u;
  const uint32_t src[4] = {ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32};
  if (!detail::Straight(dst, 68) || !detail::Straight(flag, 4)) [[unlikely]] return false;
  for (uint32_t k = 0; k < 4; ++k) {
    if (!detail::Straight(src[k], 16) || katamari::Overlap(src[k], 16, dst, 68) ||
        katamari::Overlap(src[k], 16, flag, 4)) [[unlikely]]
      return false;
  }
  s.Hand(kVecSet, 72);
  uint32_t w[17];
  for (uint32_t k = 0; k < 4; ++k) {
    const uint8_t* p = ::banjo::hot::Raw(base, src[k]);
    for (uint32_t j = 0; j < 4; ++j) w[4 * k + j] = ::rex::ppc::QuietSingleBits(katamari::LoadW(p + 4 * j));
  }
  const uint32_t flag_word = katamari::LoadW(::banjo::hot::Raw(base, flag)) | 1u;
  ctx.fpscr.disableFlushMode();
  katamari::Fence();
  w[16] = katamari::FloatBits(ctx.f1.f64);
  if (!s.Note(dst, 68) || !s.Note(flag, 4)) [[unlikely]] return true;
  ::banjo::hot::Card(base, dst, 68);
  ::banjo::hot::Card(base, flag, 4);
  uint8_t* d = ::banjo::hot::Raw(base, dst);
  for (uint32_t k = 0; k < 17; ++k) katamari::StoreW(d + 4 * k, w[k]);
  katamari::StoreW(::banjo::hot::Raw(base, flag), flag_word);
  return true;
}

}

namespace n_82316A78 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!katamari::KOn(kSphereBox)) [[unlikely]] return false;
  const uint32_t obj = ctx.r3.u32, pt = ctx.r4.u32, sp = ctx.r1.u32;
  if (sp & 15u) [[unlikely]] return false;
  const uint32_t tmp = sp - 16u;
  if (!detail::Straight(obj + 4u, 4) || !detail::Straight(pt, 12) || !detail::Straight(tmp, 16)) [[unlikely]]
    return false;
  const uint32_t box = obj + katamari::LoadW(::banjo::hot::Raw(base, obj + 4u));
  if (!detail::Straight(box, 28)) [[unlikely]] return false;
  const uint8_t* pp = ::banjo::hot::Raw(base, pt);
  const uint8_t* pb = ::banjo::hot::Raw(base, box);
  using ::rex::ppc::SingleToDoublePure;
  const double y = ::rex::ppc::SingleToDoubleAnyMode(katamari::LoadW(pp + 4));
  const double yy = ::rex::ppc::MulSingleAnyMode(y, y);
  const double x = ::rex::ppc::SingleToDoubleAnyMode(katamari::LoadW(pp));
  const double z = SingleToDoublePure(katamari::LoadW(pp + 8));
  const double s1 = std::fma(x, x, yy);
  if (s1 != 0.0 && std::fabs(s1) < 0x1p-126) [[unlikely]] return false;
  const double xy = REX_FMADDS(x, x, yy);
  const double s2 = std::fma(z, z, xy);
  if (s2 != 0.0 && std::fabs(s2) < 0x1p-126) [[unlikely]] return false;
  const double dist = REX_FSQRTS(REX_FMADDS(z, z, xy));
  const double d0 = ::rex::ppc::SubSingleAnyMode(SingleToDoublePure(katamari::LoadW(pb + 16)),
                                                 SingleToDoublePure(katamari::LoadW(pb)));
  const double d1 = ::rex::ppc::SubSingleAnyMode(SingleToDoublePure(katamari::LoadW(pb + 20)),
                                                 SingleToDoublePure(katamari::LoadW(pb + 4)));
  const double d2 = ::rex::ppc::SubSingleAnyMode(SingleToDoublePure(katamari::LoadW(pb + 24)),
                                                 SingleToDoublePure(katamari::LoadW(pb + 8)));
  alignas(16) uint8_t vbuf[16];
  katamari::StoreW(vbuf, katamari::FloatBits(d0));
  katamari::StoreW(vbuf + 4, katamari::FloatBits(d1));
  katamari::StoreW(vbuf + 8, katamari::FloatBits(d2));
  std::memcpy(vbuf + 12, ::banjo::hot::Raw(base, tmp + 12u), 4);
  const simde__m128 v13 = simde_mm_castsi128_ps(katamari::LoadV(vbuf));
  const simde__m128 v0 = simde_mm_dp_ps(v13, v13, 0xEF);
  if (!ctx.fpscr.flushModeIsOn()) {
    const double d[3] = {d0, d1, d2};
    for (double c : d)
      if (c != 0.0 && std::fabs(c) < 0x1p-63) [[unlikely]] return false;
    float l;
    simde_mm_store_ss(&l, v0);
    if ((l > 0.0f && l < 0x1p-124f) || l > 0x1p120f) [[unlikely]] return false;
  }
  const simde__m128 half = simde_mm_mul_ps(simde_mm_cvtepi32_ps(simde_mm_set1_epi32(1)),
                                           simde_mm_castsi128_ps(simde_mm_set1_epi32(int(0x3F000000))));
  const simde__m128 est = simde_mm_div_ps(simde_mm_set1_ps(1), simde_mm_sqrt_ps(v0));
  const simde__m128 v9 = simde_mm_mul_ps(v0, half);
  const simde__m128 v11 = simde_mm_cmpeq_ps(v0, simde_mm_castsi128_ps(simde_mm_set1_epi32(0)));
  const simde__m128 v8 = simde_mm_mul_ps(est, est);
  const simde__m128 v12 = simde_mm_xor_ps(simde_mm_sub_ps(simde_mm_mul_ps(v9, v8), half),
                                          simde_mm_castsi128_ps(simde_mm_set1_epi32(int(0x80000000))));
  const simde__m128 step = simde_mm_add_ps(simde_mm_mul_ps(est, v12), est);
  const simde__m128 len = simde_mm_mul_ps(v0, step);
  const simde__m128i out = REX_VSEL(simde_mm_castps_si128(v11), simde_mm_castps_si128(len), simde_mm_castps_si128(v0));
  alignas(16) uint8_t obuf[16];
  katamari::StoreV(obuf, out);
  const double f12 = SingleToDoublePure(katamari::LoadW(obuf));
  const double third2 = SingleToDoublePure(REX_RO_CFG_U32(0x820563DC, 0x3F2AAAABu, REX_LOAD_U32(0x820563DCu)));
  const double limit = ::rex::ppc::MulSingleAnyMode(f12, third2);
  PPCCRRegister cr6{};
  ::rex::ppc::CompareAnyMode(cr6, dist, limit);
  s.Hand(kSphereBox, 16);
  ctx.r3.u64 = cr6.lt ? 1u : 0u;
  if (!s.Note(tmp, 16)) [[unlikely]] return true;
  ::banjo::hot::Card(base, tmp, 16);
  std::memcpy(::banjo::hot::Raw(base, tmp), obuf, 16);
  katamari::Fence();
  ctx.fpscr.enableFlushMode();
  return true;
}

}

namespace n_8275A828 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!katamari::KOn(kRotate)) [[unlikely]] return false;
  const uint32_t mtx = ctx.r3.u32, in = ctx.r4.u32, out = ctx.r5.u32;
  const int32_t n = ctx.r6.s32;
  if (n < 0 || n > 65536) [[unlikely]] return false;
  if (n == 0) return true;
  const uint32_t bytes = 12u * uint32_t(n);
  if (!detail::Straight(mtx, 44) || !detail::Straight(in, bytes) || !detail::Straight(out, bytes) ||
      katamari::Overlap(out, bytes, mtx, 44)) [[unlikely]]
    return false;
  s.Hand(kRotate, bytes);
  ctx.fpscr.disableFlushMode();
  katamari::Fence();
  const uint8_t* pm = ::banjo::hot::Raw(base, mtx);
  auto m = [&](uint32_t off) { return ::rex::ppc::SingleToDoublePure(katamari::LoadW(pm + off)); };
  const double m0 = m(0), m4 = m(4), m8 = m(8), m16 = m(16), m20 = m(20), m24 = m(24), m32 = m(32), m36 = m(36),
               m40 = m(40);
  if (!s.Note(out, bytes)) [[unlikely]] return true;
  ::banjo::hot::Card(base, out, bytes);
  const uint8_t* pi = ::banjo::hot::Raw(base, in);
  uint8_t* po = ::banjo::hot::Raw(base, out);
  using katamari::Round1;
  for (uint32_t k = 0; k < uint32_t(n); ++k, pi += 12, po += 12) {
    const double x = ::rex::ppc::SingleToDoublePure(katamari::LoadW(pi));
    const double y = ::rex::ppc::SingleToDoublePure(katamari::LoadW(pi + 4));
    const double z = ::rex::ppc::SingleToDoublePure(katamari::LoadW(pi + 8));
    const double ox = REX_FMADDS(m0, x, REX_FMADDS(m32, z, REX_FMULS(m16, y)));
    katamari::StoreW(po, katamari::FloatBits(ox));
    const double oy = REX_FMADDS(x, m4, REX_FMADDS(m36, z, REX_FMULS(m20, y)));
    katamari::StoreW(po + 4, katamari::FloatBits(oy));
    const double oz = REX_FMADDS(y, m24, REX_FMADDS(m8, x, REX_FMULS(z, m40)));
    katamari::StoreW(po + 8, katamari::FloatBits(oz));
  }
  return true;
}

}

namespace n_8275AA88 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!katamari::KOn(kTransform)) [[unlikely]] return false;
  const uint32_t mtx = ctx.r3.u32, in = ctx.r4.u32, out = ctx.r5.u32, sp = ctx.r1.u32;
  const uint32_t n = ctx.r6.u32;
  if (in == out || n > 65536u) [[unlikely]] return false;
  const uint32_t bytes = 12u * n, frame = sp - 160u;
  if (!detail::Straight(mtx, 64) || !detail::Straight(frame, 160)) [[unlikely]] return false;
  if (n && (!detail::Straight(in, bytes) || !detail::Straight(out, bytes) || katamari::Overlap(in, bytes, out, bytes) ||
            katamari::Overlap(out, bytes, mtx, 64) || katamari::Overlap(out, bytes, frame, 160))) [[unlikely]]
    return false;
  s.Hand(kTransform, bytes);
  ctx.fpscr.disableFlushMode();
  katamari::Fence();
  const uint8_t* pm = ::banjo::hot::Raw(base, mtx);
  auto m = [&](uint32_t off) { return ::rex::ppc::SingleToDoublePure(katamari::LoadW(pm + off)); };
  const double m0 = m(0), m4 = m(4), m8 = m(8), m12 = m(12), m16 = m(16), m20 = m(20), m24 = m(24), m28 = m(28),
               m32 = m(32), m36 = m(36), m40 = m(40), m44 = m(44), m48 = m(48), m52 = m(52), m56 = m(56),
               m60 = m(60);
  const double one = ::rex::ppc::SingleToDoublePure(REX_RO_U32(0x82000B38, 0x3F800000));
  const double eps = ::rex::ppc::SingleToDoublePure(REX_RO_U32(0x820050F4, 0x350637BD));
  if (!s.Note(frame + 144u, 16) || (n && !s.Note(out, bytes))) [[unlikely]] return true;
  uint8_t* pf = ::banjo::hot::Raw(base, frame);
  katamari::StoreW(pf + 152, uint32_t(ctx.lr));
  std::memset(pf + 144, 0, 8);
  if (!n) return true;
  ::banjo::hot::Card(base, out, bytes);
  const uint8_t* pi = ::banjo::hot::Raw(base, in);
  uint8_t* po = ::banjo::hot::Raw(base, out);
  using katamari::Round1;
  bool temp_written = false;
  uint32_t temp_bits = 0;
  for (uint32_t k = 0; k < n; ++k, pi += 12, po += 12) {
    const double x = ::rex::ppc::SingleToDoublePure(katamari::LoadW(pi));
    const double y = ::rex::ppc::SingleToDoublePure(katamari::LoadW(pi + 4));
    const double z = ::rex::ppc::SingleToDoublePure(katamari::LoadW(pi + 8));
    const double ox = REX_FADDS(REX_FMADDS(m0, x, REX_FMADDS(m32, z, REX_FMULS(m16, y))), m48);
    const double oy = REX_FADDS(REX_FMADDS(m4, x, REX_FMADDS(m36, z, REX_FMULS(m20, y))), m52);
    const double oz = REX_FADDS(REX_FMADDS(m8, x, REX_FMADDS(m40, z, REX_FMULS(m24, y))), m56);
    double w = REX_FADDS(REX_FMADDS(m44, z, REX_FMADDS(m12, x, REX_FMULS(m28, y))), m60);
    if (w == one) {
      katamari::StoreW(po, katamari::FloatBits(ox));
      katamari::StoreW(po + 4, katamari::FloatBits(oy));
      katamari::StoreW(po + 8, katamari::FloatBits(oz));
      continue;
    }
    temp_bits = katamari::FloatBits(w) & 0x7FFFFFFFu;
    temp_written = true;
    if (::rex::ppc::SingleToDoublePure(temp_bits) < eps) w = eps;
    const double inv = REX_FDIVS(one, w);
    katamari::StoreW(po, katamari::FloatBits(REX_FMULS(ox, inv)));
    katamari::StoreW(po + 4, katamari::FloatBits(REX_FMULS(oy, inv)));
    katamari::StoreW(po + 8, katamari::FloatBits(REX_FMULS(oz, inv)));
  }
  if (temp_written) {
    if (!s.Note(frame, 4)) [[unlikely]] return true;
    katamari::StoreW(pf, temp_bits);
  }
  return true;
}

}

namespace n_8276E3D8 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!katamari::KOn(kIntegrate)) [[unlikely]] return false;
  const uint32_t obj = ctx.r3.u32, sp = ctx.r1.u32;
  const int32_t n = ctx.r4.s32;
  if (n > 65536) [[unlikely]] return false;
  if (!detail::Straight(obj, 170) || !detail::Straight(sp - 8u, 8)) [[unlikely]] return false;
  const uint8_t* po = ::banjo::hot::Raw(base, obj);
  const uint8_t toggled = uint8_t(po[169] ^ 1u);
  if (toggled > 1u) [[unlikely]] return false;
  const uint32_t arr = katamari::LoadW(po + 16);
  const uint32_t bytes = n > 0 ? 96u * uint32_t(n) : 0u;
  if (n > 0 && (!detail::Straight(arr, bytes) || katamari::Overlap(arr, bytes, obj, 170) ||
                katamari::Overlap(arr, bytes, sp - 8u, 8))) [[unlikely]]
    return false;
  const bool by_toggle = (ctx.r7.u32 & 0xFFu) != 0;
  const uint32_t write_slot = (by_toggle ? toggled : uint32_t(toggled == 0)) << 5;
  const uint32_t read_slot = (by_toggle ? uint32_t(toggled == 0) : toggled) << 5;
  s.Hand(kIntegrate, bytes);
  if (!s.Note(sp - 8u, 8) || !s.Note(obj + 169u, 1) || (n > 0 && !s.Note(arr, bytes))) [[unlikely]] return true;
  std::memset(::banjo::hot::Raw(base, sp - 8u), 0, 8);
  ::banjo::hot::Card(base, obj + 169u, 1);
  ::banjo::hot::Raw(base, obj)[169] = toggled;
  if (n <= 0) return true;
  ::banjo::hot::Card(base, arr, bytes);
  ctx.fpscr.disableFlushMode();
  katamari::Fence();
  const double one = double(std::bit_cast<float>(uint32_t(REX_RO_U32(0x82000B38, 0x3F800000))));
  const double dt = ctx.f1.f64;
  const double f2 = ctx.f2.f64;
  uint8_t* body = ::banjo::hot::Raw(base, arr);
  auto F = [](const uint8_t* p) { return double(std::bit_cast<float>(katamari::LoadW(p))); };
  using katamari::Round1;
  for (int32_t k = 0; k < n; ++k, body += 96) {
    const uint8_t* rd = body + read_slot;
    uint8_t* wr = body + write_slot;
    for (uint32_t c = 0; c < 7; ++c) {
      const double v = REX_FMADDS(F(body + 64 + 4 * c), dt, F(rd + 4 * c));
      katamari::StoreW(wr + 4 * c, katamari::FloatBits(v));
    }
    const double q1 = F(wr + 4);
    double sum = REX_FMULS(q1, q1);
    const double q0 = F(wr), q2 = F(wr + 8), q3 = F(wr + 12);
    sum = REX_FMADDS(q0, q0, sum);
    sum = REX_FMADDS(q2, q2, sum);
    sum = REX_FMADDS(q3, q3, sum);
    const double inv = REX_FDIVS(one, REX_FSQRTS(sum));
    katamari::StoreW(wr, katamari::FloatBits(REX_FMULS(q0, inv)));
    katamari::StoreW(wr + 4, katamari::FloatBits(REX_FMULS(q1, inv)));
    katamari::StoreW(wr + 8, katamari::FloatBits(REX_FMULS(q2, inv)));
    katamari::StoreW(wr + 12, katamari::FloatBits(REX_FMULS(q3, inv)));
    katamari::StoreW(wr + 28, katamari::FloatBits(f2));
  }
  return true;
}

}

namespace n_824E97F0 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!katamari::KOn(kSine)) [[unlikely]] return false;
  const uint32_t sp = ctx.r1.u32;
  if ((sp & 15u) || !detail::Straight(sp - 48u, 48)) [[unlikely]] return false;
  s.Hand(kSine, 48);
  const uint32_t angle_bits = std::bit_cast<uint32_t>(::rex::ppc::DoubleToSingleAnyMode(ctx.f1.f64));
  const uint32_t pi_bits = (angle_bits & 0x80000000u) | 0x40490FDBu;
  const double two_pi = ::rex::ppc::SingleToDoubleAnyMode(REX_RO_U32(0x820050B8, 0x40C90FDB));
  ctx.fpscr.disableFlushMode();
  katamari::Fence();
  const double angle = ctx.f1.f64;
  const double signed_pi = double(std::bit_cast<float>(pi_bits));
  const double shifted = double(float(signed_pi + angle));
  const double turns = REX_FMULS(shifted, double(std::bit_cast<float>(uint32_t(REX_RO_U32(0x82005148, 0x3E22F983)))));
  const double whole = double(float(double(int64_t(int32_t(::rex::ppc::fctiwz(turns))))));
  const double r = (-REX_FMADDS(whole, two_pi, -angle));
  const double r2 = REX_FMULS(r, r);
  const double r3 = REX_FMULS(r2, r);
  uint32_t w1 = katamari::FloatBits(r), w2 = katamari::FloatBits(r2), w3 = katamari::FloatBits(r3);
  katamari::PinW(w1);
  katamari::PinW(w2);
  katamari::PinW(w3);
  alignas(16) uint8_t pw[16];
  katamari::StoreW(pw, 0x3F800000u);
  katamari::StoreW(pw + 4, w1);
  katamari::StoreW(pw + 8, w2);
  katamari::StoreW(pw + 12, w3);
  const simde__m128 c0 = simde_mm_castsi128_ps(REX_RO_V128(0x82000AA0, 0x3F800000BE2AAAABull, 0x3C088889B9500D01ull));
  const simde__m128 c1 = simde_mm_castsi128_ps(REX_RO_V128(0x82000AB0, 0x3638EF1DB2D7322Bull, 0x2F309231AB573F9Full));
  const simde__m128 c2 = simde_mm_castsi128_ps(REX_RO_V128(0x82000AC0, 0x274A963CA317A4DAull, 0x1EB8DC789A3B0DA1ull));
  simde__m128 v0 = simde_mm_castsi128_ps(katamari::LoadV(pw));
  ctx.fpscr.enableFlushModeUnconditional();
  katamari::Pin(v0);
  simde__m128 v13 = simde_mm_castsi128_ps(simde_mm_shuffle_epi32(simde_mm_castps_si128(v0), 0xAA));
  v0 = simde_mm_mul_ps(v0, v0);
  v0 = simde_mm_mul_ps(v0, v13);
  const simde__m128 v9 = simde_mm_castsi128_ps(simde_mm_shuffle_epi32(simde_mm_castps_si128(v0), 0x0));
  const simde__m128 v10 = simde_mm_dp_ps(v0, c0, 0xFF);
  v13 = simde_mm_mul_ps(v9, v13);
  v0 = simde_mm_mul_ps(v0, v13);
  v13 = simde_mm_mul_ps(v0, v13);
  v0 = simde_mm_dp_ps(v0, c1, 0xFF);
  v13 = simde_mm_dp_ps(v13, c2, 0xFF);
  alignas(16) uint8_t out[48];
  katamari::StoreV(out, simde_mm_castps_si128(v13));
  katamari::StoreV(out + 16, simde_mm_castps_si128(v0));
  katamari::StoreV(out + 32, simde_mm_castps_si128(v10));
  const double a = ::rex::ppc::SingleToDoublePure(katamari::LoadW(out + 16));
  const double b = ::rex::ppc::SingleToDoublePure(katamari::LoadW(out));
  const double c = ::rex::ppc::SingleToDoublePure(katamari::LoadW(out + 32));
  ctx.f1.f64 = ::rex::ppc::AddSingleAnyMode(::rex::ppc::AddSingleAnyMode(b, a), c);
  if (!s.Note(sp - 48u, 48)) [[unlikely]] return true;
  ::banjo::hot::Card(base, sp - 48u, 48);
  std::memcpy(::banjo::hot::Raw(base, sp - 48u), out, 48);
  return true;
}

}

}

#include <bit>
#include <string>
#include <type_traits>
#include <rex/cvar.h>
#include "me/me_verify.h"
REXCVAR_DECLARE(bool, katamari_hand_transform_chain_verify);
REXCVAR_DECLARE(bool, banjo_cpu_verify);

namespace banjo::hand {

template <uint32_t F>
struct HandLive {
  static constexpr uint32_t r = 0xFFFFFFFFu, f = 0xFFFFFFFFu, v = 0xFFFFFFFFu;
};
}
#if !defined(RENUT_HAND_ALL_REGISTERS) && __has_include("hand_live_out.h")
#include "hand_live_out.h"
#endif
namespace banjo::hand {
#if !defined(BANJO_HOT_GUARD_FORMS) || BANJO_HOT_GUARD_FORMS
inline constexpr bool kGuarded = true;
#else
inline constexpr bool kGuarded = false;
#endif
template <uint32_t F, bool All>
inline constexpr uint32_t kLeaveV = All ? 0xFFFFFFFFu : HandLive<F>::v;
#if defined(RENUT_HAND_ALL_REGISTERS)
inline constexpr bool kLeaveFrames = true;
#else
inline constexpr bool kLeaveFrames = false;
#endif

namespace n_82277E70 {

REX_EXTERN(sub_822889D8);
REX_EXTERN(sub_82275268);
REX_EXTERN(sub_82759C98);
REX_EXTERN(sub_827598C0);
REX_EXTERN(sub_82759D20);
REX_EXTERN(sub_8275A828);

using V = simde__m128i;
struct M4 {
  V r[4];
};

constexpr uint32_t kIdentityVa = 0x82AEC618u;
constexpr uint32_t kOneVa = 0x82000B38u;
constexpr uint32_t kZeroVa = 0x82000B34u;

[[gnu::always_inline]] inline uint32_t L32(uint8_t* base, uint32_t va) { return katamari::LoadW(::banjo::hot::Raw(base, va)); }
[[gnu::always_inline]] inline uint32_t L8(uint8_t* base, uint32_t va) { return *::banjo::hot::Raw(base, va); }
[[gnu::always_inline]] inline M4 LoadM(uint8_t* base, uint32_t va) {
  const uint8_t* p = ::banjo::hot::Raw(base, va);
  return {{katamari::LoadV(p), katamari::LoadV(p + 16), katamari::LoadV(p + 32), katamari::LoadV(p + 48)}};
}
[[gnu::always_inline]] inline void StoreM(uint8_t* base, uint32_t va, const M4& m) {
  uint8_t* p = ::banjo::hot::Raw(base, va);
  for (int k = 0; k < 4; ++k) katamari::StoreV(p + 16 * k, m.r[k]);
}
[[gnu::always_inline]] inline uint32_t Word(const M4& m, int r, int k) {
  alignas(16) uint32_t t[4];
  simde_mm_store_si128(reinterpret_cast<V*>(t), m.r[r]);
  return t[3 - k];
}
[[gnu::always_inline]] inline V Row(uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3) {
  return simde_mm_set_epi32(int32_t(w0), int32_t(w1), int32_t(w2), int32_t(w3));
}
[[gnu::always_inline]] inline bool Snan(const M4& m) {
#if !defined(RENUT_HAND_SNAN_WORDS)
  V any4 = katamari::SnanLanes(m.r[0]);
  for (int r = 1; r < 4; ++r) any4 = simde_mm_or_si128(any4, katamari::SnanLanes(m.r[r]));
  return katamari::AnyLane(any4);
#endif
  uint32_t any = 0;
  for (int r = 0; r < 4; ++r)
    for (int k = 0; k < 4; ++k) any |= uint32_t(katamari::Snan(Word(m, r, k)));
  return any != 0;
}

[[gnu::always_inline]] inline M4 MatMulRegs(const M4& a, const M4& b, V* regs) {
#if !defined(RENUT_HAND_MATRIX_DOTS)
  M4 o;
  for (int k = 0; k < 4; ++k) o.r[k] = katamari::MatRow(b.r[k], a.r[0], a.r[1], a.r[2], a.r[3]);
  if (regs) {
    const V t8 = simde_mm_unpackhi_epi32(a.r[2], a.r[0]), t6 = simde_mm_unpacklo_epi32(a.r[2], a.r[0]);
    const V t7 = simde_mm_unpackhi_epi32(a.r[3], a.r[1]), t5 = simde_mm_unpacklo_epi32(a.r[3], a.r[1]);
    const V c10 = simde_mm_unpackhi_epi32(t7, t8), c9 = simde_mm_unpackhi_epi32(t5, t6);
    const V c8 = simde_mm_unpacklo_epi32(t7, t8), c7 = simde_mm_unpacklo_epi32(t5, t6);
    regs[0] = o.r[0];
    regs[1] = katamari::Dp(b.r[0], c8);
    regs[2] = katamari::Dp(b.r[1], c9);
    regs[3] = katamari::Dp(b.r[0], c9);
    regs[4] = katamari::Dp(b.r[2], c10);
    regs[5] = katamari::DpPair(b.r[2], c7, c8);
    regs[6] = katamari::DpPair(b.r[1], c9, c10);
    regs[7] = katamari::Dp(b.r[3], c7);
    regs[8] = katamari::Dp(b.r[3], c8);
    regs[9] = katamari::Dp(b.r[3], c9);
    regs[10] = katamari::DpPair(b.r[3], c7, c8);
    regs[11] = o.r[3];
    regs[12] = o.r[2];
    regs[13] = o.r[1];
  }
  return o;
#else
  using katamari::Dp;
  V v12 = a.r[0], v11 = a.r[1], v10 = a.r[2], v9 = a.r[3];
  V v0 = b.r[0], v13 = b.r[1];
  V v8 = simde_mm_unpackhi_epi32(v10, v12);
  V v6 = simde_mm_unpacklo_epi32(v10, v12);
  V v7 = simde_mm_unpackhi_epi32(v9, v11);
  V v5 = simde_mm_unpacklo_epi32(v9, v11);
  v12 = b.r[2];
  v11 = b.r[3];
  v10 = simde_mm_unpackhi_epi32(v7, v8);
  v9 = simde_mm_unpackhi_epi32(v5, v6);
  v8 = simde_mm_unpacklo_epi32(v7, v8);
  v7 = simde_mm_unpacklo_epi32(v5, v6);
  v6 = Dp(v0, v10);
  V v3 = Dp(v0, v9);
  V v1 = Dp(v0, v8);
  v0 = Dp(v0, v7);
  v5 = Dp(v13, v10);
  V v2 = Dp(v13, v9);
  const V v31 = Dp(v13, v8);
  v13 = Dp(v13, v7);
  V v4 = Dp(v12, v10);
  const V v30 = Dp(v12, v7);
  const V v29 = Dp(v12, v8);
  v12 = Dp(v12, v9);
  v7 = Dp(v11, v7);
  v8 = Dp(v11, v8);
  v9 = Dp(v11, v9);
  v11 = Dp(v11, v10);
  v10 = simde_mm_unpackhi_epi32(v3, v6);
  v0 = simde_mm_unpackhi_epi32(v0, v1);
  v6 = simde_mm_unpackhi_epi32(v2, v5);
  v0 = simde_mm_unpackhi_epi32(v0, v10);
  v13 = simde_mm_unpackhi_epi32(v13, v31);
  v5 = simde_mm_unpackhi_epi32(v30, v29);
  v12 = simde_mm_unpackhi_epi32(v12, v4);
  v13 = simde_mm_unpackhi_epi32(v13, v6);
  v10 = simde_mm_unpackhi_epi32(v7, v8);
  v12 = simde_mm_unpackhi_epi32(v5, v12);
  v11 = simde_mm_unpackhi_epi32(v9, v11);
  v11 = simde_mm_unpackhi_epi32(v10, v11);
  if (regs) {
    regs[0] = v0;
    regs[1] = v1;
    regs[2] = v2;
    regs[3] = v3;
    regs[4] = v4;
    regs[5] = v5;
    regs[6] = v6;
    regs[7] = v7;
    regs[8] = v8;
    regs[9] = v9;
    regs[10] = v10;
    regs[11] = v11;
    regs[12] = v12;
    regs[13] = v13;
  }
  return {{v0, v13, v12, v11}};
#endif
}

[[gnu::always_inline]] inline M4 Translation(uint32_t one, uint32_t zero, const uint32_t v[3]) {
  return {{Row(one, zero, zero, zero), Row(zero, one, zero, zero), Row(zero, zero, one, zero), Row(v[0], v[1], v[2], one)}};
}

[[gnu::always_inline]] inline void Rotate(const M4& m, const uint32_t in[3], uint32_t out[3]) {
  using ::rex::ppc::SingleToDoublePure;
  using katamari::Round1;
  double m0 = SingleToDoublePure(Word(m, 0, 0)), m4 = SingleToDoublePure(Word(m, 0, 1)),
         m8 = SingleToDoublePure(Word(m, 0, 2)), m16 = SingleToDoublePure(Word(m, 1, 0)),
         m20 = SingleToDoublePure(Word(m, 1, 1)), m24 = SingleToDoublePure(Word(m, 1, 2)),
         m32 = SingleToDoublePure(Word(m, 2, 0)), m36 = SingleToDoublePure(Word(m, 2, 1)),
         m40 = SingleToDoublePure(Word(m, 2, 2));
  double x = SingleToDoublePure(in[0]), y = SingleToDoublePure(in[1]), z = SingleToDoublePure(in[2]);
  katamari::Pin(m0); katamari::Pin(m4); katamari::Pin(m8); katamari::Pin(m16); katamari::Pin(m20);
  katamari::Pin(m24); katamari::Pin(m32); katamari::Pin(m36); katamari::Pin(m40);
  katamari::Pin(x); katamari::Pin(y); katamari::Pin(z);
  double ox = REX_FMADDS(m0, x, REX_FMADDS(m32, z, REX_FMULS(m16, y)));
  double oy = REX_FMADDS(x, m4, REX_FMADDS(m36, z, REX_FMULS(m20, y)));
  double oz = REX_FMADDS(y, m24, REX_FMADDS(m8, x, REX_FMULS(z, m40)));
  katamari::Pin(ox); katamari::Pin(oy); katamari::Pin(oz);
  out[0] = katamari::FloatBits(ox);
  out[1] = katamari::FloatBits(oy);
  out[2] = katamari::FloatBits(oz);
}

template <class... T>
[[gnu::always_inline]] inline void ModeOn(PPCContext& ctx, T&... xs) {
  ctx.fpscr.enableFlushMode();
  katamari::Fence();
  (katamari::Pin(xs), ...);
}
template <class... T>
[[gnu::always_inline]] inline void ModeOff(PPCContext& ctx, T&... xs) {
  ctx.fpscr.disableFlushMode();
  katamari::Fence();
  (katamari::Pin(xs), ...);
}
[[gnu::always_inline]] inline void PinM(M4& m) {
  for (auto& r : m.r) katamari::Pin(r);
}

struct Entry {
  PPCRegister r31;
  PPCRegister r1;
  PPCRegister f11, f12, f13;
  uint64_t lr;
};

[[gnu::always_inline]] inline void TranslateFrame(PPCContext& ctx, uint8_t* base, uint32_t r1) {
  const uint32_t lr = uint32_t(ctx.lr);
  katamari::StoreW(::banjo::hot::Raw(base, r1 - 8), lr);
  std::memset(::banjo::hot::Raw(base, r1 - 24), 0, 16);
  katamari::StoreW(::banjo::hot::Raw(base, r1 - 176), r1);
  ctx.lr = uint64_t(lr);
}

inline void Reference(PPCContext& ctx, uint8_t* base, const Entry& e) {
  ::banjo::hot::Fast s;
  const PPCRegister r31 = e.r31;
  PPCRegister l_r1 = e.r1, l_r3, l_r4, l_r5, l_r6;
  PPCRegister l_f11 = e.f11, l_f12 = e.f12, l_f13 = e.f13;
  l_r5 = ctx.r5;
  l_r6 = ctx.r6;
  PPCRegister r26{}, r27{}, r28{}, r29{}, r30{}, r11{};
  double f0, f29, f30, f31;
  auto copy = [&](PPCRegister d, PPCRegister src) {
    ctx.r3 = d;
    ctx.r4 = src;
    if (!::banjo::hand::n_82759C98::Native(ctx, base, s)) sub_82759C98(ctx, base);
  };
  auto mul = [&](PPCRegister d, PPCRegister b) {
    ctx.r3 = d;
    ctx.r4 = b;
    if (!::banjo::hand::n_827598C0::Native(ctx, base, s)) sub_827598C0(ctx, base);
  };
  auto rotate = [&](PPCRegister m, PPCRegister v) {
    ctx.r3 = m;
    ctx.r4 = v;
    ctx.r5 = v;
    ctx.r6.s64 = 1;
    if (!::banjo::hand::n_8275A828::Native(ctx, base, s)) sub_8275A828(ctx, base);
    l_f11 = ctx.f11;
    l_f12 = ctx.f12;
    l_f13 = ctx.f13;
  };
  auto translate = [&](PPCRegister m, PPCRegister v) {
    const uint32_t f = l_r1.u32 - 176;
    TranslateFrame(ctx, base, l_r1.u32);
    PPCRegister tmp;
    PPCRegister fr = l_r1;
    fr.u32 = f;
    tmp.s64 = fr.s64 + 80;
    copy(tmp, m);
    ctx.r3 = m;
    ctx.r4 = v;
    if (!::banjo::hand::n_82759D20::Native(ctx, base, s)) sub_82759D20(ctx, base);
    mul(m, tmp);
    l_f13 = ctx.f13;
  };
  auto ld32 = [&](uint32_t va) { return L32(base, va); };
  auto st32 = [&](uint32_t va, uint32_t w) { katamari::StoreW(::banjo::hot::Raw(base, va), w); };
  auto stc = [&](uint32_t va, uint32_t w) {
    st32(va, w);
    ::banjo::hot::Card(base, va, 4);
  };
  auto fbits = [](double d) {
    const float f = float(d);
    return std::bit_cast<uint32_t>(f);
  };
  auto ldf = [&](uint32_t va) { return double(std::bit_cast<float>(ld32(va))); };

  r11.s64 = -2102460416;
  r30.s64 = r31.s64 + 320;
  l_r4.s64 = r11.s64 + -14824;
  copy(r30, l_r4);
  r11.u64 = ld32(r31.u32 + 1728);
  const bool x = r11.u32 != 0 && L8(base, r31.u32 + 1678) != 0;
  if (x) {
    st32(l_r1.u32 + 96, ::rex::ppc::QuietSingleBits(ld32(r31.u32 + 1660)));
    l_r3.s64 = l_r1.s64 + 160;
    st32(l_r1.u32 + 100, ::rex::ppc::QuietSingleBits(ld32(r31.u32 + 1664)));
    st32(l_r1.u32 + 104, ::rex::ppc::QuietSingleBits(ld32(r31.u32 + 1668)));
    l_r4.s64 = r11.s64 + 1596;
    copy(l_r3, l_r4);
    ctx.fpscr.disableFlushMode();
    katamari::Fence();
    f31 = ldf(l_r1.u32 + 208);
    f30 = ldf(l_r1.u32 + 212);
    f29 = ldf(l_r1.u32 + 216);
    const uint32_t zero = ::rex::ppc::QuietSingleBits(ld32(kZeroVa));
    st32(l_r1.u32 + 208, zero);
    st32(l_r1.u32 + 212, zero);
    st32(l_r1.u32 + 216, zero);
    l_r4.s64 = l_r1.s64 + 160;
    ctx.r10.u64 = 1;
    mul(r30, l_r4);
    r27.s64 = r31.s64 + 256;
    mul(r30, r27);
    r26.s64 = r31.s64 + 192;
    mul(r30, r26);
    PPCRegister s96;
    s96.s64 = l_r1.s64 + 96;
    PPCRegister s160;
    s160.s64 = l_r1.s64 + 160;
    rotate(s160, s96);
    l_r5 = s96;
    l_r6.s64 = 1;
    r28.u64 = ld32(r31.u32 + 1788);
    ctx.fpscr.disableFlushMode();
    katamari::Fence();
    f0 = ldf(l_r1.u32 + 96);
    l_f13.f64 = ldf(l_r1.u32 + 100);
    l_f12.f64 = ldf(l_r1.u32 + 104);
    f0 = double(float(f31 + f0));
    l_f13.f64 = double(float(f30 + l_f13.f64));
    l_f12.f64 = double(float(f29 + l_f12.f64));
    if (r28.u32 != 0) {
      stc(r31.u32 + 1504, fbits(f0));
      st32(l_r1.u32 + 80, fbits(f0));
      st32(l_r1.u32 + 84, fbits(l_f13.f64));
      stc(r31.u32 + 1508, fbits(l_f13.f64));
      stc(r31.u32 + 1512, fbits(l_f12.f64));
      st32(l_r1.u32 + 88, fbits(l_f12.f64));
      st32(l_r1.u32 + 128, ::rex::ppc::QuietSingleBits(ld32(r28.u32 + 100)));
      st32(l_r1.u32 + 132, ::rex::ppc::QuietSingleBits(ld32(r28.u32 + 104)));
      st32(l_r1.u32 + 136, ::rex::ppc::QuietSingleBits(ld32(r28.u32 + 108)));
      if (L8(base, r28.u32 + 150) != 1) {
        PPCRegister s128;
        s128.s64 = l_r1.s64 + 128;
        ctx.f12 = l_f12;
        ctx.f13 = l_f13;
        rotate(r30, s128);
        l_r5 = s128;
      }
      ctx.fpscr.disableFlushMode();
      katamari::Fence();
      for (uint32_t k = 0; k < 3; ++k) {
        l_f13.f64 = ldf(l_r1.u32 + 80 + 4 * k);
        f0 = ldf(l_r1.u32 + 128 + 4 * k);
        f0 = REX_FADDS(f0, l_f13.f64);
        st32(l_r1.u32 + 80 + 4 * k, fbits(f0));
      }
      mul(r30, r28);
      PPCRegister s80;
      s80.s64 = l_r1.s64 + 80;
      ctx.f13 = l_f13;
      translate(r30, s80);
      r29.s64 = r31.s64 + 1596;
      copy(r29, s160);
      mul(r29, r27);
      mul(r29, r26);
      mul(r29, r28);
      translate(r29, s80);
    } else {
      r28.s64 = r31.s64 + 1504;
      stc(r28.u32 + 0, fbits(f0));
      stc(r28.u32 + 4, fbits(l_f13.f64));
      stc(r28.u32 + 8, fbits(l_f12.f64));
      ctx.f13 = l_f13;
      translate(r30, r28);
      r29.s64 = r31.s64 + 1596;
      copy(r29, s160);
      mul(r29, r27);
      mul(r29, r26);
      const uint32_t w60 = ld32(r29.u32 + 60);
      const uint32_t w0 = ld32(r28.u32), w1 = ld32(r28.u32 + 4), w2 = ld32(r28.u32 + 8);
      l_f13.f64 = ::rex::ppc::SingleToDoublePure(w0);
      l_f12.f64 = ::rex::ppc::SingleToDoublePure(w1);
      l_f11.f64 = ::rex::ppc::SingleToDoublePure(w2);
      stc(r29.u32 + 48, ::rex::ppc::QuietSingleBits(w0));
      stc(r29.u32 + 52, ::rex::ppc::QuietSingleBits(w1));
      stc(r29.u32 + 56, ::rex::ppc::QuietSingleBits(w2));
      stc(r29.u32 + 60, ::rex::ppc::QuietSingleBits(w60));
    }
  } else {
    r26.s64 = r31.s64 + 256;
    ctx.r10.u64 = 0;
    mul(r30, r26);
    r29.u64 = ld32(r31.u32 + 1788);
    if (r29.u32 != 0) {
      r27.s64 = r31.s64 + 192;
      mul(r30, r27);
      for (uint32_t k = 0; k < 3; ++k) {
        st32(l_r1.u32 + 112 + 4 * k, ::rex::ppc::QuietSingleBits(ld32(r31.u32 + 1504 + 4 * k)));
      }
      for (uint32_t k = 0; k < 3; ++k) {
        st32(l_r1.u32 + 144 + 4 * k, ::rex::ppc::QuietSingleBits(ld32(r29.u32 + 100 + 4 * k)));
      }
      if (L8(base, r29.u32 + 150) != 1) {
        PPCRegister s144;
        s144.s64 = l_r1.s64 + 144;
        rotate(r30, s144);
      }
      ctx.fpscr.disableFlushMode();
      katamari::Fence();
      for (uint32_t k = 0; k < 3; ++k) {
        l_f13.f64 = ldf(l_r1.u32 + 112 + 4 * k);
        f0 = ldf(l_r1.u32 + 144 + 4 * k);
        f0 = REX_FADDS(f0, l_f13.f64);
        st32(l_r1.u32 + 112 + 4 * k, fbits(f0));
      }
      mul(r30, r29);
      PPCRegister s112;
      s112.s64 = l_r1.s64 + 112;
      ctx.f13 = l_f13;
      translate(r30, s112);
      r28.s64 = r31.s64 + 1596;
      copy(r28, r26);
      mul(r28, r27);
      mul(r28, r29);
      translate(r28, s112);
    } else {
      r28.s64 = r31.s64 + 192;
      mul(r30, r28);
      r27.s64 = r31.s64 + 1504;
      translate(r30, r27);
      r29.s64 = r31.s64 + 1596;
      copy(r29, r26);
      mul(r29, r28);
      translate(r29, r27);
    }
  }
  PPCRegister o64;
  o64.s64 = r31.s64 + 64;
  copy(r31, r30);
  copy(o64, r30);
  l_r1.s64 = l_r1.s64 + 304;
  ctx.f11 = l_f11;
  ctx.f12 = l_f12;
  ctx.f13 = l_f13;
  ctx.r1 = l_r1;
}

template <bool All>
inline bool Registers(PPCContext& ctx, uint8_t* base, const Entry& e) {
  constexpr uint32_t kV = kLeaveV<0x82277E70u, All>;
  constexpr bool kFrame = All || kLeaveFrames;
  using katamari::KOn;
  using katamari::Overlap;
  using katamari::Pin;
  using katamari::PinW;
  using ::rex::ppc::QuietSingleBits;
  using ::rex::ppc::SingleToDoublePure;
  if (!KOn(kMatCopy) || !KOn(kMatMul) || !KOn(kMatTranslation) || !KOn(kRotate)) return false;
  const uint32_t O = e.r31.u32, R = e.r1.u32, F = R - 176;
  if (!detail::Straight(O, 1792) || !detail::Straight(F, 400)) return false;
  auto written = [&](uint32_t va, uint32_t n) {
    return Overlap(va, n, O, 128) || Overlap(va, n, O + 320, 64) || Overlap(va, n, O + 1504, 12) ||
           Overlap(va, n, O + 1596, 64) || Overlap(va, n, F, 400);
  };
  const uint32_t a = L32(base, O + 1728);
  const bool x = a != 0 && L8(base, O + 1678) != 0;
  const uint32_t b = L32(base, O + 1788);
  if (x && (!detail::Straight(a + 1596, 64) || written(a + 1596, 64))) return false;
  if (b != 0 && (!detail::Straight(b, 152) || written(b, 152))) return false;
  const uint32_t one = L32(base, kOneVa), zero = L32(base, kZeroVa);
  if (katamari::Snan(one) || katamari::Snan(zero)) return false;
  M4 c = LoadM(base, kIdentityVa);
  if (Snan(c)) return false;
  M4 m256 = LoadM(base, O + 256), m192 = LoadM(base, O + 192), bm{}, s{};
  if (b != 0) bm = LoadM(base, b);
  uint32_t t0 = 0, t1 = 0, t2 = 0, v96[3] = {}, o96[3] = {};
  uint32_t first[3] = {};
  uint32_t vec[3] = {};
  uint32_t aux[3] = {};
  bool turned = false;
  if (x) {
    s = LoadM(base, a + 1596);
    if (Snan(s)) return false;
    t0 = Word(s, 3, 0);
    t1 = Word(s, 3, 1);
    t2 = Word(s, 3, 2);
    const uint32_t z = QuietSingleBits(zero);
    s.r[3] = Row(z, z, z, Word(s, 3, 3));
    for (uint32_t k = 0; k < 3; ++k) v96[k] = QuietSingleBits(L32(base, O + 1660 + 4 * k));
  } else {
    if (Snan(m256)) return false;
    if (b == 0) {
      for (uint32_t k = 0; k < 3; ++k) vec[k] = L32(base, O + 1504 + 4 * k);
      if (katamari::Snan(vec[0]) | katamari::Snan(vec[1]) | katamari::Snan(vec[2])) return false;
    }
  }
  if (b != 0)
    for (uint32_t k = 0; k < 3; ++k) aux[k] = QuietSingleBits(L32(base, b + 100 + 4 * k));
  const bool turn = b != 0 && L8(base, b + 150) != 1;

  M4 r30;
  PPCRegister f12 = e.f12;
  if (x) {
    ModeOn(ctx);
    PinM(c), PinM(s), PinM(m256), PinM(m192);
    r30 = MatMulRegs(c, s, nullptr);
    r30 = MatMulRegs(r30, m256, nullptr);
    r30 = MatMulRegs(r30, m192, nullptr);
    PinM(r30);
    ModeOff(ctx);
    PinM(r30), PinM(s);
    PinW(t0), PinW(t1), PinW(t2);
    for (auto& w : aux) PinW(w);
    Rotate(s, v96, o96);
    double f0 = double(std::bit_cast<float>(o96[0]));
    double g13 = double(std::bit_cast<float>(o96[1]));
    double g12 = double(std::bit_cast<float>(o96[2]));
    const double f31 = double(std::bit_cast<float>(t0)), f30 = double(std::bit_cast<float>(t1)),
                 f29 = double(std::bit_cast<float>(t2));
    f0 = double(float(f31 + f0));
    g13 = double(float(f30 + g13));
    g12 = double(float(f29 + g12));
    Pin(f0), Pin(g13), Pin(g12);
    first[0] = katamari::FloatBits(f0);
    first[1] = katamari::FloatBits(g13);
    first[2] = katamari::FloatBits(g12);
    if (b != 0) {
      f12.f64 = g12;
      if (turn) {
        Rotate(r30, aux, aux);
        turned = true;
      }
      for (uint32_t k = 0; k < 3; ++k) {
        PinW(aux[k]);
        double sum = REX_FADDS(double(std::bit_cast<float>(aux[k])), double(std::bit_cast<float>(first[k])));
        Pin(sum);
        vec[k] = katamari::FloatBits(sum);
      }
    } else {
      vec[0] = first[0], vec[1] = first[1], vec[2] = first[2];
    }
  } else {
    ModeOn(ctx);
    PinM(c), PinM(m256), PinM(m192);
    r30 = MatMulRegs(c, m256, nullptr);
    r30 = MatMulRegs(r30, m192, nullptr);
    if (b != 0) {
      for (uint32_t k = 0; k < 3; ++k) vec[k] = QuietSingleBits(L32(base, O + 1504 + 4 * k));
      PinM(r30);
      ModeOff(ctx);
      PinM(r30);
      for (auto& w : aux) PinW(w);
      for (auto& w : vec) PinW(w);
      if (turn) {
        Rotate(r30, aux, aux);
        turned = true;
      }
      for (uint32_t k = 0; k < 3; ++k) {
        PinW(aux[k]);
        double sum = REX_FADDS(double(std::bit_cast<float>(aux[k])), double(std::bit_cast<float>(vec[k])));
        Pin(sum);
        vec[k] = katamari::FloatBits(sum);
      }
    }
  }
  const uint32_t vec_kept[3] = {vec[0], vec[1], vec[2]};

  ModeOn(ctx);
  PinM(r30), PinM(bm), PinM(s), PinM(m256), PinM(m192);
  for (auto& w : vec) PinW(w);
  const M4 tr = Translation(one, zero, vec);
  V regs[14];
  if (b != 0) r30 = MatMulRegs(r30, bm, nullptr);
  M4 tmp = r30;
  r30 = MatMulRegs(tr, tmp, nullptr);
  M4 last;
  if (x) {
    last = MatMulRegs(s, m256, nullptr);
    if (b != 0) {
      last = MatMulRegs(last, m192, nullptr);
      last = MatMulRegs(last, bm, nullptr);
      tmp = last;
      last = MatMulRegs(tr, tmp, regs);
    } else {
      last = MatMulRegs(last, m192, regs);
    }
  } else {
    last = MatMulRegs(m256, m192, nullptr);
    if (b != 0) last = MatMulRegs(last, bm, nullptr);
    tmp = last;
    last = MatMulRegs(tr, tmp, regs);
  }
  for (int k = 0; k < 14; ++k)
    if (kV >> k & 1) Pin(regs[k]);
  PinM(r30), PinM(last), PinM(tmp);
  if (x && b == 0) {
    last.r[3] = Row(QuietSingleBits(first[0]), QuietSingleBits(first[1]), QuietSingleBits(first[2]),
                    QuietSingleBits(Word(last, 3, 3)));
  }

  using ::banjo::hot::Card;
  uint8_t* sp = ::banjo::hot::Raw(base, R);
  StoreM(base, O + 320, r30);
  Card(base, O + 320, 64);
  StoreM(base, O + 1596, last);
  Card(base, O + 1596, 64);
  if constexpr (kFrame) {
    StoreM(base, F + 80, tmp);
    Card(base, F + 80, 64);
    TranslateFrame(ctx, base, R);
  } else {
    ctx.lr = uint64_t(uint32_t(ctx.lr));
  }
  if (x) {
    if constexpr (kFrame) {
      for (uint32_t k = 0; k < 3; ++k) katamari::StoreW(sp + 96 + 4 * k, o96[k]);
      Card(base, R + 96, 12);
      StoreM(base, R + 160, s);
      Card(base, R + 160, 64);
    }
    uint8_t* p = ::banjo::hot::Raw(base, O + 1504);
    for (uint32_t k = 0; k < 3; ++k) katamari::StoreW(p + 4 * k, first[k]);
    Card(base, O + 1504, 12);
    if (kFrame && b != 0) {
      for (uint32_t k = 0; k < 3; ++k) katamari::StoreW(sp + 80 + 4 * k, vec_kept[k]);
      for (uint32_t k = 0; k < 3; ++k) katamari::StoreW(sp + 128 + 4 * k, aux[k]);
      if (turned) Card(base, R + 128, 12);
    }
  } else if (kFrame && b != 0) {
    for (uint32_t k = 0; k < 3; ++k) katamari::StoreW(sp + 112 + 4 * k, vec_kept[k]);
    for (uint32_t k = 0; k < 3; ++k) katamari::StoreW(sp + 144 + 4 * k, aux[k]);
    if (turned) Card(base, R + 144, 12);
  }
  StoreM(base, O, r30);
  Card(base, O, 64);
  StoreM(base, O + 64, r30);
  Card(base, O + 64, 64);

  ctx.r3.s64 = e.r31.s64 + 64;
  ctx.r4.s64 = e.r31.s64 + 320;
  if (x) {
    ctx.r5.s64 = e.r1.s64 + (turned ? 128 : 96);
    ctx.r6.s64 = 1;
  } else if (turned) {
    ctx.r5.s64 = e.r1.s64 + 144;
    ctx.r6.s64 = 1;
  }
  ctx.r8.s64 = 64;
  ctx.r9.s64 = 16;
  ctx.r10.s64 = 32;
  PPCVRegister* v[14] = {&ctx.v0, &ctx.v1, &ctx.v2, &ctx.v3, &ctx.v4, &ctx.v5, &ctx.v6,
                         &ctx.v7, &ctx.v8, &ctx.v9, &ctx.v10, &ctx.v11, &ctx.v12, &ctx.v13};
  for (int k = 0; k < 14; ++k)
    if (kV >> k & 1) katamari::PutV(*v[k], regs[k]);
  if (x && b == 0) {
    ctx.f13.f64 = SingleToDoublePure(first[0]);
    ctx.f12.f64 = SingleToDoublePure(first[1]);
    ctx.f11.f64 = SingleToDoublePure(first[2]);
  } else {
    ctx.f13.f64 = katamari::WidenF(one);
    ctx.f12 = (x && b != 0) ? f12 : e.f12;
    ctx.f11 = e.f11;
  }
  ctx.r1.s64 = e.r1.s64 + 304;
  return true;
}

inline std::atomic<uint32_t> g_calls{0};
inline std::atomic<uint64_t> g_compared{0};
inline std::atomic<bool> g_off{false};

inline bool Check(PPCContext& ctx, uint8_t* base, const Entry& e) {
  const uint32_t O = e.r31.u32, F = e.r1.u32 - 176;
  if (!detail::Straight(O, 1792) || !detail::Straight(F, 400)) return false;
  const uint32_t at[5] = {O, O + 320, O + 1504, O + 1596, F};
  const uint32_t len[5] = {128, 64, 12, 64, 400};
  uint8_t before[668], fast[668];
  for (uint32_t k = 0, off = 0; k < 5; off += len[k], ++k) std::memcpy(before + off, ::banjo::hot::Raw(base, at[k]), len[k]);
  const uint32_t hw = ctx.fpscr.getcsr();
  PPCContext c = ctx;
  if (!Registers<true>(c, base, e)) return false;
  const uint32_t hw_fast = c.fpscr.getcsr();
  for (uint32_t k = 0, off = 0; k < 5; off += len[k], ++k) {
    std::memcpy(fast + off, ::banjo::hot::Raw(base, at[k]), len[k]);
    std::memcpy(::banjo::hot::Raw(base, at[k]), before + off, len[k]);
  }
  std::string diff;
  ctx.fpscr.setcsr(hw);
  PPCContext lean = ctx;
  if (!Registers<false>(lean, base, e)) diff = "the form that runs declined";
  for (uint32_t k = 0, off = 0; k < 5; off += len[k], ++k) {
    if (k < 4 && diff.empty() && std::memcmp(fast + off, ::banjo::hot::Raw(base, at[k]), len[k]) != 0)
      diff = fmt::format("the form that runs leaves other bytes in the range at {:#010x}", at[k]);
    std::memcpy(::banjo::hot::Raw(base, at[k]), before + off, len[k]);
  }
  {
    using Live = HandLive<0x82277E70u>;
    const PPCRegister* ra[11] = {&c.r0, &c.r1, &c.r2, &c.r3, &c.r4, &c.r5, &c.r6, &c.r7, &c.r8, &c.r9, &c.r10};
    const PPCRegister* rb[11] = {&lean.r0, &lean.r1, &lean.r2, &lean.r3, &lean.r4, &lean.r5, &lean.r6, &lean.r7, &lean.r8, &lean.r9, &lean.r10};
    for (int k = 0; k < 11 && diff.empty(); ++k)
      if ((Live::r >> k & 1) && ra[k]->u64 != rb[k]->u64) diff = fmt::format("the form that runs leaves another r{}", k);
    const PPCRegister* fa[3] = {&c.f11, &c.f12, &c.f13};
    const PPCRegister* fb[3] = {&lean.f11, &lean.f12, &lean.f13};
    for (int k = 0; k < 3 && diff.empty(); ++k)
      if ((Live::f >> (11 + k) & 1) && fa[k]->u64 != fb[k]->u64) diff = fmt::format("the form that runs leaves another f{}", 11 + k);
    const PPCVRegister* xa[14] = {&c.v0, &c.v1, &c.v2, &c.v3, &c.v4, &c.v5, &c.v6, &c.v7, &c.v8, &c.v9, &c.v10, &c.v11, &c.v12, &c.v13};
    const PPCVRegister* xb[14] = {&lean.v0, &lean.v1, &lean.v2, &lean.v3, &lean.v4, &lean.v5, &lean.v6, &lean.v7, &lean.v8, &lean.v9, &lean.v10, &lean.v11, &lean.v12, &lean.v13};
    for (int k = 0; k < 14 && diff.empty(); ++k)
      if ((Live::v >> k & 1) && std::memcmp(xa[k]->u8, xb[k]->u8, 16) != 0) diff = fmt::format("the form that runs leaves another v{}", k);
    if (diff.empty() && (c.lr != lean.lr || (c.fpscr.csr ^ lean.fpscr.csr) & ::rex::ppc::FPSCRRegister::GuestMask))
      diff = "the form that runs leaves another lr or flush mode";
  }
  ctx.fpscr.setcsr(hw);
  Reference(ctx, base, e);
  const uint32_t hw_ref = ctx.fpscr.getcsr();
  for (uint32_t k = 0, off = 0; k < 5 && diff.empty(); off += len[k], ++k) {
    const uint8_t* now = ::banjo::hot::Raw(base, at[k]);
    for (uint32_t i = 0; i < len[k]; ++i)
      if (now[i] != fast[off + i]) {
        diff = fmt::format("memory {:#010x} register path {:#04x} reference {:#04x}", at[k] + i, fast[off + i], now[i]);
        break;
      }
  }
  auto reg = [&](const char* name, uint64_t a, uint64_t r) {
    if (diff.empty() && a != r) diff = fmt::format("{} register path {:#x} reference {:#x}", name, a, r);
  };
  reg("r1", c.r1.u64, ctx.r1.u64);
  reg("r3", c.r3.u64, ctx.r3.u64);
  reg("r4", c.r4.u64, ctx.r4.u64);
  reg("r5", c.r5.u64, ctx.r5.u64);
  reg("r6", c.r6.u64, ctx.r6.u64);
  reg("r8", c.r8.u64, ctx.r8.u64);
  reg("r9", c.r9.u64, ctx.r9.u64);
  reg("r10", c.r10.u64, ctx.r10.u64);
  reg("f11", c.f11.u64, ctx.f11.u64);
  reg("f12", c.f12.u64, ctx.f12.u64);
  reg("f13", c.f13.u64, ctx.f13.u64);
  reg("lr", c.lr, ctx.lr);
  reg("flush mode", c.fpscr.csr & ::rex::ppc::FPSCRRegister::GuestMask, ctx.fpscr.csr & ::rex::ppc::FPSCRRegister::GuestMask);
  reg("host flush mode", hw_fast & ::rex::ppc::FPSCRRegister::GuestMask, hw_ref & ::rex::ppc::FPSCRRegister::GuestMask);
  const PPCVRegister* va[14] = {&c.v0, &c.v1, &c.v2, &c.v3, &c.v4, &c.v5, &c.v6, &c.v7, &c.v8, &c.v9, &c.v10, &c.v11, &c.v12, &c.v13};
  const PPCVRegister* vb[14] = {&ctx.v0, &ctx.v1, &ctx.v2, &ctx.v3, &ctx.v4, &ctx.v5, &ctx.v6, &ctx.v7, &ctx.v8, &ctx.v9, &ctx.v10, &ctx.v11, &ctx.v12, &ctx.v13};
  for (int k = 0; k < 14 && diff.empty(); ++k)
    if (std::memcmp(va[k]->u8, vb[k]->u8, 16) != 0) diff = fmt::format("v{} differs", k);
  if (!diff.empty()) {
    g_off.store(true, std::memory_order_relaxed);
    REXLOG_ERROR("[hot] DIFFERENCE sub_82277E70 (katamari_hand_transform_chain): {}; object {:#010x}; the reference "
                 "path's result kept, the register path off for the rest of the run", diff, O);
    ::me::native::VerifyDifference();
    return true;
  }
  ::me::native::g_verify_native_checks.fetch_add(1, std::memory_order_relaxed);
  const uint64_t n = g_compared.fetch_add(1, std::memory_order_relaxed) + 1;
  if (n == 1000 || (n & ((uint64_t(1) << 18) - 1)) == 0)
    REXLOG_INFO("[hot] sub_82277E70 (hand, transform chain): {} calls compared with the reference path, 0 differences", n);
  return true;
}

[[gnu::noinline]] inline bool Run(PPCContext& ctx, uint8_t* base) {
  const PPCRegister r1_in = ctx.r1;
  PPCRegister r1 = r1_in;
  r1.u32 = r1_in.u32 - 304;
  if (!detail::Straight(r1.u32 - 176, 480)) return false;
  std::memset(::banjo::hot::Raw(base, r1_in.u32 - 80), 0, 24);
  katamari::StoreW(::banjo::hot::Raw(base, r1.u32), r1_in.u32);
  const PPCRegister r31 = ctx.r3;
  ctx.r1 = r1;
  sub_822889D8(ctx, base);
  ctx.r3 = r31;
  sub_82275268(ctx, base);
  const Entry e{r31, ctx.r1, ctx.f11, ctx.f12, ctx.f13, ctx.lr};
  if (!g_off.load(std::memory_order_relaxed)) {
    static std::atomic<int8_t> verify_latch{0};
    const bool verify = ::rex::LatchedFlag(
        verify_latch, [] { return REXCVAR_GET(katamari_hand_transform_chain_verify) || REXCVAR_GET(banjo_cpu_verify); });
    const uint32_t n = g_calls.load(std::memory_order_relaxed);
    g_calls.store(n + 1, std::memory_order_relaxed);
    if (verify || n < 2000 || (n & 255) == 0) {
      if (Check(ctx, base, e)) return true;
    } else if (Registers<false>(ctx, base, e)) {
      return true;
    }
  }
  Reference(ctx, base, e);
  return true;
}

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if constexpr (!std::is_same_v<S, ::banjo::hot::Fast>) {
    return false;
  } else {
    if (!katamari::KOn(kXformChain)) [[unlikely]] return false;
    return Run(ctx, base);
  }
}

}

namespace n_8223A970 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  using katamari::KOn;
  using katamari::Overlap;
  if (!KOn(kXlateMul) || !KOn(kMatCopy) || !KOn(kMatTranslation) || !KOn(kMatMul)) [[unlikely]] return false;
  const uint32_t m = ctx.r3.u32, v = ctx.r4.u32, r1 = ctx.r1.u32, f = r1 - 176;
  if (!detail::Straight(f, 176) || !detail::Straight(m, 64) || !detail::Straight(v, 12)) [[unlikely]] return false;
  if (Overlap(m, 64, v, 12) || Overlap(m, 64, f, 176) || Overlap(v, 12, f, 176)) [[unlikely]] return false;
  if (uint32_t(n_82277E70::kZeroVa + 7u - m) < 64u + 7u) [[unlikely]] return false;
  const uint32_t one = n_82277E70::L32(base, n_82277E70::kOneVa), zero = n_82277E70::L32(base, n_82277E70::kZeroVa);
  uint32_t vec[3] = {n_82277E70::L32(base, v), n_82277E70::L32(base, v + 4), n_82277E70::L32(base, v + 8)};
  if (katamari::Snan(one) | katamari::Snan(zero) | katamari::Snan(vec[0]) | katamari::Snan(vec[1]) |
      katamari::Snan(vec[2])) [[unlikely]]
    return false;
  n_82277E70::M4 old = n_82277E70::LoadM(base, m);
  if (n_82277E70::Snan(old)) [[unlikely]] return false;
  s.Hand(kXlateMul, 64);
  if (!s.Note(r1 - 24, 24) || !s.Note(f, 4) || !s.Note(f + 80, 64) || !s.Note(m, 64)) [[unlikely]] return true;
  constexpr bool kAll = kGuarded || !std::is_same_v<S, ::banjo::hot::Fast>;
  constexpr uint32_t kV = kLeaveV<0x8223A970u, kAll>;
  if constexpr (kAll || kLeaveFrames) {
    n_82277E70::TranslateFrame(ctx, base, r1);
    n_82277E70::StoreM(base, f + 80, old);
    ::banjo::hot::Card(base, f + 80, 64);
  } else {
    ctx.lr = uint64_t(uint32_t(ctx.lr));
  }
  ctx.fpscr.enableFlushMode();
  katamari::Fence();
  n_82277E70::PinM(old);
  for (auto& w : vec) katamari::PinW(w);
  n_82277E70::V regs[14];
  n_82277E70::M4 r = n_82277E70::MatMulRegs(n_82277E70::Translation(one, zero, vec), old, regs);
  for (int k = 0; k < 14; ++k)
    if (kV >> k & 1) katamari::Pin(regs[k]);
  n_82277E70::PinM(r);
  ::banjo::hot::Card(base, m, 64);
  n_82277E70::StoreM(base, m, r);
  ctx.f13.f64 = katamari::WidenF(one);
  ctx.r8.s64 = 64;
  ctx.r9.s64 = 16;
  ctx.r10.s64 = 32;
  PPCVRegister* vr[14] = {&ctx.v0, &ctx.v1, &ctx.v2, &ctx.v3, &ctx.v4, &ctx.v5, &ctx.v6,
                          &ctx.v7, &ctx.v8, &ctx.v9, &ctx.v10, &ctx.v11, &ctx.v12, &ctx.v13};
  for (int k = 0; k < 14; ++k)
    if (kV >> k & 1) katamari::PutV(*vr[k], regs[k]);
  PPCRegister fr = ctx.r1;
  fr.u32 = f;
  ctx.r4.s64 = fr.s64 + 80;
  fr.s64 = fr.s64 + 176;
  ctx.r1 = fr;
  return true;
}

}

namespace n_82265C08 {

using V = simde__m128i;
[[gnu::always_inline]] inline V LdV(uint8_t* base, uint32_t ea) {
  return REX_BSWAP128(simde_mm_load_si128(reinterpret_cast<const V*>(::banjo::hot::Raw(base, ea & ~0xFu))));
}
[[gnu::always_inline]] inline void StV(uint8_t* base, uint32_t ea, V v) {
  simde_mm_store_si128(reinterpret_cast<V*>(::banjo::hot::Raw(base, ea & ~0xFu)), REX_BSWAP128(v));
}
[[gnu::always_inline]] inline V Dp(V a, V b) {
  return simde_mm_castps_si128(simde_mm_dp_ps(simde_mm_castsi128_ps(a), simde_mm_castsi128_ps(b), 0xFF));
}
[[gnu::always_inline]] inline V Hi(V a, V b) { return simde_mm_unpackhi_epi32(a, b); }
[[gnu::always_inline]] inline V Lo(V a, V b) { return simde_mm_unpacklo_epi32(a, b); }

[[gnu::always_inline, maybe_unused]] inline void PrefetchNext(uint8_t* base, uint32_t corners) {
  if ((corners & 0xFFFu) + 336u > 0x1000u) return;
  const uint32_t next = katamari::LoadW(::banjo::hot::Raw(base, corners + 332));
  if (next == 0) return;
  static constexpr uint32_t kLines[] = {64, 128, 1152, 1216, 1280, 1408, 1472, 1536};
  for (const uint32_t off : kLines) __builtin_prefetch(::banjo::hot::Raw(base, next + off), 0, 3);
}

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!katamari::KOn(kBoxTest)) [[unlikely]] return false;
  const uint32_t r1 = ctx.r1.u32;
  if (r1 & 0xFu) [[unlikely]] return false;
  if (!detail::Straight(r1 - 16, 16 + 152)) [[unlikely]] return false;
  const uint32_t corners = katamari::LoadW(::banjo::hot::Raw(base, r1 + 148));
  if (!detail::Straight(corners & ~0xFu, 8 * 16)) [[unlikely]] return false;
  if constexpr (std::is_same_v<S, ::banjo::hot::Fast>) {
#if defined(RENUT_PREFETCH_AHEAD) && defined(REX_PF_SITE_82265D50)
    REX_PF_SITE_82265D50(corners);
#else
    PrefetchNext(base, corners);
#endif
  }
  s.Hand(kBoxTest, 8 * 16);
  if (!s.Note(r1 + 16, 64)) [[unlikely]] return true;
  uint8_t* sp = ::banjo::hot::Raw(base, r1);
  auto std64 = [&](uint32_t off, uint64_t v) {
    const uint64_t be = __builtin_bswap64(v);
    std::memcpy(sp + off, &be, 8);
  };
  constexpr bool kAll = kGuarded || !std::is_same_v<S, ::banjo::hot::Fast>;
  constexpr uint32_t kV = kLeaveV<0x82265C08u, kAll>;
  constexpr bool kFrame = kAll || kLeaveFrames;
  if constexpr (kFrame) {
    std64(64, ctx.r9.u64);
    std64(72, ctx.r10.u64);
    std64(56, ctx.r8.u64);
    std64(16, ctx.r3.u64);
    std64(24, ctx.r4.u64);
    std64(32, ctx.r5.u64);
    std64(40, ctx.r6.u64);
    std64(48, ctx.r7.u64);
  }
  const V arg0 = simde_mm_set_epi64x(ctx.r3.s64, ctx.r4.s64), arg1 = simde_mm_set_epi64x(ctx.r5.s64, ctx.r6.s64);
  const V arg2 = simde_mm_set_epi64x(ctx.r7.s64, ctx.r8.s64), arg3 = simde_mm_set_epi64x(ctx.r9.s64, ctx.r10.s64);
  PPCRegister r8;
  r8.s64 = int64_t(-2100953088) + 20208;
  const uint32_t flag = katamari::LoadW(::banjo::hot::Raw(base, 0x82C64F00u));
  V v13;
  if ((flag & 1u) == 0) {
    if (!s.Note(r1 - 16, 16) || !s.Note(0x82C64F00u, 4) || !s.Note(0x82C64EF0u, 16)) [[unlikely]] return true;
    katamari::StoreW(sp - 16, 0xC0000000u);
    katamari::StoreW(sp - 12, 0xC0000000u);
    katamari::StoreW(sp - 8, 0xC0000000u);
    katamari::StoreW(sp - 4, 0u);
    katamari::StoreW(::banjo::hot::Raw(base, 0x82C64F00u), flag | 1u);
    ::banjo::hot::Card(base, 0x82C64F00u, 4);
    v13 = LdV(base, r1 - 16);
    ::banjo::hot::Card(base, 0x82C64EF0u, 16);
    StV(base, 0x82C64EF0u, v13);
  } else {
    v13 = LdV(base, 0x82C64EF0u);
  }
  V v0 = arg2;
  V v10 = arg0;
  V v12 = Hi(v0, v10);
  v10 = Lo(v0, v10);
  V v8 = arg3;
  V v7 = arg1;
  V v11 = Hi(v8, v7);
  V v6 = Lo(v8, v7);
  v0 = Hi(v11, v12);
  V v9 = LdV(base, r1 + 80);
  v12 = Lo(v11, v12);
  v11 = Hi(v6, v10);
  v10 = Lo(v6, v10);
  ctx.fpscr.enableFlushMode();
  katamari::Fence();
#if !defined(RENUT_HAND_MATRIX_DOTS)
  katamari::Pin(v9), katamari::Pin(v10), katamari::Pin(v11);
#else
  katamari::Pin(v0), katamari::Pin(v9), katamari::Pin(v10), katamari::Pin(v11), katamari::Pin(v12);
#endif
#if !defined(RENUT_HAND_MATRIX_DOTS)
  V v5;
  const V a0 = arg0, a1 = arg1, a2 = arg2, a3 = arg3;
  const V b1 = LdV(base, r1 + 96);
  V m0 = katamari::MatRow(v9, a0, a1, a2, a3), m1 = katamari::MatRow(b1, a0, a1, a2, a3);
  V m2 = katamari::MatRow(LdV(base, r1 + 112), a0, a1, a2, a3), m3 = katamari::MatRow(LdV(base, r1 + 128), a0, a1, a2, a3);
  const V v1 = Dp(b1, v10), v2 = Dp(v9, v11);
  const V v3 = simde_mm_setzero_si128();
  const V sign = simde_mm_set1_epi32(int(0x80000000)), bit30 = simde_mm_set1_epi32(int(0x40000000));
  const uint8_t* pc = ::banjo::hot::Raw(base, corners & ~0xFu);
  uint32_t r9 = 8, r10 = 0, r3 = 1;
  V corner{}, t{};
  V one = simde_mm_set1_epi32(0x3F800000);
  katamari::Pin(one);
  const simde__m128 w3 = simde_mm_mul_ps(simde_mm_castsi128_ps(one), simde_mm_castsi128_ps(m3));
  for (;;) {
    corner = REX_BSWAP128(simde_mm_load_si128(reinterpret_cast<const V*>(pc)));
    pc += 16;
    const simde__m128 c = simde_mm_castsi128_ps(corner);
    const simde__m128 lo = simde_mm_add_ps(w3, simde_mm_mul_ps(::rex::ppc::VecSplatLane<1>(c), simde_mm_castsi128_ps(m2)));
    const simde__m128 hi = simde_mm_add_ps(simde_mm_mul_ps(::rex::ppc::VecSplatLane<2>(c), simde_mm_castsi128_ps(m1)),
                                           simde_mm_mul_ps(::rex::ppc::VecSplatLane<3>(c), simde_mm_castsi128_ps(m0)));
    const simde__m128 out = simde_mm_add_ps(lo, hi);
    t = simde_mm_castps_si128(out);
    const simde__m128 w = ::rex::ppc::VecSplatLane<0>(out);
    const V above = simde_mm_and_si128(simde_mm_castps_si128(simde_mm_cmpgt_ps(out, w)), sign);
    const V below = simde_mm_and_si128(
        simde_mm_castps_si128(simde_mm_cmplt_ps(out, simde_mm_xor_ps(w, simde_mm_castsi128_ps(sign)))), bit30);
    v13 = simde_mm_and_si128(v13, simde_mm_or_si128(above, below));
    if (!katamari::AnyLane(v13)) {
      r10 = 0x80u;
      r3 = 0;
      break;
    }
    if (--r9 == 0) break;
  }
  v0 = simde_mm_cmpeq_epi32(v13, v3);
  const V c5 = Hi(Hi(m3, m1), Hi(m2, m0)), c4 = Hi(Lo(m3, m1), Lo(m2, m0));
  corner = simde_mm_insert_epi32(corner, int32_t(0x3F800000), 0);
  v5 = Dp(corner, c4);
  v10 = Dp(corner, c5);
  v11 = katamari::DpPair(corner, c4, c5);
  v12 = simde_mm_shuffle_epi32(t, 0x0);
  v6 = m3, v7 = m2, v8 = m1, v9 = m0;
#else
  v6 = Dp(v9, v0);
  V v5 = Dp(v9, v12);
  V v2 = Dp(v9, v11);
  v8 = LdV(base, r1 + 96);
  katamari::Pin(v8);
  v9 = Dp(v9, v10);
  V v4 = Dp(v8, v12);
  V v3 = Dp(v8, v0);
  V v1 = Dp(v8, v10);
  v8 = Dp(v8, v11);
  v7 = LdV(base, r1 + 112);
  katamari::Pin(v7);
  const V v30 = Dp(v7, v12);
  const V v31 = Dp(v7, v10);
  const V v29 = Dp(v7, v11);
  v7 = Dp(v7, v0);
  v6 = Hi(v2, v6);
  v9 = Hi(v9, v5);
  v5 = Hi(v1, v4);
  v9 = Hi(v9, v6);
  v6 = LdV(base, r1 + 128);
  katamari::Pin(v6);
  v10 = Dp(v6, v10);
  v12 = Dp(v6, v12);
  v8 = Hi(v8, v3);
  v11 = Dp(v6, v11);
  v0 = Dp(v6, v0);
  v4 = Hi(v31, v30);
  v7 = Hi(v29, v7);
  v8 = Hi(v5, v8);
  v3 = simde_mm_setzero_si128();
  v7 = Hi(v4, v7);
  v12 = Hi(v10, v12);
  v0 = Hi(v11, v0);
  v6 = Hi(v12, v0);
  const V m0 = Hi(v7, v9), m12 = Hi(v6, v8), m10 = Lo(v6, v8), m11 = Lo(v7, v9);
  const V c5 = Hi(m12, m0), c12 = Lo(m12, m0), c4 = Hi(m10, m11), c11 = Lo(m10, m11);
  const uint8_t* pc = ::banjo::hot::Raw(base, corners & ~0xFu);
  uint32_t r9 = 8, r10 = 0, r3 = 1;
  V t{};
  for (;;) {
    const V corner = REX_BSWAP128(simde_mm_load_si128(reinterpret_cast<const V*>(pc)));
    pc += 16;
    v0 = simde_mm_insert_epi32(corner, int32_t(0x3F800000), 0);
    katamari::Pin(v0);
    v10 = Dp(v0, c5);
    v12 = Dp(v0, c12);
    v5 = Dp(v0, c4);
    v0 = Dp(v0, c11);
    v11 = Hi(v5, v10);
    v0 = Hi(v0, v12);
    v0 = Hi(v0, v11);
    v12 = simde_mm_shuffle_epi32(v0, 0x0);
    t = v0;
    const V vtemp = simde_mm_castps_si128(simde_mm_and_ps(
        simde_mm_cmpgt_ps(simde_mm_castsi128_ps(v0), simde_mm_castsi128_ps(v12)),
        simde_mm_castsi128_ps(simde_mm_set1_epi32(int(0x80000000)))));
    v0 = simde_mm_castps_si128(simde_mm_and_ps(
        simde_mm_cmplt_ps(simde_mm_castsi128_ps(v0),
                          simde_mm_xor_ps(simde_mm_castsi128_ps(v12), simde_mm_castsi128_ps(simde_mm_set1_epi32(int(0x80000000))))),
        simde_mm_castsi128_ps(simde_mm_set1_epi32(int(0x40000000)))));
    v0 = simde_mm_or_si128(vtemp, v0);
    v13 = simde_mm_and_si128(v13, v0);
    v0 = simde_mm_cmpeq_epi32(v13, v3);
    const bool all = simde_mm_movemask_ps(simde_mm_castsi128_ps(v0)) == 0xF;
    r10 = all ? 0x80u : 0u;
    if (all) {
      r3 = 0;
      break;
    }
    if (--r9 == 0) break;
  }
#endif
  if constexpr (kFrame) {
    if (!s.Note(r1 - 16, 16)) [[unlikely]] return true;
    ::banjo::hot::Card(base, r1 - 16, 16);
    StV(base, r1 - 16, t);
  }
  ctx.r3.s64 = r3;
  ctx.r8 = r8;
  ctx.r9.s64 = r9;
  ctx.r10.u64 = r10;
  using katamari::PutV;
  if constexpr (kV >> 0 & 1) PutV(ctx.v0, v0);
  if constexpr (kV >> 1 & 1) PutV(ctx.v1, v1);
  if constexpr (kV >> 2 & 1) PutV(ctx.v2, v2);
  if constexpr (kV >> 3 & 1) PutV(ctx.v3, v3);
  if constexpr (kV >> 4 & 1) PutV(ctx.v4, c4);
  if constexpr (kV >> 5 & 1) PutV(ctx.v5, v5);
  if constexpr (kV >> 6 & 1) PutV(ctx.v6, v6);
  if constexpr (kV >> 7 & 1) PutV(ctx.v7, v7);
  if constexpr (kV >> 8 & 1) PutV(ctx.v8, v8);
  if constexpr (kV >> 9 & 1) PutV(ctx.v9, v9);
  if constexpr (kV >> 10 & 1) PutV(ctx.v10, v10);
  if constexpr (kV >> 11 & 1) PutV(ctx.v11, v11);
  if constexpr (kV >> 12 & 1) PutV(ctx.v12, v12);
  if constexpr (kV >> 13 & 1) PutV(ctx.v13, v13);
  return true;
}

}

}
