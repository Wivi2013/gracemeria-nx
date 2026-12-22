#include "rex/system/thread_cpu_rule.h"

#include <cstdio>

using rex::system::InheritedThreadCpu;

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
  bool off_ok = true;
  for (uint32_t mask = 0; mask < 64; ++mask)
    for (uint32_t cpu = 0; cpu < 8; ++cpu)
      off_ok = off_ok && InheritedThreadCpu(false, uint8_t(mask), true, cpu) == -1 &&
               InheritedThreadCpu(false, uint8_t(mask), false, cpu) == -1;
  Check(off_ok, "key off: the SDK's rule for every mask and parent");

  bool inherit_ok = true;
  for (uint32_t cpu = 0; cpu < 6; ++cpu)
    inherit_ok = inherit_ok && InheritedThreadCpu(true, 0, true, cpu) == int(cpu);
  Check(inherit_ok, "key on, no mask, guest parent: the parent's 0-5");

  bool mask_ok = true;
  for (uint32_t bit = 0; bit < 6; ++bit)
    mask_ok = mask_ok && InheritedThreadCpu(true, uint8_t(1u << bit), true, 3) == -1;
  Check(mask_ok, "a mask given: the mask's rule");

  Check(InheritedThreadCpu(true, 0, false, 2) == -1, "a host parent: the SDK's rule");
  Check(InheritedThreadCpu(true, 0, true, 6) == -1 && InheritedThreadCpu(true, 0, true, 255) == -1,
        "a parent number out of 0-5: the SDK's rule");

  if (failures) {
    std::printf("thread_cpu_rule: %d failed\n", failures);
    return 1;
  }
  std::printf("thread_cpu_rule: all pass\n");
  return 0;
}
