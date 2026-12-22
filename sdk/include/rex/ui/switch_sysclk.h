#ifndef REX_UI_SWITCH_SYSCLK_H_
#define REX_UI_SWITCH_SYSCLK_H_

#include <cstdint>

#include "rex/platform.h"

namespace rex::ui::switch_sysclk {

#if REX_PLATFORM_SWITCH

void FollowMode(bool effective_docked, bool docked_real);

void Enable(bool enabled);

uint32_t ReadCurrentCpu();

void RequestInitialCpu(uint32_t hz, uint32_t before_apm);

bool RequestInitialGpu(uint32_t hz);

#else

inline void FollowMode(bool, bool) {}
inline void Enable(bool) {}
inline uint32_t ReadCurrentCpu() { return 0; }
inline void RequestInitialCpu(uint32_t, uint32_t) {}
inline bool RequestInitialGpu(uint32_t) { return false; }

#endif

}

#if REX_PLATFORM_SWITCH
extern "C" void RexSwitchClocksOnExit(void);
extern "C" void RexSwitchClocksOnFatal(void);
#endif

#endif
