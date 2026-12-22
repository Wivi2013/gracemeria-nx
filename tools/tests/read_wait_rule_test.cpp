#include "renut_engine/gpu/render/read_wait_rule.h"

#include <cstdio>

using renut::gpu::ReadWaitWanted;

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
  Check(ReadWaitWanted(true, 4096, 10000, 9500), "an export 0.5 s ago: wait");
  Check(ReadWaitWanted(true, 4096, 10000, 8000), "exactly at the window: wait");
  Check(!ReadWaitWanted(true, 4096, 10000, 7999), "past the window: no wait");
  Check(!ReadWaitWanted(true, 4096, 10000, -1000000), "never an export (the start value): no wait");
  Check(!ReadWaitWanted(false, 4096, 10000, 9500), "key off: no wait");
  Check(!ReadWaitWanted(true, 0, 10000, 9500), "nothing read: no wait");
  Check(!ReadWaitWanted(true, 4096, 9000, 9500), "the clock behind the export: no wait");
  Check(!ReadWaitWanted(true, 4096, 10000, 9500, 0), "a zero window: no wait");
  if (failures) {
    std::printf("read_wait_rule: %d failed\n", failures);
    return 1;
  }
  std::printf("read_wait_rule: all pass\n");
  return 0;
}
