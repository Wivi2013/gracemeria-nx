#include "rex/input/switch/analog_trigger.h"
#include "rex/input/switch/trigger_map_rule.h"

#include <cstdio>

using rex::input::nx::AnalogTrigger;
using rex::input::nx::MapTrigger;
using rex::input::nx::TriggerButtons;

namespace {

int failures = 0;

void Check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++failures;
  }
}

constexpr uint64_t kZL = 1, kZR = 2, kL = 4;

TriggerButtons Buttons(uint64_t held, uint64_t hidden, uint8_t left, uint8_t right) {
  return {.zl = kZL, .zr = kZR, .held = held, .hidden = hidden, .left = left, .right = right};
}

}

int main() {
  // The class from ProStreet NX.
  AnalogTrigger t;
  Check(t.Resolve(true, false, 0, 0, 0, 50) == 0xFF, "no analog source: a press is the whole trigger");
  Check(t.Resolve(false, false, 0, 0, 0, 50) == 0, "no analog source: released is zero");
  Check(t.Resolve(true, true, 0x8000, 0x8000, 0, 50) == 0x80, "analog: half travel is half");
  Check(t.Resolve(false, true, 0x2000, 0x2000, 0, 50) == 0x20, "analog: travel counts before the button clicks");
  Check(t.Resolve(true, true, 0, 0, 100, 50) == 0, "pressed without travel: waits first");
  Check(t.Resolve(true, true, 0, 0, 150, 50) == 0xFF, "pressed without travel: then the whole trigger");
  AnalogTrigger tap;
  Check(tap.Resolve(true, true, 0, 0, 100, 0) == 0xFF, "a held-over quick tap (no wait) counts at once");

  // The port's own button assignment.
  Check(MapTrigger(kZL, Buttons(kZL, 0, 0x80, 0x40)) == 0x80, "the default left trigger follows ZL's travel");
  Check(MapTrigger(kZR, Buttons(kZR, 0, 0x80, 0x40)) == 0x40, "the default right trigger follows ZR's travel");
  Check(MapTrigger(kZR, Buttons(0, 0, 0x80, 0)) == 0, "swapped triggers: ZL does not reach the left trigger");
  Check(MapTrigger(kL, Buttons(kL, 0, 0, 0)) == 0xFF, "a trigger on a plain button is all or nothing");
  Check(MapTrigger(kL, Buttons(0, 0, 0x80, 0x80)) == 0, "a trigger on a plain button ignores the travel");
  Check(MapTrigger(kZL | kL, Buttons(kL, 0, 0x20, 0)) == 0xFF, "two buttons: the plain one gives it whole");
  Check(MapTrigger(kZL | kL, Buttons(0, 0, 0x20, 0)) == 0x20, "two buttons: ZL alone gives its travel");
  Check(MapTrigger(kZL | kZR, Buttons(0, 0, 0x20, 0x60)) == 0x60, "both triggers on one: the deeper one counts");
  Check(MapTrigger(kZL, Buttons(0, kZL, 0xFF, 0)) == 0, "a hidden ZL (menu combo, applet) gives nothing");
  Check(MapTrigger(kZR, Buttons(0, kZL, 0xFF, 0x30)) == 0x30, "hiding ZL leaves ZR alone");

  if (failures == 0) std::printf("analog_trigger_test: OK\n");
  return failures ? 1 : 0;
}
