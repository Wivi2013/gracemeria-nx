namespace banjo::hand {

enum : uint32_t {
  kMemcpy = 0,
  kMemset = 1,
  kConstants = 2,
  kFlush = 3,
  kAudioFilter = 4,
  kXAudioMix = 5,
  kGlyphWidth = 6,
  kWcscmp = 7,
  kGlyphIndex = 8,
  kNthById = 9,
  kRecordSum = 10,
  kSphereFrustum = 11,
  kPairTest = 12,
  kSphereMerge = 13,
  kBoxMerge = 14,
  kMatrixMultiply = 15,
  kMatrixMultiplyVmx = 16,
  kTrackStep = 17,
  kBoxFrustum = 18,
  kNatives = 19
};
extern uint8_t g_state[kNatives];
uint8_t Init(uint32_t which);
[[gnu::always_inline]] inline bool On(uint32_t which) {
  const uint8_t state = g_state[which];
  if (state == 2) [[likely]] return true;
  return state == 0 && Init(which) == 2;
}

namespace n_82448F40 {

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

namespace n_82449470 {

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
#if !defined(REX_NV_SAVES_ELIDE)
  {
    const uint32_t slot = ctx.r1.u32 - 8u;
    if (!s.Note(slot, 8)) [[unlikely]] return true;
    std::memset(::banjo::hot::Raw(base, slot), 0, 8);
  }
#endif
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

namespace n_8222EFA8 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return constants::Upload(ctx, base, s, 120, 0);
}
}

namespace n_8222F0D8 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return constants::Upload(ctx, base, s, 376, 8);
}
}

namespace n_821ED780 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return flush::Runs<S, 4, 144>(ctx, base, s);
}
}

namespace n_8222D0E8 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return flush::Runs<S, 64, 176>(ctx, base, s);
}
}

namespace n_82B0DCB8 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return audio_filter::Run(ctx, base, s);
}
}

namespace n_820BC7A8 {

namespace detail {
[[gnu::always_inline]] inline uint32_t U16(uint8_t* base, uint32_t a) {
  uint16_t v;
  std::memcpy(&v, ::banjo::hot::Raw(base, a), 2);
  return __builtin_bswap16(v);
}
[[gnu::always_inline]] inline uint32_t U32(uint8_t* base, uint32_t a) {
  uint32_t v;
  std::memcpy(&v, ::banjo::hot::Raw(base, a), 4);
  return __builtin_bswap32(v);
}
[[gnu::always_inline]] inline double F32(uint8_t* base, uint32_t a) {
  const uint32_t v = U32(base, a);
  float f;
  std::memcpy(&f, &v, 4);
  return double(f);
}
}

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kGlyphWidth)) [[unlikely]] return false;
  const uint32_t font = ctx.r3.u32;
  uint32_t width = 0;
  if (detail::U32(base, font + 32) == 0) {
    width = detail::U16(base, font + 26);
  } else if (const uint32_t code = ctx.r4.u32 & 0xFFFFu; code - 150u >= 3u) {
    const uint32_t n = detail::U32(base, font + 20);
    uint32_t i = 0;
    if (n) {
      const uint32_t codes = detail::U32(base, font + 332);
      if (n > 0x7FFFFFFFu || !::banjo::hand::detail::Straight(codes, n * 2u)) [[unlikely]] return false;
      const uint8_t* p = ::banjo::hot::Raw(base, codes);
      const uint16_t key = __builtin_bswap16(uint16_t(code));
      for (; i < n; ++i) {
        uint16_t v;
        std::memcpy(&v, p + 2u * i, 2);
        if (v == key) break;
      }
      if (i == n) i = 0;
    }
    width = detail::U16(base, detail::U32(base, font + 336) + (i << 4) + 8u);
  }
  ctx.fpscr.disableFlushMode();
  const double scale = detail::F32(base, font + 356), size = detail::F32(base, font + 348);
  const double product = double(float(scale) * float(size));
  const double w = double(float(double(int64_t(int32_t(width)))));
  const double sum = double(float(std::fma(product, w, double(0.5f))));
  const int64_t word = rex::ppc::fctiwz(sum);
  const uint32_t slot = ctx.r1.u32 - 16u;
  if (!s.Note(slot, 8)) [[unlikely]] return true;
  const uint64_t saved = __builtin_bswap64(uint64_t(word));
  std::memcpy(::banjo::hot::Raw(base, slot), &saved, 8);
  ctx.r3.u64 = uint32_t(uint64_t(word));
  return true;
}

}

namespace kef {
[[gnu::always_inline]] inline uint32_t U8(uint8_t* base, uint32_t a) { return *::banjo::hot::Raw(base, a); }
[[gnu::always_inline]] inline uint32_t U16(uint8_t* base, uint32_t a) {
  uint16_t v;
  std::memcpy(&v, ::banjo::hot::Raw(base, a), 2);
  return __builtin_bswap16(v);
}
[[gnu::always_inline]] inline uint16_t U16Raw(uint8_t* base, uint32_t a) {
  uint16_t v;
  std::memcpy(&v, ::banjo::hot::Raw(base, a), 2);
  return v;
}
[[gnu::always_inline]] inline uint32_t U32(uint8_t* base, uint32_t a) {
  uint32_t v;
  std::memcpy(&v, ::banjo::hot::Raw(base, a), 4);
  return __builtin_bswap32(v);
}
[[gnu::always_inline]] inline double F32(uint8_t* base, uint32_t a) {
  const uint32_t v = U32(base, a);
  float f;
  std::memcpy(&f, &v, 4);
  return double(f);
}
[[gnu::always_inline]] inline float Fl(uint8_t* base, uint32_t a) {
  const uint32_t v = U32(base, a);
  float f;
  std::memcpy(&f, &v, 4);
  return f;
}
[[gnu::always_inline]] inline uint32_t Bits(float f) {
  uint32_t v;
  std::memcpy(&v, &f, 4);
  return v;
}
[[gnu::always_inline]] inline uint32_t Quiet(uint32_t b) {
  return (b & 0x7FFFFFFFu) > 0x7F800000u ? (b | 0x00400000u) : b;
}
template <class S>
[[gnu::always_inline]] inline bool Put32(S& s, uint8_t* base, uint32_t a, uint32_t v) {
  if (!s.Note(a, 4)) [[unlikely]] return false;
  const uint32_t swapped = __builtin_bswap32(v);
  std::memcpy(::banjo::hot::Raw(base, a), &swapped, 4);
  ::banjo::hot::Card(base, a, 4);
  return true;
}
template <class S>
[[gnu::always_inline]] inline bool Put8(S& s, uint8_t* base, uint32_t a, uint8_t v) {
  if (!s.Note(a, 1)) [[unlikely]] return false;
  *::banjo::hot::Raw(base, a) = v;
  ::banjo::hot::Card(base, a, 1);
  return true;
}
template <class S>
[[gnu::always_inline]] inline bool Stack32(S& s, uint8_t* base, uint32_t a, uint32_t v) {
  if (!s.Note(a, 4)) [[unlikely]] return false;
  const uint32_t swapped = __builtin_bswap32(v);
  std::memcpy(::banjo::hot::Raw(base, a), &swapped, 4);
  return true;
}
template <class S>
[[gnu::always_inline]] inline bool Stack64(S& s, uint8_t* base, uint32_t a, uint64_t v) {
  if (!s.Note(a, 8)) [[unlikely]] return false;
  const uint64_t swapped = __builtin_bswap64(v);
  std::memcpy(::banjo::hot::Raw(base, a), &swapped, 8);
  return true;
}
[[gnu::always_inline]] inline float Fmadds(float a, float b, float c) {
  return float(std::fma(double(a), double(b), double(c)));
}
}

namespace n_82447298 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kWcscmp)) [[unlikely]] return false;
  uint32_t a = ctx.r3.u32, b = ctx.r4.u32;
  int32_t d = 0;
  for (;;) {
    const uint16_t cb = kef::U16Raw(base, b), ca = kef::U16Raw(base, a);
    if (ca != cb) {
      d = int32_t(__builtin_bswap16(ca)) - int32_t(__builtin_bswap16(cb));
      break;
    }
    if (cb == 0) break;
    a += 2u;
    b += 2u;
  }
  ctx.r3.s64 = d < 0 ? -1 : d > 0 ? 1 : 0;
  return true;
}

}

namespace n_820BCB70 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kGlyphIndex)) [[unlikely]] return false;
  const uint32_t font = ctx.r3.u32;
  if (kef::U8(base, font + 460) == 0) {
    ctx.r3.u64 = ctx.r4.u64;
    return true;
  }
  const uint32_t n = kef::U32(base, font + 20);
  uint32_t i = 0;
  if (n) {
    const uint32_t codes = kef::U32(base, font + 332);
    if (n > 0x7FFFFFFFu || !::banjo::hand::detail::Straight(codes, n * 2u)) [[unlikely]] return false;
    const uint8_t* p = ::banjo::hot::Raw(base, codes);
    const uint16_t key = __builtin_bswap16(uint16_t(ctx.r4.u32 & 0xFFFFu));
    for (; i < n; ++i) {
      uint16_t v;
      std::memcpy(&v, p + 2u * i, 2);
      if (v == key) break;
    }
    if (i == n) i = 0;
  }
  ctx.r3.u64 = kef::U16(base, kef::U32(base, font + 456) + uint32_t(i << 1));
  return true;
}

}

namespace n_82180D78 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kNthById)) [[unlikely]] return false;
  const uint32_t list = kef::U32(base, ctx.r3.u32 + 4u);
  const int32_t count = int32_t(kef::U32(base, list + 4u));
  const int32_t id = ctx.r4.s32, want = ctx.r5.s32;
  int32_t seen = 0;
  for (int32_t i = 0; i < count; ++i) {
    const uint32_t size = kef::U32(base, list + 8u), array = kef::U32(base, list + 16u);
    const uint32_t element = kef::U32(base, uint32_t(int64_t(int32_t(size)) * int64_t(i)) + array);
    if (int32_t(kef::U32(base, element + 104u)) == id) {
      if (want == seen) {
        ctx.r3.s64 = i;
        return true;
      }
      ++seen;
    }
  }
  ctx.r3.s64 = -1;
  return true;
}

}

namespace n_820CC0E0 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kRecordSum)) [[unlikely]] return false;
  const uint32_t owner = ctx.r3.u32;
  const int32_t count = int32_t(kef::U32(base, kef::U32(base, owner + 224u) + 16u));
  uint64_t sum = 0;
  if (count > 0) {
    uint32_t p = kef::U32(base, owner + 264u) + 52u;
    for (int32_t k = 0; k < count; ++k, p += 88u) sum += kef::U32(base, p);
  }
  ctx.r3.u64 = sum;
  return true;
}

}

namespace n_820D9A48 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kSphereFrustum)) [[unlikely]] return false;
  const uint32_t frustum = ctx.r3.u32;
  if (kef::U8(base, frustum + 116u) == 0) {
    ctx.r3.u64 = 2;
    return true;
  }
  ctx.fpscr.disableFlushMode();
  const uint32_t centre = ctx.r4.u32;
  const double z = kef::F32(base, centre + 8u), y = kef::F32(base, centre + 4u), x = kef::F32(base, centre + 0u);
  const double r = ctx.f1.f64, neg_r = -r;
  bool crosses = false;
  double dist = 0.0;
  for (uint32_t i = 0; i < 6; ++i) {
    const uint32_t plane = frustum + 20u + 16u * i;
    const double nz = kef::F32(base, plane + 8u);
    const double t9 = double(float(nz) * float(z));
    const double nx = kef::F32(base, plane + 0u), ny = kef::F32(base, plane + 4u), d = kef::F32(base, plane + 12u);
    const double t5 = double(float(std::fma(nx, x, t9)));
    const double t4 = double(float(std::fma(y, ny, t5)));
    dist = double(float(t4) + float(d));
    if (dist < neg_r) {
      ctx.r3.u64 = 0;
      return true;
    }
    if (dist < r) crosses = true;
  }
  if (crosses) {
    ctx.r3.u64 = 1;
    return true;
  }
  const uint32_t out = ctx.r6.u32;
  if (out != 0) {
    const float v = float(dist + r);
    uint32_t bits;
    std::memcpy(&bits, &v, 4);
    if (!s.Note(out, 4)) [[unlikely]] return true;
    const uint32_t swapped = __builtin_bswap32(bits);
    std::memcpy(::banjo::hot::Raw(base, out), &swapped, 4);
    ::banjo::hot::Card(base, out, 4);
  }
  ctx.r3.u64 = 2;
  return true;
}

}

namespace n_8214A1D0 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kPairTest)) [[unlikely]] return false;
  const uint32_t a = ctx.r4.u32, b = ctx.r5.u32;
  {
    const uint32_t sp = ctx.r1.u32;
    const uint64_t saved[8] = {ctx.r24.u64, ctx.r25.u64, ctx.r26.u64, ctx.r27.u64,
                               ctx.r28.u64, ctx.r29.u64, ctx.r30.u64, ctx.r31.u64};
    for (uint32_t k = 0; k < 8; ++k) {
      if (!kef::Stack64(s, base, sp - 72u + 8u * k, saved[k])) [[unlikely]] return true;
    }
    if (!kef::Stack32(s, base, sp - 8u, uint32_t(ctx.lr))) [[unlikely]] return true;
    if (!kef::Stack32(s, base, sp - 160u, sp)) [[unlikely]] return true;
  }
  const uint32_t gb = kef::U32(base, b + 48u);
  if (kef::U32(base, a + 48u) == gb && kef::U32(base, a + 40u) == 0 && kef::U32(base, b + 40u) == 0) {
    ctx.r3.u64 = 0;
    return true;
  }
  const uint32_t fb = kef::U16(base, b + 28u);
  if (!(fb & 1u) || !((fb >> 2) & 1u) || (kef::U16(base, a + 30u) & kef::U16(base, b + 30u))) {
    ctx.r3.u64 = 0;
    return true;
  }
  const uint32_t fa = kef::U16(base, a + 28u);
  if (!((fa >> 5) & 1u) && !((fb >> 5) & 1u)) {
    const uint32_t count = kef::U32(base, a + 56u);
    for (uint32_t i = 0; i < count; ++i) {
      if (kef::U32(base, a + 60u + 4u * i) == gb) {
        ctx.r3.u64 = 1;
        return true;
      }
    }
    ctx.r3.u64 = 0;
    return true;
  }
  ctx.fpscr.disableFlushMode();
  const float dy = kef::Fl(base, b + 20u) - kef::Fl(base, a + 20u);
  const float dx = kef::Fl(base, b + 16u) - kef::Fl(base, a + 16u);
  const float radii = kef::Fl(base, a + 0u) + kef::Fl(base, b + 0u);
  const float dz = kef::Fl(base, b + 24u) - kef::Fl(base, a + 24u);
  const float yy = dy * dy;
  const float rr = radii * radii;
  const float d2 = kef::Fmadds(dz, dz, kef::Fmadds(dx, dx, yy));
  if (d2 < rr || d2 == 0.0f) return false;
  ctx.r3.u64 = 0;
  return true;
}

}

namespace n_82149560 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kSphereMerge)) [[unlikely]] return false;
  {
    const uint32_t sp = ctx.r1.u32;
    if (!kef::Stack32(s, base, sp - 8u, uint32_t(ctx.lr))) [[unlikely]] return true;
    const uint64_t saved[8] = {ctx.f24.u64, ctx.f25.u64, ctx.f26.u64, ctx.f27.u64,
                               ctx.f28.u64, ctx.f29.u64, ctx.f30.u64, ctx.f31.u64};
    for (uint32_t k = 0; k < 8; ++k) {
      if (!kef::Stack64(s, base, sp - 72u + 8u * k, saved[k])) [[unlikely]] return true;
    }
  }
  ctx.fpscr.disableFlushMode();
  const double radius = ctx.f1.f64;
  if (radius == 0.0) return true;
  const uint32_t c = ctx.r3.u32, pr = ctx.r4.u32, o = ctx.r5.u32;
  const float f5 = kef::Fl(base, c + 4u) - kef::Fl(base, o + 4u);
  const float f4 = kef::Fl(base, c + 8u) - kef::Fl(base, o + 8u);
  const float f6 = kef::Fl(base, c + 0u) - kef::Fl(base, o + 0u);
  const float node = kef::Fl(base, pr);
  const float f2 = kef::Fmadds(f6, f6, kef::Fmadds(f4, f4, f5 * f5));
  const float dist = __builtin_sqrtf(f2);
  if (double(dist + float(radius)) <= double(node)) return true;
  if (double(node + dist) > radius) return false;
  for (uint32_t k = 0; k < 12u; k += 4u) {
    if (!kef::Put32(s, base, c + k, kef::U32(base, o + k))) [[unlikely]] return true;
  }
  if (!kef::Put32(s, base, pr, kef::Bits(float(radius)))) [[unlikely]] return true;
  return true;
}

}

namespace n_82149B08 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kBoxMerge)) [[unlikely]] return false;
  const uint32_t node = ctx.r3.u32, obj = ctx.r4.u32;
  if (!((kef::U16(base, obj + 28u) >> 3) & 1u)) return true;
  ctx.fpscr.disableFlushMode();
  auto lower = [&](uint32_t at, uint32_t bits) {
    float v, cur = kef::Fl(base, node + at);
    std::memcpy(&v, &bits, 4);
    return (v >= cur) || kef::Put32(s, base, node + at, kef::Quiet(bits));
  };
  auto upper = [&](uint32_t at, uint32_t bits) {
    float v, cur = kef::Fl(base, node + at);
    std::memcpy(&v, &bits, 4);
    return (v <= cur) || kef::Put32(s, base, node + at, kef::Quiet(bits));
  };
  if (kef::U32(base, obj + 40u) != 0) {
    if (!lower(8u, kef::U32(base, kef::U32(base, obj + 40u) + 8u))) return true;
    if (!lower(12u, kef::U32(base, kef::U32(base, obj + 40u) + 12u))) return true;
    if (!lower(16u, kef::U32(base, kef::U32(base, obj + 40u) + 16u))) return true;
    if (!upper(20u, kef::U32(base, kef::U32(base, obj + 40u) + 20u))) return true;
    if (!upper(24u, kef::U32(base, kef::U32(base, obj + 40u) + 24u))) return true;
    (void)upper(28u, kef::U32(base, kef::U32(base, obj + 40u) + 28u));
    return true;
  }
  const uint32_t x = kef::U32(base, obj + 16u), y = kef::U32(base, obj + 20u), z = kef::U32(base, obj + 24u);
  const uint32_t sp = ctx.r1.u32;
  if (!kef::Stack32(s, base, sp - 16u, x) || !kef::Stack32(s, base, sp - 12u, y) ||
      !kef::Stack32(s, base, sp - 8u, z)) [[unlikely]] return true;
  if (!lower(8u, x) || !lower(12u, y) || !lower(16u, z) || !upper(20u, x) || !upper(24u, y)) return true;
  (void)upper(28u, z);
  return true;
}

}

namespace n_8213AA78 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kMatrixMultiply)) [[unlikely]] return false;
  const uint32_t pa = ctx.r3.u32, pb = ctx.r4.u32, po = ctx.r5.u32;
  if (uint32_t(po - pa + 63u) < 127u || uint32_t(po - pb + 63u) < 127u) [[unlikely]] return false;
  if (pa > 0xFFFFFFC0u || pb > 0xFFFFFFC0u || po > 0xFFFFFFC0u) [[unlikely]] return false;
  if (!kef::Stack64(s, base, ctx.r1.u32 - 16u, ctx.r30.u64) || !kef::Stack64(s, base, ctx.r1.u32 - 8u, ctx.r31.u64))
      [[unlikely]] return true;
  ctx.fpscr.disableFlushMode();
  float a[16], b[16], out[16];
  for (uint32_t k = 0; k < 16; ++k) {
    a[k] = kef::Fl(base, pa + 4u * k);
    b[k] = kef::Fl(base, pb + 4u * k);
  }
  for (uint32_t i = 0; i < 4; ++i) {
    for (uint32_t j = 0; j < 4; ++j) {
      const float f9 = b[4 * i + 1] * a[4 + j];
      const float f5 = kef::Fmadds(b[4 * i + 2], a[8 + j], f9);
      const float f4 = kef::Fmadds(b[4 * i + 3], a[12 + j], f5);
      out[4 * i + j] = kef::Fmadds(a[j], b[4 * i + 0], f4);
    }
  }
  if (!s.Note(po, 64)) [[unlikely]] return true;
  uint8_t* d = ::banjo::hot::Raw(base, po);
  for (uint32_t k = 0; k < 16; ++k) {
    const uint32_t w = __builtin_bswap32(kef::Bits(out[k]));
    std::memcpy(d + 4 * k, &w, 4);
  }
  ::banjo::hot::Card(base, po, 64);
  return true;
}

}

namespace n_821FCD50 {

[[gnu::always_inline]] inline simde__m128i Row(uint8_t* base, uint32_t a) {
  return simde_mm_set_epi32(int32_t(kef::U32(base, a)), int32_t(kef::U32(base, a + 4u)),
                            int32_t(kef::U32(base, a + 8u)), int32_t(kef::U32(base, a + 12u)));
}

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kMatrixMultiplyVmx)) [[unlikely]] return false;
  const uint32_t po = ctx.r3.u32, pa = ctx.r4.u32, pb = ctx.r5.u32;
  if (po & 3u) [[unlikely]] return false;
  if (pa > 0xFFFFFFC0u || pb > 0xFFFFFFC0u || po > 0xFFFFFFC0u) [[unlikely]] return false;
  if (uint32_t(po - (ctx.r1.u32 - 8u) + 63u) < 71u) [[unlikely]] return false;
  if (!kef::Stack64(s, base, ctx.r1.u32 - 8u, ctx.r31.u64)) [[unlikely]] return true;
  const simde__m128i b0 = Row(base, pb), b1 = Row(base, pb + 16u), b2 = Row(base, pb + 32u), b3 = Row(base, pb + 48u);
  const simde__m128i a0 = Row(base, pa), a1 = Row(base, pa + 16u), a2 = Row(base, pa + 32u), a3 = Row(base, pa + 48u);
  const simde__m128i v54 = simde_mm_unpackhi_epi32(b2, b0);
  const simde__m128i v53 = simde_mm_unpackhi_epi32(b3, b1);
  const simde__m128i v61 = simde_mm_unpacklo_epi32(b3, b1);
  const simde__m128i v59 = simde_mm_unpacklo_epi32(b2, b0);
  const simde__m128 c58 = simde_mm_castsi128_ps(simde_mm_unpackhi_epi32(v53, v54));
  const simde__m128 c55 = simde_mm_castsi128_ps(simde_mm_unpackhi_epi32(v61, v59));
  const simde__m128 c57 = simde_mm_castsi128_ps(simde_mm_unpacklo_epi32(v53, v54));
  const simde__m128 c61 = simde_mm_castsi128_ps(simde_mm_unpacklo_epi32(v61, v59));
  ctx.fpscr.enableFlushMode();
  const simde__m128 r0 = simde_mm_castsi128_ps(a0), r1 = simde_mm_castsi128_ps(a1);
  const simde__m128 r2 = simde_mm_castsi128_ps(a2), r3 = simde_mm_castsi128_ps(a3);
  auto dp = [](simde__m128 x, simde__m128 y) { return simde_mm_castps_si128(simde_mm_dp_ps(x, y, 0xFF)); };
  const simde__m128i d59 = dp(r0, c58), d53 = dp(r0, c55), d54 = dp(r0, c57), d60 = dp(r0, c61);
  const simde__m128i d52 = dp(r1, c61), d51 = dp(r1, c57), d50 = dp(r1, c55), d56 = dp(r1, c58);
  const simde__m128i d49 = dp(r2, c61), d46 = dp(r2, c58), d48 = dp(r2, c57), d47 = dp(r2, c55);
  const simde__m128i d61 = dp(r3, c61), d57 = dp(r3, c57), d55 = dp(r3, c55), d58 = dp(r3, c58);
  const simde__m128i row0 = simde_mm_unpackhi_epi32(simde_mm_unpackhi_epi32(d60, d54), simde_mm_unpackhi_epi32(d53, d59));
  const simde__m128i row1 = simde_mm_unpackhi_epi32(simde_mm_unpackhi_epi32(d52, d51), simde_mm_unpackhi_epi32(d50, d56));
  const simde__m128i row2 = simde_mm_unpackhi_epi32(simde_mm_unpackhi_epi32(d49, d48), simde_mm_unpackhi_epi32(d47, d46));
  const simde__m128i row3 = simde_mm_unpackhi_epi32(simde_mm_unpackhi_epi32(d61, d57), simde_mm_unpackhi_epi32(d55, d58));
  if (!s.Note(po, 64)) [[unlikely]] return true;
  uint8_t* d = ::banjo::hot::Raw(base, po);
  const simde__m128i rows[4] = {row0, row1, row2, row3};
  for (uint32_t r = 0; r < 4; ++r) {
    alignas(16) uint32_t lanes[4];
    simde_mm_store_si128(reinterpret_cast<simde__m128i*>(lanes), rows[r]);
    for (uint32_t e = 0; e < 4; ++e) {
      const uint32_t w = __builtin_bswap32(lanes[3 - e]);
      std::memcpy(d + 16 * r + 4 * e, &w, 4);
    }
  }
  ::banjo::hot::Card(base, po, 64);
  return true;
}

}

namespace n_820C96C0 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kTrackStep)) [[unlikely]] return false;
  const uint32_t t = ctx.r3.u32, pt = ctx.r4.u32, pd = ctx.r5.u32;
  ctx.fpscr.disableFlushMode();
  ctx.r3.u64 = 0;
  if (kef::Fl(base, t + 20u) == 0.0f) return true;
  const uint32_t dir = kef::U8(base, pd);
  const float now = kef::Fl(base, pt), step = kef::Fl(base, 0x8248E2FCu);
  const float f11 = dir ? now - step : now + step;
  if (!kef::Put32(s, base, pt, kef::Bits(f11))) [[unlikely]] return true;
  float f0 = f11;
  bool to_end_test = false;
  if (!(f0 < kef::Fl(base, t + 4u))) {
    const uint32_t flags = kef::U32(base, t + 16u);
    ctx.r3.u64 = 1;
    if (flags & 1u) {
      if (!kef::Put8(s, base, pd, 1)) [[unlikely]] return true;
      const float len = kef::Fl(base, t + 4u);
      const float over = kef::Fl(base, pt) - len;
      if (!kef::Put32(s, base, pt, kef::Bits(len - over))) [[unlikely]] return true;
    } else if (flags & 2u) {
      if (!kef::Put32(s, base, pt, kef::Bits(f0 - kef::Fl(base, t + 4u)))) [[unlikely]] return true;
    }
  } else if (f0 >= 0.0f) {
    to_end_test = true;
  } else {
    ctx.r3.u64 = 1;
    if (!kef::Put8(s, base, pd, 0)) [[unlikely]] return true;
    const uint32_t bits = kef::Quiet(kef::U32(base, pt)) ^ 0x80000000u;
    if (!kef::Put32(s, base, pt, bits)) [[unlikely]] return true;
  }
  if (!to_end_test) {
    f0 = kef::Fl(base, pt);
    if (!(f0 >= 0.0f)) {
      (void)kef::Put32(s, base, pt, 0u);
      return true;
    }
  }
  const float len = kef::Fl(base, t + 4u);
  if (f0 < len) return true;
  (void)kef::Put32(s, base, pt, kef::Bits(len - kef::Fl(base, 0x82088400u)));
  return true;
}

}

namespace n_820BF340 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kBoxFrustum)) [[unlikely]] return false;
  const uint32_t planes = ctx.r3.u32, lo = ctx.r4.u32, hi = ctx.r5.u32;
  ctx.fpscr.disableFlushMode();
  const float xs[2] = {kef::Fl(base, lo + 0u), kef::Fl(base, hi + 0u)};
  const float ys[2] = {kef::Fl(base, lo + 4u), kef::Fl(base, hi + 4u)};
  const float zs[2] = {kef::Fl(base, lo + 8u), kef::Fl(base, hi + 8u)};
  {
    const uint32_t sp = ctx.r1.u32;
    if (!s.Note(sp - 96u, 96)) [[unlikely]] return true;
    uint8_t* t = ::banjo::hot::Raw(base, sp - 96u);
    for (uint32_t c = 0; c < 8; ++c) {
      const uint32_t w[3] = {__builtin_bswap32(kef::Quiet(kef::Bits(xs[(c >> 2) & 1u]))),
                             __builtin_bswap32(kef::Quiet(kef::Bits(ys[(c >> 1) & 1u]))),
                             __builtin_bswap32(kef::Quiet(kef::Bits(zs[c & 1u])))};
      std::memcpy(t + 12u * c, w, 12);
    }
  }
  bool crosses = false;
  for (uint32_t k = 0; k < 6; ++k) {
    const uint32_t p = planes + 16u * k;
    const float nx = kef::Fl(base, p + 0u), ny = kef::Fl(base, p + 4u), nz = kef::Fl(base, p + 8u);
    const float d = kef::Fl(base, p + 12u);
    const uint32_t sx = nx > 0.0f, sy = ny > 0.0f, sz = nz > 0.0f;
    float f8 = ys[sy] * ny;
    float f5 = kef::Fmadds(zs[sz], nz, f8);
    float f4 = kef::Fmadds(xs[sx], nx, f5);
    if (f4 + d < 0.0f) {
      ctx.r3.u64 = 0;
      return true;
    }
    f8 = ys[sy ^ 1u] * ny;
    f5 = kef::Fmadds(zs[sz ^ 1u], nz, f8);
    f4 = kef::Fmadds(nx, xs[sx ^ 1u], f5);
    if (!(f4 + d >= 0.0f)) crosses = true;
  }
  ctx.r3.u64 = crosses ? 1 : 2;
  return true;
}

}

}
