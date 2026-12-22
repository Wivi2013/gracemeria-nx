#include "renut_engine/gpu/render/stream_cache_math.h"

#include <cstdio>
#include <utility>
#include <vector>

using renut::gpu::AppendUnseen;
using renut::gpu::AppendUnseenCapped;
using renut::gpu::KickFetchRange;
using renut::gpu::CoversHalf;
using renut::gpu::EvictTargetBytes;
using renut::gpu::KickRange;
using renut::gpu::KickRangeOffset;
using renut::gpu::OverlapCheckWanted;
using renut::gpu::RefusedRecently;

namespace {

int failures = 0;

void Check(bool ok, const char *what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++failures;
  }
}

}

int main() {
  const KickRange r[3] = {{0x1000, 0x2000, 0}, {0x5000, 0x1000, 0x2000}, {0x6000, 0x2000, 0x3000}};
  Check(KickRangeOffset(r, 3, 0x1000, 16) == 0, "first byte of the first range");
  Check(KickRangeOffset(r, 3, 0x1800, 0x100) == 0x800, "inside the first range");
  Check(KickRangeOffset(r, 3, 0x2FFF, 1) == 0x1FFF, "last byte of the first range");
  Check(KickRangeOffset(r, 3, 0x2000, 0x1000) == 0x1000, "span ending at the first range's end");
  Check(KickRangeOffset(r, 3, 0x2000, 0x1001) == SIZE_MAX, "span one byte past the first range");
  Check(KickRangeOffset(r, 3, 0x0FFF, 1) == SIZE_MAX, "before the first range");
  Check(KickRangeOffset(r, 3, 0x3000, 1) == SIZE_MAX, "in the gap after the first range");
  Check(KickRangeOffset(r, 3, 0x4FFF, 2) == SIZE_MAX, "across the gap into the second range");
  Check(KickRangeOffset(r, 3, 0x5800, 0x400) == 0x2800, "inside the second range");
  Check(KickRangeOffset(r, 3, 0x5800, 0x1000) == SIZE_MAX, "across two touching ranges (separate copies)");
  Check(KickRangeOffset(r, 3, 0x6000, 0x2000) == 0x3000, "the whole third range");
  Check(KickRangeOffset(r, 3, 0x8000, 1) == SIZE_MAX, "past the last range");
  Check(KickRangeOffset(r, 3, 0xFFFFFFFFu, 1) == SIZE_MAX, "the top address");
  Check(KickRangeOffset(nullptr, 0, 0x1000, 1) == SIZE_MAX, "no ranges");
  Check(KickRangeOffset(r, 0, 0x1000, 1) == SIZE_MAX, "an empty list");

  const uint64_t MB = uint64_t(1) << 20, cap = 256 * MB;
  Check(EvictTargetBytes(300 * MB, cap) == 224 * MB, "over the cap: an eighth under it");
  Check(EvictTargetBytes(240 * MB, cap) == 224 * MB, "between the target and the cap: the target");
  Check(EvictTargetBytes(224 * MB, cap) == 192 * MB, "at the target: an eighth of the cap below the cache");
  Check(EvictTargetBytes(100 * MB, cap) == 68 * MB, "well under: an eighth of the cap below the cache");
  Check(EvictTargetBytes(20 * MB, cap) == 0, "under an eighth of the cap: zero");
  Check(EvictTargetBytes(0, cap) == 0, "an empty cache: zero");
  Check(EvictTargetBytes(5, 0) == 0, "a zero cap: zero");

  Check(CoversHalf(100, 200, 100, 200), "the same range");
  Check(CoversHalf(100, 200, 150, 400), "exactly half (the top)");
  Check(CoversHalf(100, 200, 0, 150), "exactly half (the bottom)");
  Check(!CoversHalf(100, 200, 151, 400), "just under half");
  Check(CoversHalf(100, 200, 120, 180), "a middle part over half");
  Check(!CoversHalf(100, 200, 200, 300), "touching only, above");
  Check(!CoversHalf(100, 200, 0, 100), "touching only, below");
  Check(CoversHalf(100, 101, 100, 101), "a one-byte range covered");
  Check(!CoversHalf(100, 100, 0, 1000), "an empty range");
  Check(!CoversHalf(100, 200, 150, 150), "an empty live range");

  Check(!RefusedRecently(UINT64_MAX, 1000, 300), "memo: never refused");
  Check(RefusedRecently(1000, 1000, 300), "memo: refused this frame");
  Check(RefusedRecently(1000, 1299, 300), "memo: the window's last frame");
  Check(!RefusedRecently(1000, 1300, 300), "memo: the window over");
  Check(!RefusedRecently(1000, 999, 300), "memo: the frame count went back");
  Check(!RefusedRecently(1000, 1000, 0), "memo: no window");

  Check(renut::gpu::WrittenBackoffFrames(0, 4, 8, 128) == 0 && renut::gpu::WrittenBackoffFrames(3, 4, 8, 128) == 0,
        "backoff: none under the streak");
  Check(renut::gpu::WrittenBackoffFrames(4, 4, 8, 128) == 8, "backoff: the first wait at the streak");
  Check(renut::gpu::WrittenBackoffFrames(5, 4, 8, 128) == 16 && renut::gpu::WrittenBackoffFrames(8, 4, 8, 128) == 128,
        "backoff: doubling to the cap");
  Check(renut::gpu::WrittenBackoffFrames(9, 4, 8, 128) == 128 &&
            renut::gpu::WrittenBackoffFrames(0xFFFFFFFFu, 4, 8, 128) == 128,
        "backoff: the cap holds (no overflow, a bounded loop)");
  Check(renut::gpu::WrittenBackoffFrames(10, 4, 0, 128) == 0 && renut::gpu::WrittenBackoffFrames(10, 4, 8, 0) == 0,
        "backoff: off with no first wait or no cap");
  Check(renut::gpu::WrittenBackoffFrames(4, 4, 200, 128) == 128, "backoff: a first wait over the cap is the cap");
  Check(RefusedRecently(1000, 1127, renut::gpu::WrittenBackoffFrames(8, 4, 8, 128)) &&
            !RefusedRecently(1000, 1128, renut::gpu::WrittenBackoffFrames(8, 4, 8, 128)),
        "backoff: the wait as RefusedRecently's window");

  const uint64_t KB = 1024, min = 1 * MB, pct = 75;
  const int64_t two_min = 3600;
  Check(OverlapCheckWanted(3400 * KB, min, 10 * MB, cap, pct, 5000, 0, two_min), "size: a 3.4 MB pool always");
  Check(OverlapCheckWanted(1 * MB, min, 10 * MB, cap, pct, 5000, 0, two_min), "size: exactly the minimum");
  Check(!OverlapCheckWanted(512 * KB, min, 247 * MB, cap, pct, 5000, 0, two_min), "Ocean View at 247 MB: not checked");
  Check(!OverlapCheckWanted(512 * KB, min, 207 * MB, cap, pct, 5000, 0, two_min), "Ocean View at 207 MB: not checked");
  Check(OverlapCheckWanted(512 * KB, min, 207 * MB, cap, pct, 5000, 0, -1), "-1: port 515's rule at all times");
  Check(OverlapCheckWanted(512 * KB, min, cap - 100 * KB, cap, pct, 5000, 0, two_min), "past the cap: checked");
  Check(!OverlapCheckWanted(512 * KB, min, cap - 512 * KB, cap, pct, 5000, 0, two_min), "exactly to the cap: not");
  Check(OverlapCheckWanted(600 * KB, min, 200 * MB, cap, pct, 5000, 4900, two_min), "evicting, 78 %: checked");
  Check(OverlapCheckWanted(600 * KB, min, 192 * MB, cap, pct, 5000, 4900, two_min), "evicting, exactly 75 %: checked");
  Check(!OverlapCheckWanted(600 * KB, min, 191 * MB, cap, pct, 5000, 4900, two_min), "evicting, under 75 %: not");
  Check(OverlapCheckWanted(600 * KB, min, 200 * MB, cap, pct, 4900 + 3599, 4900, two_min), "the pressure's last frame");
  Check(!OverlapCheckWanted(600 * KB, min, 200 * MB, cap, pct, 4900 + 3600, 4900, two_min), "the pressure lapsed");
  Check(!OverlapCheckWanted(600 * KB, min, 200 * MB, cap, pct, 5000, 4900, 0), "0: never the share rule");
  Check(!OverlapCheckWanted(600 * KB, min, 200 * MB, cap, pct, 4000, 4900, two_min), "a frame count gone back: not");
  Check(OverlapCheckWanted(600 * KB, min, 200 * MB, cap, 0, 5000, 4900, two_min), "0 %: any fill while evicting");
  Check(!OverlapCheckWanted(600 * KB, min, 250 * MB, cap, 100, 5000, 4900, two_min), "100 %: the cap only");

  {
    std::vector<std::pair<uint32_t, uint32_t>> list;
    const std::pair<uint32_t, uint32_t> a{0x1000, 64}, b{0x2000, 64}, c{0x3000, 64}, a_other{0x1000, 128};
    const std::pair<uint32_t, uint32_t> first[3] = {a, b, a};
    AppendUnseen(list, first, 3, 8);
    Check(list.size() == 2 && list[0] == a && list[1] == b, "notes: a repeat in the same call left out");
    const std::pair<uint32_t, uint32_t> second[3] = {b, c, a_other};
    AppendUnseen(list, second, 3, 8);
    Check(list.size() == 4 && list[2] == c && list[3] == a_other, "notes: a seen one out, new ones and a size change in");
    for (uint32_t i = 0; i < 8; ++i) {
      const std::pair<uint32_t, uint32_t> filler{0x10000 + i * 0x100, 16};
      AppendUnseen(list, &filler, 1, 8);
    }
    AppendUnseen(list, &a, 1, 8);
    Check(list.size() == 13 && list.back() == a, "notes: one older than the last eight noted again");
    AppendUnseen(list, &a, 1, 8);
    Check(list.size() == 13, "notes: and not twice");
    AppendUnseen(list, static_cast<const std::pair<uint32_t, uint32_t> *>(nullptr), 4, 8);
    Check(list.size() == 13, "notes: no entries");
    std::vector<std::pair<uint32_t, uint32_t>> empty;
    AppendUnseen(empty, &a, 1, 8);
    Check(empty.size() == 1, "notes: an empty list takes the first");
  }

  {
    using R = std::pair<uint32_t, uint32_t>;
    R out{7, 7};
    Check(KickFetchRange(64, 78, 0x00100003u, 0x00000402u, 256, out) && out == R{0x00100000u - 256, 0x400u + 256},
          "64, type 3: the buffer with its lead (w1's endian bits dropped)");
    out = {7, 7};
    Check(!KickFetchRange(64, 78, 0x00100002u, 0x00000400u, 256, out) && out == R{7, 7},
          "64, type 2 (a texture's words): none, out untouched");
    Check(!KickFetchRange(77, 78, 0x00100000u, 0x00000400u, 256, out), "77, type 0: none");
    Check(KickFetchRange(78, 78, 0x00100000u, 0x00000400u, 256, out) && out == R{0x00100000u - 256, 0x400u + 256},
          "78 (a stream's): any type");
    Check(KickFetchRange(95, 78, 0x00100002u, 0x00000400u, 256, out), "95, type 2: still a stream's");
    Check(!KickFetchRange(80, 78, 0x00000003u, 0x00000400u, 256, out), "no address: none");
    Check(!KickFetchRange(80, 78, 0x00100003u, 0x00000003u, 256, out), "no size (endian bits only): none");
    Check(!KickFetchRange(80, 78, 0x20000003u, 0x00000400u, 256, out), "at 512 MB: none");
    Check(KickFetchRange(80, 78, 0x1FFFFF03u, 0x00000400u, 256, out) && out == R{0x1FFFFF00u - 256, 0x400u + 256},
          "just under 512 MB: in");
    Check(KickFetchRange(80, 78, 0x00000103u, 0x00000400u, 256, out) && out == R{0x100u - 256, 0x400u + 256},
          "at 256: the lead from 0");
    Check(KickFetchRange(80, 78, 0x000000F3u, 0x00000400u, 256, out) && out == R{0xF0u, 0x400u}, "below 256: no lead");
    Check(KickFetchRange(80, 78, 0x00100003u, 0xFFFFFFFFu, 256, out) && out == R{0x00100000u - 256, 0x3FFFFFCu + 256},
          "the largest size: 24 bits of words");
    Check(KickFetchRange(80, 78, 0x00100003u, 0x00000400u, 0, out) && out == R{0x00100000u, 0x400u}, "no lead asked");
  }

  {
    using R = std::pair<uint32_t, uint32_t>;
    std::vector<R> list;
    const R a{0x1000, 64}, b{0x2000, 64}, c{0x3000, 64};
    const R two[2] = {a, b};
    Check(AppendUnseenCapped(list, two, 2, 32, 3) && list.size() == 2, "under the cap: all in");
    Check(AppendUnseenCapped(list, two, 2, 32, 3) && list.size() == 2, "repeats under the cap: nothing, nothing lost");
    const R more[2] = {c, R{0x4000, 64}};
    Check(!AppendUnseenCapped(list, more, 2, 32, 3) && list.size() == 3 && list[2] == c, "past the cap: cut at it");
    Check(!AppendUnseenCapped(list, &a, 1, 32, 3) && list.size() == 3, "at the cap: nothing more");
    Check(AppendUnseenCapped(list, static_cast<const R *>(nullptr), 4, 32, 3) && list.size() == 3,
          "at the cap, no entries: nothing left out");
    std::vector<R> big;
    for (uint32_t i = 0; i < 100; ++i) {
      const R r{0x10000 + i * 0x100, 16};
      AppendUnseenCapped(big, &r, 1, 32, 64);
    }
    Check(big.size() == 64 && big.back() == R{0x10000 + 63 * 0x100, 16}, "a long recording: the first 64 kept");
  }

  {
    namespace rg = renut::gpu;
    Check(rg::kVolatileChanges == 8 && rg::kVolatileProbe == 16, "the rule's numbers: 8 changes in a row, every 16th");
    Check(!rg::VolatileStreamSkip(false, 200, 5), "key off: never skipped");
    bool below = true;
    for (uint32_t c = 0; c < 8; ++c)
      below = below && !rg::VolatileStreamSkip(true, c, 5);
    Check(below, "under 8 changes in a row: hashed");
    Check(rg::VolatileStreamSkip(true, 8, 1) && rg::VolatileStreamSkip(true, 9, 15), "8 or more in a row: skipped");
    Check(!rg::VolatileStreamSkip(true, 8, 0) && !rg::VolatileStreamSkip(true, 20, 16) &&
              !rg::VolatileStreamSkip(true, 20, 32),
          "8 or more: the 16th conversion (0, 16, 32...) is hashed, the probe");
    Check(rg::VolatileStreamSkip(true, 255, 17) && rg::VolatileStreamSkip(true, 8, 0xFFFFFFFFu),
          "a counter far on stays skipped between probes");
    {
      uint32_t changes = 0, seen = 0, hashed = 0;
      for (int i = 0; i < 65; ++i) {
        const uint32_t n = seen++;
        if (rg::VolatileStreamSkip(true, changes, n))
          continue;
        ++hashed;
        changes = rg::VolatileChangesAfter(changes, false);
      }
      Check(hashed == 8 + 4, "65 changing conversions: 8 hashed, then 4 probes (12, not 65)");
      Check(changes >= rg::kVolatileChanges, "still volatile after the probes found changed bytes");
      uint32_t skipped = 0;
      for (;;) {
        const uint32_t n = seen++;
        if (rg::VolatileStreamSkip(true, changes, n)) {
          ++skipped;
          continue;
        }
        changes = rg::VolatileChangesAfter(changes, true);
        break;
      }
      Check(changes == 0 && skipped == 15, "a probe that finds the bytes held clears the run (15 skipped before it)");
      Check(!rg::VolatileStreamSkip(true, changes, seen), "then it is hashed at every conversion again");
    }
    Check(rg::VolatileChangesAfter(0, false) == 1 && rg::VolatileChangesAfter(7, false) == 8, "a change adds one");
    Check(rg::VolatileChangesAfter(255, false) == 255 && rg::VolatileChangesAfter(254, false) == 255,
          "saturates at 255: no wrap back under 8");
    Check(rg::VolatileChangesAfter(200, true) == 0 && rg::VolatileChangesAfter(0, true) == 0, "held: the run is 0");

    Check(rg::HandOverSizeEnough(1, 1, 0) && rg::HandOverSizeEnough(1, 1, -5), "min 0 or below: any size (as before)");
    Check(!rg::HandOverSizeEnough(1, 1, 4096) && !rg::HandOverSizeEnough(64, 63, 4096), "under 4096 texels: copied");
    Check(rg::HandOverSizeEnough(64, 64, 4096) && rg::HandOverSizeEnough(1280, 720, 4096), "4096 and more: handed over");
    Check(rg::HandOverSizeEnough(4096, 1, 4096) && !rg::HandOverSizeEnough(0, 4096, 4096), "the product counts, 0 wide: no");
    Check(rg::HandOverSizeEnough(0xFFFFFFFFu, 0xFFFFFFFFu, 0x7FFFFFFFFFFFFFFFll) == true,
          "no overflow: a 64-bit product against a 64-bit floor");
  }

  if (failures)
    return 1;
  std::printf("stream_cache_math: all pass\n");
  return 0;
}
