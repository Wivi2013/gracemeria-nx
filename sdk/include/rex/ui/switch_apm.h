#pragma once

#include "rex/platform.h"

#ifdef __cplusplus
extern "C" {
#endif

void RexSwitchApmRequestGpuMhz(int mhz);

void RexSwitchApmRequestCpuMhz(int mhz);

void RexSwitchApmCpuBoost(int mode);

void RexSwitchApmApply(void);

void RexSwitchApmWatch(void);

#ifdef __cplusplus
}
#endif
