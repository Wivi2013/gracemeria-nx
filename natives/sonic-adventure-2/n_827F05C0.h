#pragma once

#include "../sa2_hot_common.h"

namespace sa2::hot::n_827F05C0 {

namespace detail {
struct B16 {
  uint8_t b[16];
};
inline B16 L16(const uint8_t* p) {
  B16 v;
  std::memcpy(v.b, p, 16);
  return v;
}
inline void S16(uint8_t* p, const B16& v) { std::memcpy(p, v.b, 16); }

inline void CopySmall(uint8_t* d, const uint8_t* s, uint32_t n) {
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
}

inline bool Native(PPCContext& ctx, uint8_t* base) {
  const uint32_t dst = ctx.r3.u32, src = ctx.r4.u32, n = ctx.r5.u32;
  if (n == 0) return true;
  if (uint32_t(dst - src - 1u) < n - 1u) return false;
  uint8_t* d = Raw(base, dst);
  const uint8_t* s = Raw(base, src);
  if (n <= 64) {
    detail::CopySmall(d, s, n);
    Card(base, dst, n);
    return true;
  }
  if (uint64_t(dst) + n > 0x100000000ull || uint64_t(src) + n > 0x100000000ull) return false;
  if (uint32_t(src - dst) < n)
    std::memmove(d, s, n);
  else
    std::memcpy(d, s, n);
  Card(base, dst, n);
  return true;
}

inline void Writes(const PPCContext& ctx, const uint8_t*, sa2::hot::Writes& w) {
  w.Add(ctx.r3.u32, ctx.r5.u32);
}

}
