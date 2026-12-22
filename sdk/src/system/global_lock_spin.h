#pragma once

#include <cstdint>
#include <mutex>

#include <rex/cvar.h>
#include <rex/sys_counters.h>

REXCVAR_DECLARE(int32_t, global_lock_spin);

namespace rex::system {

inline void CpuRelax() {
#if defined(__aarch64__)
  asm volatile("yield" ::: "memory");
#elif defined(__x86_64__) || defined(__i386__)
  __builtin_ia32_pause();
#endif
}

inline std::unique_lock<std::recursive_mutex> AcquireGlobalSpin(std::recursive_mutex& mutex,
                                                                unsigned contended_counter = 0) {
  std::unique_lock<std::recursive_mutex> lock(mutex, std::try_to_lock);
  if (lock.owns_lock()) {
    return lock;
  }
  if (contended_counter) {
    REX_SYS_COUNT(contended_counter, 1);
  }
  for (int32_t i = REXCVAR_GET(global_lock_spin); i > 0; --i) {
    CpuRelax();
    if (lock.try_lock()) {
      return lock;
    }
  }
  lock.lock();
  return lock;
}

}
