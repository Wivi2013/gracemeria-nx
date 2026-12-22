#include "rex/ui/input_block_rule.h"

#include <cstdio>

using rex::ui::GameInputBlockHolds;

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
  Check(!GameInputBlockHolds(false, true, 1000, 1000, 500), "not blocked");
  Check(!GameInputBlockHolds(false, false, 1000, 0, 0), "not blocked, no limit");
  Check(GameInputBlockHolds(true, true, 1000, 1000, 500), "drawn now");
  Check(GameInputBlockHolds(true, true, 1500, 1000, 500), "the limit's last millisecond");
  Check(!GameInputBlockHolds(true, true, 1501, 1000, 500), "one past the limit");
  Check(!GameInputBlockHolds(true, true, 61000, 1000, 500), "a minute without a draw");
  Check(GameInputBlockHolds(true, true, 61000, 1000, 0), "no limit (0): as before");
  Check(GameInputBlockHolds(true, true, 61000, 1000, -5), "a negative limit: as before");
  Check(GameInputBlockHolds(true, false, 61000, 1000, 500), "no menu reported a draw: as before");
  Check(GameInputBlockHolds(true, true, 900, 1000, 500), "the clock went back");
  if (failures)
    return 1;
  std::printf("input_block_rule: all pass\n");
  return 0;
}
