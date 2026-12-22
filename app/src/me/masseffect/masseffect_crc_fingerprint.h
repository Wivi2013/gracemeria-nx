#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(__ARM_FEATURE_CRC32) && (defined(__aarch64__) || defined(_M_ARM64))
#include <arm_acle.h>
#define MASSEFFECT_CRC_FINGERPRINT 1
#else
#define MASSEFFECT_CRC_FINGERPRINT 0
#endif

namespace masseffect::native::crc_fingerprint {

constexpr bool kAvailable = MASSEFFECT_CRC_FINGERPRINT != 0;

#if MASSEFFECT_CRC_FINGERPRINT

inline uint64_t Blend(uint64_t v0, uint64_t v1, uint64_t bytes) {
  uint64_t h = v0 * 0x9E3779B97F4A7C15ull;
  h ^= h >> 32;
  h += v1 * 0xC2B2AE3D27D4EB4Full;
  h ^= h >> 29;
  h *= 0x165667B19E3779F9ull;
  h ^= h >> 32;
  h ^= bytes * 0xFF51AFD7ED558CCDull;
  h ^= h >> 31;
  return h;
}

inline uint64_t Fingerprint64(const uint8_t* data, size_t bytes, uint64_t seed) {
  uint32_t c0 = uint32_t(seed), i0 = uint32_t(seed >> 32);
  uint32_t c1 = ~uint32_t(seed), i1 = ~uint32_t(seed >> 32);
  const uint8_t* p = data;
  size_t n = bytes;
  while (n >= 16) {
    uint64_t a, b;
    std::memcpy(&a, p, 8);
    std::memcpy(&b, p + 8, 8);
    c0 = __crc32cd(c0, a);
    i0 = __crc32d(i0, a);
    c1 = __crc32cd(c1, b);
    i1 = __crc32d(i1, b);
    p += 16;
    n -= 16;
  }
  if (n >= 8) {
    uint64_t a;
    std::memcpy(&a, p, 8);
    c0 = __crc32cd(c0, a);
    i0 = __crc32d(i0, a);
    p += 8;
    n -= 8;
  }
  if (n >= 4) {
    uint32_t a;
    std::memcpy(&a, p, 4);
    c1 = __crc32cw(c1, a);
    i1 = __crc32w(i1, a);
    p += 4;
    n -= 4;
  }
  while (n) {
    c1 = __crc32cb(c1, *p);
    i1 = __crc32b(i1, *p);
    ++p;
    --n;
  }
  return Blend(uint64_t(c0) | (uint64_t(i0) << 32), uint64_t(c1) | (uint64_t(i1) << 32), uint64_t(bytes));
}

#endif

}
