#include "rex/system/physical_widen_rule.h"

#include <cstdint>
#include <cstdio>

using rex::system::PhysicalWidenWindow;
using rex::system::PhysicalWidenWindows;

namespace {

int failures = 0;

void Check(bool ok, const char *what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++failures;
  }
}

constexpr uint32_t kBase = 0xA0000000u;
constexpr uint32_t kSize = 0x20000000u;
constexpr uint32_t kLast = kBase + (kSize - 1);

}

int main() {
  PhysicalWidenWindow w[2];

  Check(PhysicalWidenWindows(false, kBase, kSize, kBase + 0x100000, kBase + 0x200000, 0x1000, w) == 0, "off: none");
  Check(PhysicalWidenWindows(true, kBase, kSize, kBase + 0x100000, kBase + 0x200000, 0, w) == 0, "size 0: none");
  Check(PhysicalWidenWindows(true, kBase, kSize, kBase + 0x100000, kBase + 0x200000, kSize + 1, w) == 0,
        "size over the heap: none");
  Check(PhysicalWidenWindows(true, kBase, 0, kBase, kBase, 0x1000, w) == 0, "empty heap: none");
  Check(PhysicalWidenWindows(true, kBase, kSize, kBase + 0x300000, kBase + 0x200000, 0x1000, w) == 0,
        "inverted window: none");
  Check(PhysicalWidenWindows(true, kBase, kSize, kBase - 0x1000, kBase + 0x200000, 0x1000, w) == 0,
        "window below the heap: none");
  Check(PhysicalWidenWindows(true, kBase, kSize, kBase + 0x1000, kLast + 1, 0x1000, w) == 0, "window past the heap: none");
  Check(PhysicalWidenWindows(true, 0xFFFFF000u, 0x2000, 0xFFFFF000u, 0xFFFFF800u, 0x1000, w) == 0,
        "a heap past 4 GB: none");
  Check(PhysicalWidenWindows(true, kBase, kSize, kBase + 0x100000, kBase + 0x200000, 0x1000, nullptr) == 0,
        "null out: none");

  {
    const int n = PhysicalWidenWindows(true, kBase, kSize, kBase + 0x100000, kBase + 0x200000, 0x1000, w);
    Check(n == 2, "a mid window: two retries");
    Check(w[0].low == kBase && w[0].high == kBase + 0x200000, "first: below, the caller's max kept");
    Check(w[1].low == kBase && w[1].high == kLast, "second: the whole heap");
  }
  {
    const int n = PhysicalWidenWindows(true, kBase, kSize, kBase, kBase + 0x200000, 0x1000, w);
    Check(n == 1 && w[0].low == kBase && w[0].high == kLast, "a window from the heap's start: only the whole heap");
  }
  {
    const int n = PhysicalWidenWindows(true, kBase, kSize, kBase + 0x100000, kLast, 0x1000, w);
    Check(n == 2 && w[0].high == kLast && w[1].high == kLast, "a window to the heap's end: below, then whole (as WWE)");
  }
  Check(PhysicalWidenWindows(true, kBase, kSize, kBase, kLast, 0x1000, w) == 0, "the whole heap asked: nothing to widen");
  {
    const int n = PhysicalWidenWindows(true, kBase, kSize, kBase + 0x1000, kBase + 0x1FFF, 0x10000, w);
    Check(n == 1 && w[0].low == kBase && w[0].high == kLast, "a below too small for the size is skipped");
  }
  {
    const int n = PhysicalWidenWindows(true, kBase, kSize, kBase + 0x100000, kBase + 0x200000, kSize, w);
    Check(n == 1 && w[0].high == kLast, "a whole-heap size: only the whole heap (the allocator decides)");
  }

  std::printf(failures ? "%d failure(s)\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
