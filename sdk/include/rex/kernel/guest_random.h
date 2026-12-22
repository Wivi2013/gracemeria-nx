#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace rex::kernel {

struct GuestRandomState {
  uint64_t s[4] = {0, 0, 0, 0};
};

inline uint64_t GuestRandomSplitMix(uint64_t &x) {
  uint64_t z = (x += 0x9E3779B97F4A7C15ull);
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return z ^ (z >> 31);
}

inline void GuestRandomSeed(GuestRandomState &g, uint64_t seed) {
  uint64_t x = seed;
  for (uint64_t &v : g.s)
    v = GuestRandomSplitMix(x);
  if (!(g.s[0] | g.s[1] | g.s[2] | g.s[3]))
    g.s[0] = 1;
}

inline uint64_t GuestRandomNext(GuestRandomState &g) {
  auto rotl = [](uint64_t v, int k) { return (v << k) | (v >> (64 - k)); };
  const uint64_t result = rotl(g.s[1] * 5, 7) * 9;
  const uint64_t t = g.s[1] << 17;
  g.s[2] ^= g.s[0];
  g.s[3] ^= g.s[1];
  g.s[1] ^= g.s[2];
  g.s[0] ^= g.s[3];
  g.s[2] ^= t;
  g.s[3] = rotl(g.s[3], 45);
  return result;
}

inline void GuestRandomFill(GuestRandomState &g, uint8_t *out, size_t n) {
  if (!out)
    return;
  while (n >= 8) {
    const uint64_t v = GuestRandomNext(g);
    std::memcpy(out, &v, 8);
    out += 8;
    n -= 8;
  }
  if (n) {
    const uint64_t v = GuestRandomNext(g);
    std::memcpy(out, &v, n);
  }
}

bool GuestRandomOn();
void FillGuestRandom(void *out, size_t n);

}
