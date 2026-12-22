#include <arm_neon.h>
#include <stdint.h>

extern "C" uint32_t mix(uint32_t value);

thread_local uint32_t t_calls = 0;

template <typename T, int N>
struct Table {
  T values[N];
  constexpr Table() : values{} {
    for (int i = 0; i < N; ++i) values[i] = T(i * i + 1);
  }
};
constinit const Table<uint32_t, 64> kTable;

extern "C" uint32_t entry(const uint8_t* bytes, uint32_t count) {
  uint8x16_t sum = vdupq_n_u8(0);
  uint32_t total = 0;
  for (uint32_t i = 0; i + 16 <= count; i += 16) sum = veorq_u8(sum, vrev32q_u8(vld1q_u8(bytes + i)));
  for (uint32_t i = 0; i < count; ++i) total += mix(kTable.values[bytes[i] & 63]);
  ++t_calls;
  return total + vaddvq_u8(sum) + t_calls;
}
