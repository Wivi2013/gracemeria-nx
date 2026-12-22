#pragma once

#include <rex/platform.h>

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#else
#ifndef SIMDE_ENABLE_NATIVE_ALIASES
#define SIMDE_ENABLE_NATIVE_ALIASES
#endif
#include <simde/arm/neon.h>
#endif

#if REX_PLATFORM_SWITCH
#include <threading_switch.h>
#else
inline bool RexSwitchSetCurrentThreadPriorityOk(int) { return true; }
inline int RexSwitchCurrentCore() { return -1; }
inline bool RexSwitchSetCurrentThreadCore(int) { return true; }
inline bool RexSwitchPinCurrentThreadToCore(int) { return true; }
inline bool RexSwitchUnpinCurrentThread(int) { return true; }
inline int RexSwitchSystemCore() { return -1; }
inline bool RexSwitchMoveCurrentThreadToSystemCore(int) { return false; }
#endif
