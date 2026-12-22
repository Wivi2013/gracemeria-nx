#include <rex/audio/xma/context.h>

#include <cstdio>
#include <cstring>
#include <random>
#include <thread>

using rex::audio::XMA_CONTEXT_DATA;

int main() {
  int failures = 0;
  std::mt19937 rng(463);
  alignas(64) uint32_t zero[16] = {};
  rex::audio::SetContextLoopFields(zero, 0x3FFFFFF, 0x3FFFFFF, 0xFF, 0x3, 0x7);
  uint32_t loop_bits[16];
  for (int i = 0; i < 16; ++i)
    loop_bits[i] = rex::byte_swap(zero[i]);
  int count = 0;
  for (uint32_t b : loop_bits)
    count += std::popcount(b);
  if (count != 26 + 26 + 8 + 2 + 3) {
    std::printf("FAIL: the loop fields cover %d bits, not 65\n", count);
    ++failures;
  }
  for (int round = 0; round < 20000; ++round) {
    alignas(64) uint32_t ctx[16], before[16];
    for (uint32_t &w : ctx)
      w = rng();
    std::memcpy(before, ctx, sizeof(ctx));
    const uint32_t start = rng() & 0x3FFFFFF, end = rng() & 0x3FFFFFF, n = rng() & 0xFF, se = rng() & 3, sk = rng() & 7;
    rex::audio::SetContextLoopFields(ctx, start, end, n, se, sk);
    const XMA_CONTEXT_DATA d(ctx);
    if (d.loop_start != start || d.loop_end != end || d.loop_count != n || d.loop_subframe_end != se ||
        d.loop_subframe_skip != sk) {
      if (failures++ < 5)
        std::printf("FAIL round %d: loop fields %X %X %u %u %u, wanted %X %X %u %u %u\n", round, d.loop_start,
                    d.loop_end, d.loop_count, d.loop_subframe_end, d.loop_subframe_skip, start, end, n, se, sk);
    }
    for (int i = 0; i < 16; ++i) {
      const uint32_t changed = rex::byte_swap(ctx[i]) ^ rex::byte_swap(before[i]);
      if (changed & ~loop_bits[i]) {
        if (failures++ < 5)
          std::printf("FAIL round %d: word %d changed outside the loop fields (%08X)\n", round, i, changed & ~loop_bits[i]);
      }
    }
  }
  {
    alignas(64) uint32_t ctx[16] = {};
    int word = -1;
    uint32_t free_bit = 0;
    for (int i = 0; i < 16 && word < 0; ++i) {
      if (loop_bits[i] && ~loop_bits[i]) {
        word = i;
        free_bit = ~loop_bits[i] & (0u - ~loop_bits[i]);
      }
    }
    constexpr int kFlips = 200000;
    std::thread flipper([&] {
      std::atomic_ref<uint32_t> w(ctx[word]);
      for (int k = 0; k < kFlips; ++k)
        w.fetch_xor(rex::byte_swap(free_bit), std::memory_order_acq_rel);
    });
    for (int k = 0; k < kFlips; ++k)
      rex::audio::SetContextLoopFields(ctx, k & 0x3FFFFFF, (k * 7) & 0x3FFFFFF, k & 0xFF, k & 3, k & 7);
    flipper.join();
    const bool bit_set = (rex::byte_swap(ctx[word]) & free_bit) != 0;
    if (bit_set) {
      std::printf("FAIL: a flip of word %d's bit %08X made during the loop updates was lost\n", word, free_bit);
      ++failures;
    }
  }
  std::printf("xma_loop_data_test: %s (%d failures)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
