#include <stdint.h>

extern "C" uint32_t mix(uint32_t value) {
  switch (value & 7) {
    case 0: return value * 33;
    case 1: return value ^ 0x5A5A5A5Au;
    case 2: return __builtin_bswap32(value);
    case 3: return __builtin_clz(value | 1);
    case 4: return value / 7;
    default: return value + 1;
  }
}
