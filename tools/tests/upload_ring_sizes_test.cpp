#include "renut_engine/gpu/render/upload_ring_sizes.h"

#include <cstdio>
#include <initializer_list>
#include <vector>

using renut::gpu::UploadChunkFallbacks;

namespace {

constexpr uint64_t MB = uint64_t(1) << 20;
int failures = 0;

void Expect(uint64_t size, uint64_t min_size, std::initializer_list<uint64_t> want) {
  uint64_t out[4] = {};
  const size_t n = UploadChunkFallbacks(size, min_size, out);
  const std::vector<uint64_t> got(out, out + n), expected(want);
  if (got != expected) {
    std::printf("FAIL: size %llu min %llu: got", (unsigned long long)size, (unsigned long long)min_size);
    for (uint64_t v : got)
      std::printf(" %llu", (unsigned long long)v);
    std::printf(", want");
    for (uint64_t v : expected)
      std::printf(" %llu", (unsigned long long)v);
    std::printf("\n");
    ++failures;
  }
  for (uint64_t v : got) {
    if (v == 0 || v >= size || v < min_size) {
      std::printf("FAIL: size %llu min %llu: %llu breaks a rule\n", (unsigned long long)size,
                  (unsigned long long)min_size, (unsigned long long)v);
      ++failures;
    }
  }
}

}

int main() {
  Expect(16 * MB, 64 * 1024 + 300, {8 * MB, 4 * MB, 1 * MB, 64 * 1024 + 300});
  Expect(16 * MB, 5 * MB + MB / 2, {8 * MB, 6 * MB, 5 * MB + MB / 2});
  Expect(16 * MB, 4 * MB, {8 * MB, 4 * MB});
  Expect(20 * MB, 20 * MB, {});
  Expect(16 * MB, 16 * MB, {});
  Expect(16 * MB, 0, {8 * MB, 4 * MB, 1 * MB});
  Expect(16 * MB, 9 * MB, {9 * MB});
  if (failures == 0)
    std::printf("upload_ring_sizes_test: all pass\n");
  return failures == 0 ? 0 : 1;
}
