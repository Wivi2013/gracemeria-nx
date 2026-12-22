#include "rex/input/switch/switch_pairing_plan.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

using namespace rex::input::nx;

namespace {

int failures = 0;

void Check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++failures;
  }
}

}

int main() {
  Check(DetectConsoleMode(true, true, true) == ConsoleMode::kDocked, "docked wins");
  Check(DetectConsoleMode(false, true, true) == ConsoleMode::kHandheld, "handheld pad attached");
  Check(DetectConsoleMode(false, false, true) == ConsoleMode::kTabletop, "no handheld pad: tabletop");
  Check(DetectConsoleMode(false, true, false) == ConsoleMode::kTabletop, "handheld pad of another style: tabletop");
  Check(std::strcmp(ConsoleModeName(ConsoleMode::kDocked), "docked") == 0, "name");

  for (ConsoleMode m : {ConsoleMode::kDocked, ConsoleMode::kTabletop}) {
    Check(AssignPlayerNumber(m, 0) == UINT32_MAX, "no handheld player off the handheld");
    for (size_t i = 1; i <= 4; ++i) Check(AssignPlayerNumber(m, i) == i - 1, "wireless No1..No4 are players 0..3");
    Check(AssignPlayerNumber(m, 5) == UINT32_MAX, "slot 5");
    Check(AssignPlayerNumber(m, SIZE_MAX) == UINT32_MAX, "slot past every range");
  }
  Check(AssignPlayerNumber(ConsoleMode::kHandheld, 0) == 0, "the handheld is player 0");
  for (size_t i = 1; i <= 3; ++i) Check(AssignPlayerNumber(ConsoleMode::kHandheld, i) == i, "No1..No3 are players 1..3");
  Check(AssignPlayerNumber(ConsoleMode::kHandheld, 4) == UINT32_MAX, "No4 has no number beside the handheld");
  Check(AssignPlayerNumber(ConsoleMode::kHandheld, 5) == UINT32_MAX, "slot 5 in handheld mode");

  PairingPlan p = PlanControllerSupport(ConsoleMode::kHandheld, 4, 1);
  Check(p.single_mode && p.min_players == 1 && p.max_players == 1, "alone in handheld mode: single mode");
  p = PlanControllerSupport(ConsoleMode::kHandheld, 4, 0);
  Check(p.single_mode && p.min_players == 1 && p.max_players == 1, "no humans known: single mode");
  p = PlanControllerSupport(ConsoleMode::kHandheld, 4, 2);
  Check(!p.single_mode && p.min_players == 0 && p.max_players == 3, "handheld with company: min 0, max 3");
  p = PlanControllerSupport(ConsoleMode::kHandheld, 2, 2);
  Check(!p.single_mode && p.min_players == 0 && p.max_players == 1, "a two player game: max 1 wireless");
  p = PlanControllerSupport(ConsoleMode::kDocked, 4, 2);
  Check(!p.single_mode && p.min_players == 1 && p.max_players == 4, "docked: 1 to 4");
  p = PlanControllerSupport(ConsoleMode::kTabletop, 9, 2);
  Check(p.max_players == 4, "playable slots past four clamp to four");
  p = PlanControllerSupport(ConsoleMode::kDocked, -3, 2);
  Check(p.max_players == 1 && p.min_players == 1, "playable slots below one clamp to one");
  p = PlanControllerSupport(ConsoleMode::kHandheld, 0, 5);
  Check(p.min_players == 0 && p.max_players == 1, "handheld, zero slots: max stays at least one");

  if (failures == 0) std::printf("all pass\n");
  return failures ? 1 : 0;
}
