#pragma once

#include <chrono>
#include <thread>

#include <rex/cvar.h>

REXCVAR_DECLARE(bool, renut_limiter_spin_hint);

namespace renut::limiter {

inline bool SpinHintOn() {
  static const bool on = REXCVAR_GET(renut_limiter_spin_hint);
  return on;
}
inline std::chrono::microseconds Tail(bool hint) {
  return std::chrono::microseconds(hint ? 50 : 400);
}
inline void SpinPause(bool hint) {
  if (hint) {
#if defined(__aarch64__)
    __asm__ __volatile__("yield");
#elif defined(__x86_64__) || defined(_M_X64)
    __builtin_ia32_pause();
#else
    std::this_thread::yield();
#endif
  } else {
    std::this_thread::yield();
  }
}

}
