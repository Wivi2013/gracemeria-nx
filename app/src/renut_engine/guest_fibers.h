#pragma once

#include <cstdint>

#include <rex/hook.h>
#include <rex/ppc.h>

namespace renut::guest_fibers {

bool On();

bool Switch(PPCContext &ctx, uint8_t *base);

}

#define RENUT_GUEST_FIBER_SWITCH_HOOK(name)               \
  REX_EXTERN(__imp__##name);                              \
  REX_HOOK_RAW(name) {                                    \
    if (!::renut::guest_fibers::Switch(ctx, base))        \
      __imp__##name(ctx, base);                           \
  }
