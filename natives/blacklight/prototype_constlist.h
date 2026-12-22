#pragma once
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace prototype::constlist {
bool NativeOn();
bool PreciseOn();

template <class S>
[[gnu::always_inline]] inline uint64_t Broad() {
  if constexpr (std::is_same_v<S, ::banjo::hot::Fast>) {
    static const bool precise = NativeOn() && PreciseOn();
    return precise ? 0ull : ~0ull;
  } else {
    return ~0ull;
  }
}

template <uint32_t kBoolWord, class Raw, class Card>
[[gnu::always_inline]] inline void Run(uint32_t dev, uint32_t cursor_at, uint32_t src, uint32_t dst, bool precise,
                                       Raw&& raw, Card&& card) {
  const auto L32 = [&](uint32_t a) {
    uint32_t v;
    std::memcpy(&v, raw(a), 4);
    return __builtin_bswap32(v);
  };
  const auto S32 = [&](uint32_t a, uint32_t v) {
    v = __builtin_bswap32(v);
    std::memcpy(raw(a), &v, 4);
    card(a);
  };
  uint64_t marks = 0;
  bool wide = false;
  const auto Put = [&](uint32_t d, const uint8_t* v) {
    void* const at = raw(d);
    if (precise) {
      const uint32_t off = d - dst;
      if (off >= 4096u)
        wide = true;
      else if (std::memcmp(at, v, 16) != 0)
        marks |= uint64_t(1) << (63 - (off >> 6));
    }
    std::memcpy(at, v, 16);
    card(d);
  };
  uint32_t cur = L32(cursor_at);
  const uint32_t bits = L32(src);
  uint32_t w = L32(cur);
  while (int32_t(w << 28) < 0x50000000) {
    const uint32_t s = src + ((w >> 15) & 0x1FFFCu);
    const uint32_t d = (dst + ((w >> 3) & 0x3FF0u)) & ~0xFu;
    uint8_t t[16];
    std::memcpy(t, raw(s), 16);
    cur += 4;
    w = L32(cur);
    Put(d, t);
  }
  while ((w & 0xFu) == 5) {
    const uint32_t s = src + ((w >> 15) & 0x1FFFCu);
    const uint32_t d = dst + ((w >> 3) & 0x3FF0u);
    const uint32_t k = w & 0x70u;
    if (k == 64 || k == 48) {
      const uint32_t rows = k == 64 ? 4 : 3;
      uint8_t t[64];
      for (uint32_t r = 0; r < rows; ++r)
        std::memcpy(t + 16 * r, raw((s + 16 * r) & ~0xFu), 16);
      for (uint32_t r = 0; r < rows; ++r)
        Put((d + 16 * r) & ~0xFu, t + 16 * r);
    }
    cur += 4;
    w = L32(cur);
  }
  while ((w & 0xFu) == 6) {
    const uint32_t sh = (w >> 17) & 0x3Fu;
    const uint32_t b = (sh & 0x20u) ? 0u : ((bits >> sh) & 1u);
    if (w & 0x8000u) {
      uint8_t t[16];
      std::memcpy(t, raw((0x820E63F0u + (b << 4)) & ~0xFu), 16);
      Put((dst + ((w >> 3) & 0xFF0u)) & ~0xFu, t);
    } else {
      const uint32_t i = (w >> 7) & 0x3FFu;
      const uint32_t a = dev + (((i >> 5) + kBoolWord) << 2);
      const uint32_t bit = i & 31u;
      S32(a, (L32(a) & ~(1u << bit)) | (b << bit));
      uint8_t* const f = static_cast<uint8_t*>(raw(dev + 32));
      *f |= 1u;
      card(dev + 32);
    }
    cur += 4;
    w = L32(cur);
  }
  S32(cursor_at, cur + 4);
  if (precise) {
    if (wide)
      marks |= kBoolWord == 2528u ? 0xFFFF000000000000ull : 0xFFFFFF0000000000ull;
    if (marks) {
      const uint32_t pa = dev + (kBoolWord == 2528u ? 0u : 8u);
      uint64_t m;
      std::memcpy(&m, raw(pa), 8);
      m = __builtin_bswap64(__builtin_bswap64(m) | marks);
      std::memcpy(raw(pa), &m, 8);
      card(pa);
    }
  }
}
}
