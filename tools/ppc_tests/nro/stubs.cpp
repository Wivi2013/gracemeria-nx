#include <rex/thread/mutex.h>
#include <rex/chrono/clock.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>

namespace rex::thread {
static thread_local int g_held = 0;
void GlobalCriticalMutex::lock() { ++g_held; }
void GlobalCriticalMutex::unlock() { if (g_held) --g_held; }
bool GlobalCriticalMutex::try_lock() { ++g_held; return true; }
GlobalCriticalMutex& global_critical_region::mutex() {
  static GlobalCriticalMutex m;
  return m;
}
}

namespace rex::chrono {
uint64_t Clock::QueryGuestTickCount() {
  using namespace std::chrono;
  return uint64_t(duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count()) / 20;
}
}

extern "C" void __assert_func(const char* file, int line, const char* fn, const char* expr) {
  std::fprintf(stderr, "assert %s:%d %s: %s\n", file, line, fn, expr);
  std::abort();
}

#include <rex/logging/api.h>
namespace rex {
LogCategoryId RegisterLogCategory(const char*) { return LogCategoryId(0); }
spdlog::logger* GetLoggerRaw(LogCategoryId) { return nullptr; }
}

#if defined(__linux__) && defined(__aarch64__)
extern "C" __attribute__((naked)) void* __aarch64_read_tp() {
  __asm__("mrs x0, tpidr_el0\n\tret");
}
#endif

extern "C" void rex_spin_hint(void) {}
