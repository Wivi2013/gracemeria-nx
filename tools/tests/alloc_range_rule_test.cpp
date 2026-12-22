#include "rex/system/alloc_range_rule.h"

#include <cstdio>

using rex::memory::AllocRangePagesOf;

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
  const uint32_t base = 0xA0000000u, size = 0x20000000u, shift = 16, pages = size >> shift;

  auto e = AllocRangePagesOf(base, size, shift, pages, base, base + size - 1, 0x10000, true);
  auto o = AllocRangePagesOf(base, size, shift, pages, base, base + size - 1, 0x10000, false);
  Check(e.ok && o.ok && e.low_page == 0 && e.high_page == pages - 1 && o.high_page == pages - 1,
        "the whole heap: pages 0..8191 in both forms");

  e = AllocRangePagesOf(base, size, shift, pages, base, base + 0x0FFFFFFFu, 0x10000, true);
  o = AllocRangePagesOf(base, size, shift, pages, base, base + 0x0FFFFFFFu, 0x10000, false);
  Check(e.ok && e.high_page == 0x0FFF, "exact: the last page of a 256 MB limit is 0x0FFF");
  Check(o.ok && o.high_page == 0x1000, "old form: one page past the limit (0x1000)");

  e = AllocRangePagesOf(base, size, shift, pages, base, base + 0x18000u, 0x10000, true);
  o = AllocRangePagesOf(base, size, shift, pages, base, base + 0x18000u, 0x10000, false);
  Check(e.ok && e.high_page == 0, "exact: a limit inside page 1 ends at page 0");
  Check(o.ok && o.high_page == 2, "old form: rounded up to page 2");

  e = AllocRangePagesOf(base, size, shift, pages, base + 1, base + 0x3FFFFFu, 0x100000, true);
  Check(e.ok && e.low_page == 0x10 && e.high_page == 0x3F, "1 MB alignment: low rounded up, high not");

  e = AllocRangePagesOf(base, size, shift, pages, base, base + 0x7FFFu, 0x10000, true);
  Check(!e.ok, "exact: a range ending inside the first page is refused");

  e = AllocRangePagesOf(base, size, shift, pages, 0x10000000u, 0x1FFFFFFFu, 0x10000, true);
  Check(!e.ok && e.why && e.why[0] == 'r', "a range below the heap is refused");

  const uint32_t top_base = 0xE0000000u, top_size = 0x20000000u;
  e = AllocRangePagesOf(top_base, top_size, 12, top_size >> 12, top_base, 0xFFFFFFFFu, 0x10000, true);
  o = AllocRangePagesOf(top_base, top_size, 12, top_size >> 12, top_base, 0xFFFFFFFFu, 0x10000, false);
  Check(e.ok && e.high_page == (top_size >> 12) - 1, "exact: 0xFFFFFFFF ends at the heap's last page");
  Check(!o.ok, "old form: 0xFFFFFFFF wrapped to 0 and failed (as before)");

  e = AllocRangePagesOf(base, size, shift, 100, base, base + size - 1, 0x10000, true);
  Check(e.ok && e.high_page == 99, "clamped to the page table");
  e = AllocRangePagesOf(base, size, shift, 0, base, base + size - 1, 0x10000, true);
  Check(!e.ok, "an empty page table is refused");

  std::printf("alloc_range_rule_test: %s\n", failures ? "FAILED" : "all pass");
  return failures ? 1 : 0;
}
