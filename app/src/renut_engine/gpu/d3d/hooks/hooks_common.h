#pragma once

#include <rex/hook.h>

#define RENUT_NOOP(subroutine)                                                 \
  extern "C" REX_FUNC(subroutine) {                                            \
    (void)ctx;                                                                 \
    (void)base;                                                                \
  }

#define RENUT_NOOP_RETURN(subroutine, value)                                   \
  extern "C" REX_FUNC(subroutine) {                                            \
    (void)base;                                                                \
    ctx.r3.u64 = (value);                                                      \
  }
