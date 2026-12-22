#pragma once

#include <atomic>
#include <cstdint>

#include <rex/chrono/clock.h>
#include <rex/platform.h>

namespace rex::chrono {

struct TickBase {
  uint64_t host;
  uint64_t guest;
  uint64_t num;
  uint64_t den;
  uint64_t max_delta;
  uint64_t recip = 0;
};

struct alignas(64) GuestClockLine {
  std::atomic<uint64_t> span{0};
  uint64_t host = 0;
  uint64_t guest = 0;
  uint64_t whole = 0;
  uint64_t part = 0;
  uint64_t most = 0;

  void Set(const TickBase& base) {
    host = base.host, guest = base.guest, whole = base.num / base.den;
    uint64_t rest = base.num % base.den, q = 0;
    for (int k = 0; k < 64; ++k) {
      rest <<= 1, q <<= 1;
      if (rest >= base.den) rest -= base.den, q |= 1;
    }
    part = q + (rest != 0);
    most = ~uint64_t(0) / base.den - 1;
    if (most > base.max_delta) most = base.max_delta;
    if (base.den >> 63) most = 0;
  }
};
#if REX_PLATFORM_SWITCH
[[gnu::visibility("hidden")]]
#endif
extern std::atomic<const GuestClockLine*> g_guest_clock_line;

#if defined(__SIZEOF_INT128__)
[[gnu::always_inline]] inline bool GuestClockAt(const GuestClockLine& line, uint64_t now, uint64_t& out) {
  const uint64_t d = now - line.host;
  if (d > line.span.load(std::memory_order_relaxed)) [[unlikely]] return false;
  out = line.guest + d * line.whole + uint64_t((static_cast<unsigned __int128>(d) * line.part) >> 64);
  return true;
}
#endif

#if defined(__SWITCH__) && defined(__aarch64__) && !defined(RENUT_CLOCK_CALL)
[[gnu::always_inline]] inline uint64_t ReadGuestClock() {
  uint64_t now;
  __asm__ __volatile__("mrs %0, cntpct_el0" : "=r"(now));
  uint64_t ticks;
  if (GuestClockAt(*g_guest_clock_line.load(std::memory_order_relaxed), now, ticks)) [[likely]] return ticks;
  return Clock::QueryGuestTickCount();
}
#else
[[gnu::always_inline]] inline uint64_t ReadGuestClock() { return Clock::QueryGuestTickCount(); }
#endif

}
