#pragma once

#include <cstdint>

namespace rex::ppc {

[[gnu::always_inline]] inline void GuestBytes(const uint8_t* u8, uint8_t* b) noexcept {
  uint8_t in[16];
  __builtin_memcpy(in, u8, 16);
  for (int j = 0; j < 16; ++j) b[j] = in[15 - j];
}

[[gnu::always_inline]] inline void StoreBytes(uint8_t* d, const uint8_t* s, uint32_t n) noexcept {
  if (n == 16) {
    __builtin_memcpy(d, s, 16);
    return;
  }
  if (n & 8) {
    __builtin_memcpy(d, s, 8);
    d += 8;
    s += 8;
  }
  if (n & 4) {
    __builtin_memcpy(d, s, 4);
    d += 4;
    s += 4;
  }
  if (n & 2) {
    __builtin_memcpy(d, s, 2);
    d += 2;
    s += 2;
  }
  if (n & 1) *d = *s;
}

[[gnu::always_inline]] inline void StoreVectorLeft(uint8_t* host, uint32_t ea, const uint8_t* u8) noexcept {
  uint8_t b[16];
  GuestBytes(u8, b);
  StoreBytes(host, b, 16 - (ea & 15));
}

[[gnu::always_inline]] inline void StoreVectorRight(uint8_t* block, uint32_t ea, const uint8_t* u8) noexcept {
  const uint32_t k = ea & 15;
  if (!k) return;
  uint8_t b[16];
  GuestBytes(u8, b);
  StoreBytes(block, b + 16 - k, k);
}

}
