#include "renut_engine/gpu/render/mode_pick_rule.h"

#include <cstdio>
#include <initializer_list>

using renut::gpu::MsaaSamples;
using renut::gpu::PickByMode;
using renut::gpu::SplitModeKeys;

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
  Check(SplitModeKeys(false, false, false), "nothing set: the per-mode keys rule");
  Check(!SplitModeKeys(true, false, false), "only the single key set: it rules both modes");
  Check(SplitModeKeys(true, true, false), "single and handheld set: split");
  Check(SplitModeKeys(true, false, true), "single and docked set: split");
  Check(SplitModeKeys(true, true, true), "all set: split");
  Check(SplitModeKeys(false, true, false) && SplitModeKeys(false, false, true), "a per-mode key alone: split");

  bool single = true;
  for (bool docked : {false, true})
    single = single && PickByMode<int32_t>(SplitModeKeys(true, false, false), docked, 4, 1, 1) == 4;
  Check(single, "single key only: both modes take it");
  Check(PickByMode<int32_t>(true, false, 4, 1, 2) == 1, "split, handheld: the handheld key");
  Check(PickByMode<int32_t>(true, true, 4, 1, 2) == 2, "split, docked: the docked key");
  Check(PickByMode<bool>(true, false, false, true, false) && !PickByMode<bool>(true, true, true, true, false),
        "bools pick the same way");

  Check(MsaaSamples(4) == 4 && MsaaSamples(8) == 4 && MsaaSamples(100) == 4, "4 and more: 4");
  Check(MsaaSamples(2) == 2 && MsaaSamples(3) == 2, "2 and 3: 2");
  Check(MsaaSamples(1) == 1 && MsaaSamples(0) == 1 && MsaaSamples(-5) == 1, "1, 0, negative: 1");

  bool same = true;
  for (bool docked : {false, true})
    same = same && MsaaSamples(PickByMode<int32_t>(SplitModeKeys(false, false, false), docked, 1, 1, 1)) == 1;
  Check(same, "defaults: both modes 1, as the single key's default");

  if (failures == 0)
    std::printf("all pass\n");
  return failures == 0 ? 0 : 1;
}
