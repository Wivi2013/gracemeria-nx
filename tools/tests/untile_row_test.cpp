#include "renut_engine/gpu/render/untile_row.h"

#include <cstdio>
#include <cstring>
#include <vector>

using namespace renut::gpu;

namespace {

int failures = 0;

void Check(bool ok, const char *what) {
  if (!ok) {
    if (failures < 20)
      std::printf("FAIL: %s\n", what);
    ++failures;
  }
}

uint32_t RefTiledOffset2D(uint32_t x, uint32_t y, uint32_t pitch_blocks, uint32_t log2_block_bytes) {
  const uint32_t tiles_per_row = ((pitch_blocks + 31u) & ~31u) >> 5;
  const uint32_t shift = log2_block_bytes + 6;
  const uint32_t tile = (((x >> 5) + (y >> 5) * tiles_per_row) << shift) & 0x1FFFFFFFu;
  const uint32_t micro = (((x & 7) + ((y << 2) & 0x18)) << shift) >> 6;
  const uint32_t a = 2 * (tile + (micro & ~0xFu)) + (micro & 0xF) + (((y >> 3) & 1) << shift) + ((y & 1) << 4);
  const uint32_t b = ((2 * ((x >> 3) + ((y >> 2) & 2))) & 6) + ((y >> 4) & 1);
  return ((b & 1) << 11) + (((a >> 6) & 7) << 8) + ((b & ~1u) << 5) + ((a & ~0x1FFu) << 3) + (a & 0x3F);
}

void RefRow(const uint8_t *base, uint32_t pitch, uint32_t x0, uint32_t y, uint32_t bb, uint32_t log2, uint32_t endian,
            uint32_t count, uint8_t *out) {
  for (uint32_t x = 0; x < count; ++x)
    std::memcpy(out + size_t(x) * bb, base + RefTiledOffset2D(x0 + x, y, pitch, log2), bb);
  const uint32_t unit = (endian & 3) == 1 ? 2 : 4;
  for (size_t i = 0; i < size_t(count) * bb; i += unit)
    for (uint32_t k = 0; k < unit / 2; ++k) {
      const uint8_t t = out[i + k];
      out[i + k] = out[i + unit - 1 - k];
      out[i + unit - 1 - k] = t;
    }
}

}

int main() {
  const uint32_t pitches[] = {32, 64, 96, 128, 160, 256, 320, 512, 1024, 4096};
  const uint32_t logs[] = {2, 3, 4};

  uint64_t offsets = 0;
  for (uint32_t pitch : pitches)
    for (uint32_t log2 : logs)
      for (uint32_t y = 0; y < 256; ++y) {
        const TiledRow2D row(pitch, y, log2);
        for (uint32_t x = 0; x < pitch; ++x) {
          ++offsets;
          if (row.Offset(x) != RefTiledOffset2D(x, y, pitch, log2)) {
            char what[96];
            std::snprintf(what, sizeof(what), "offset pitch %u log2 %u x %u y %u", pitch, log2, x, y);
            Check(false, what);
          }
        }
      }

  uint64_t rows = 0;
  for (uint32_t pitch : {32u, 96u, 128u, 320u})
    for (uint32_t log2 : logs) {
      const uint32_t bb = 1u << log2;
      const uint32_t endian = bb == 4 ? 2 : 1;
      const uint32_t height = 72;
      size_t bytes = 0;
      for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < pitch; ++x)
          bytes = std::max<size_t>(bytes, RefTiledOffset2D(x, y, pitch, log2) + bb);
      std::vector<uint8_t> src(bytes);
      uint32_t seed = 0x9E3779B9u ^ pitch ^ (log2 << 20);
      for (uint8_t &b : src) {
        seed = seed * 1664525u + 1013904223u;
        b = uint8_t(seed >> 24);
      }
      const uint32_t step = 16 / bb;
      std::vector<uint8_t> want(size_t(pitch) * bb + 32), got(size_t(pitch) * bb + 32);
      for (uint32_t y = 0; y < height; y += 3)
        for (uint32_t x0 = 0; x0 < pitch; x0 += step)
          for (uint32_t count = 1; count <= 80 && x0 + count <= pitch; count += (count < 20 ? 1 : 7)) {
            ++rows;
            std::fill(want.begin(), want.end(), 0xEE);
            std::fill(got.begin(), got.end(), 0xEE);
            Check(UntileRowFits(bb, endian, x0), "rows tested fit");
            RefRow(src.data(), pitch, x0, y, bb, log2, endian, count, want.data());
            UntileSwapRow2D(src.data(), pitch, x0, y, bb, log2, endian, count, got.data());
            if (want != got) {
              char what[96];
              std::snprintf(what, sizeof(what), "row pitch %u bb %u y %u x0 %u count %u", pitch, bb, y, x0, count);
              Check(false, what);
            }
          }
    }

  Check(UntileRowFits(4, 2, 0) && UntileRowFits(4, 2, 4) && !UntileRowFits(4, 2, 2), "4-byte 8in32, group start");
  Check(!UntileRowFits(4, 1, 0) && !UntileRowFits(4, 0, 0) && !UntileRowFits(4, 3, 0), "4-byte other swaps not");
  Check(UntileRowFits(8, 1, 0) && UntileRowFits(8, 1, 2) && !UntileRowFits(8, 1, 1), "8-byte 8in16, group start");
  Check(!UntileRowFits(8, 2, 0), "8-byte 8in32 not");
  Check(UntileRowFits(16, 1, 0) && UntileRowFits(16, 1, 3) && !UntileRowFits(16, 2, 0), "16-byte 8in16");
  Check(!UntileRowFits(2, 1, 0) && !UntileRowFits(1, 0, 0), "1- and 2-byte blocks not");

  if (failures) {
    std::printf("untile_row: %d failed (%llu offsets, %llu rows)\n", failures, (unsigned long long)offsets,
                (unsigned long long)rows);
    return 1;
  }
  std::printf("untile_row: all pass (%llu offsets, %llu rows)\n", (unsigned long long)offsets, (unsigned long long)rows);
  return 0;
}
