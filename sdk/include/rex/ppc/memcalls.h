#pragma once

#include <cstdint>

namespace rex::ppc {

template <uint32_t N>
[[gnu::always_inline]] inline bool PlainRange(uint32_t x) noexcept {
  static_assert(N >= 1 && N <= 256);
  return x <= 0x7F000000u - N || x - 0x80000000u <= 0x20000000u - N;
}

template <uint32_t N>
[[gnu::always_inline]] inline bool CopySmears(uint32_t dst, uint32_t src) noexcept {
  return uint32_t(dst - src - 1u) < N - 1u;
}

template <uint32_t N>
[[gnu::always_inline]] inline bool CoversSlot(uint32_t dst, uint32_t slot) noexcept {
  return uint64_t(uint32_t(slot + 7u - dst)) < uint64_t(N) + 7u;
}

template <uint32_t N>
[[gnu::always_inline]] inline void CopyConst(uint8_t* d, const uint8_t* s) noexcept {
  static_assert(N >= 1 && N <= 256);
  if constexpr (N > 64) {
    constexpr uint32_t k = (N + 15) / 16;
    uint8_t c[k][16];
    for (uint32_t i = 0; i + 1 < k; ++i) __builtin_memcpy(c[i], s + 16 * i, 16);
    __builtin_memcpy(c[k - 1], s + N - 16, 16);
    for (uint32_t i = 0; i + 1 < k; ++i) __builtin_memcpy(d + 16 * i, c[i], 16);
    __builtin_memcpy(d + N - 16, c[k - 1], 16);
  } else if constexpr (N > 32) {
    uint8_t a[16], b[16], c[16], e[16];
    __builtin_memcpy(a, s, 16);
    __builtin_memcpy(b, s + 16, 16);
    __builtin_memcpy(c, s + N - 32, 16);
    __builtin_memcpy(e, s + N - 16, 16);
    __builtin_memcpy(d, a, 16);
    __builtin_memcpy(d + 16, b, 16);
    __builtin_memcpy(d + N - 32, c, 16);
    __builtin_memcpy(d + N - 16, e, 16);
  } else if constexpr (N >= 16) {
    uint8_t a[16], e[16];
    __builtin_memcpy(a, s, 16);
    __builtin_memcpy(e, s + N - 16, 16);
    __builtin_memcpy(d, a, 16);
    __builtin_memcpy(d + N - 16, e, 16);
  } else if constexpr (N >= 8) {
    uint64_t a, e;
    __builtin_memcpy(&a, s, 8);
    __builtin_memcpy(&e, s + N - 8, 8);
    __builtin_memcpy(d, &a, 8);
    __builtin_memcpy(d + N - 8, &e, 8);
  } else if constexpr (N >= 4) {
    uint32_t a, e;
    __builtin_memcpy(&a, s, 4);
    __builtin_memcpy(&e, s + N - 4, 4);
    __builtin_memcpy(d, &a, 4);
    __builtin_memcpy(d + N - 4, &e, 4);
  } else if constexpr (N >= 2) {
    uint16_t a, e;
    __builtin_memcpy(&a, s, 2);
    __builtin_memcpy(&e, s + N - 2, 2);
    __builtin_memcpy(d, &a, 2);
    __builtin_memcpy(d + N - 2, &e, 2);
  } else {
    *d = *s;
  }
}

}
