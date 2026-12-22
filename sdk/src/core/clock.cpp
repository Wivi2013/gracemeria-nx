/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2019 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <algorithm>
#include <atomic>
#include <deque>
#include <iterator>
#include <limits>
#include <mutex>
#include <utility>
#include <vector>

#include <rex/chrono/guest_clock.h>
#include <rex/chrono/clock.h>
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/math.h>
#include <rex/platform.h>
#include <rex/sys_counters.h>

#if !defined(__SWITCH__)
namespace rex::syscount {
static std::atomic<uint64_t> g_census[kCensusCount]{};

namespace {
struct ExportEntry {
  const char* name;
  std::atomic<uint64_t> count{0};
};
std::mutex g_export_mutex;
std::deque<ExportEntry>& ExportEntries() {
  static std::deque<ExportEntry> entries;
  return entries;
}
}

std::atomic<uint64_t>* ExportCounter(const char* name) {
  std::lock_guard<std::mutex> lock(g_export_mutex);
  ExportEntry& entry = ExportEntries().emplace_back();
  entry.name = name;
  return &entry.count;
}

size_t ExportCensus(const char** names, uint64_t* counts, size_t capacity) {
  std::vector<std::pair<uint64_t, const char*>> all;
  {
    std::lock_guard<std::mutex> lock(g_export_mutex);
    for (const ExportEntry& entry : ExportEntries()) {
      const uint64_t n = entry.count.load(std::memory_order_relaxed);
      if (n) all.emplace_back(n, entry.name);
    }
  }
  std::sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  const size_t n = std::min(capacity, all.size());
  for (size_t i = 0; i < n; ++i) {
    names[i] = all[i].second;
    counts[i] = all[i].first;
  }
  return n;
}
void Census(unsigned id, uint64_t n) {
  if (id < kCensusCount)
    g_census[id].store(g_census[id].load(std::memory_order_relaxed) + n, std::memory_order_relaxed);
}
uint64_t CensusRead(unsigned id) {
  return id < kCensusCount ? g_census[id].load(std::memory_order_relaxed) : 0;
}

namespace {
struct Site {
  std::atomic<uint64_t> address{0}, count{0};
};
constexpr size_t kSites = size_t(1) << 16;
Site g_sites[kSites];
std::atomic<bool> g_sites_on{false};
}

void CensusSitesEnable(bool on) {
  g_sites_on.store(on, std::memory_order_relaxed);
}

#if defined(__clang__) || defined(__GNUC__)
__attribute__((noinline))
#endif
void CensusSite(unsigned id) {
  Census(id, 1);
  if (!g_sites_on.load(std::memory_order_relaxed)) return;
#if defined(__clang__) || defined(__GNUC__)
  const uint64_t a = reinterpret_cast<uint64_t>(__builtin_return_address(0));
#else
  const uint64_t a = 1;
#endif
  size_t i = size_t((a * 0x9E3779B97F4A7C15ull) >> 48);
  for (size_t probe = 0; probe < 64; ++probe, i = (i + 1) & (kSites - 1)) {
    uint64_t have = g_sites[i].address.load(std::memory_order_relaxed);
    if (have == 0 && g_sites[i].address.compare_exchange_strong(have, a, std::memory_order_relaxed)) have = a;
    if (have == a) {
      g_sites[i].count.store(g_sites[i].count.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
      return;
    }
  }
}

size_t CensusSites(uint64_t* addresses, uint64_t* counts, size_t capacity) {
  size_t n = 0;
  for (size_t i = 0; i < kSites; ++i) {
    const uint64_t c = g_sites[i].count.load(std::memory_order_relaxed);
    if (!c) continue;
    const uint64_t a = g_sites[i].address.load(std::memory_order_relaxed);
    size_t at = n < capacity ? n : capacity;
    while (at > 0 && counts[at - 1] < c) --at;
    if (at >= capacity) continue;
    const size_t last = n < capacity ? n : capacity - 1;
    for (size_t k = last; k > at; --k) {
      addresses[k] = addresses[k - 1];
      counts[k] = counts[k - 1];
    }
    addresses[at] = a;
    counts[at] = c;
    if (n < capacity) ++n;
  }
  return n;
}

namespace {
constexpr size_t kDenormalSites = size_t(1) << 14;
Site g_denormal_sites[kDenormalSites];

void CountDenormalSite(uint64_t a) {
  size_t i = size_t((a * 0x9E3779B97F4A7C15ull) >> 50);
  for (size_t probe = 0; probe < 64; ++probe, i = (i + 1) & (kDenormalSites - 1)) {
    uint64_t have = g_denormal_sites[i].address.load(std::memory_order_relaxed);
    if (have == 0 && g_denormal_sites[i].address.compare_exchange_strong(have, a, std::memory_order_relaxed)) have = a;
    if (have == a) {
      g_denormal_sites[i].count.store(g_denormal_sites[i].count.load(std::memory_order_relaxed) + 1,
                                      std::memory_order_relaxed);
      return;
    }
  }
}
}

void CensusDenormalSite(uint64_t address) {
  CountDenormalSite(address);
}

#if defined(__clang__) || defined(__GNUC__)
__attribute__((noinline))
#endif
void CensusFpuRegionEnd(uint32_t csr) {
  Census(kCensusFpuRegions, 1);
#if defined(__x86_64__) || defined(_M_X64)
  if (csr & 0x12u) {
    Census(kCensusFpuDenormal, 1);
#if defined(__clang__) || defined(__GNUC__)
    CountDenormalSite(reinterpret_cast<uint64_t>(__builtin_return_address(0)));
#endif
  }
#else
  (void)csr;
#endif
}

size_t CensusDenormalSites(uint64_t* addresses, uint64_t* counts, size_t capacity) {
  size_t n = 0;
  for (size_t i = 0; i < kDenormalSites; ++i) {
    const uint64_t c = g_denormal_sites[i].count.load(std::memory_order_relaxed);
    if (!c) continue;
    const uint64_t a = g_denormal_sites[i].address.load(std::memory_order_relaxed);
    size_t at = n < capacity ? n : capacity;
    while (at > 0 && counts[at - 1] < c) --at;
    if (at >= capacity) continue;
    const size_t last = n < capacity ? n : capacity - 1;
    for (size_t k = last; k > at; --k) {
      addresses[k] = addresses[k - 1];
      counts[k] = counts[k - 1];
    }
    addresses[at] = a;
    counts[at] = c;
    if (n < capacity) ++n;
  }
  return n;
}
}
#endif

REXCVAR_DEFINE_BOOL(clock_no_scaling, false, "Clock",
                    "Disable clock scaling (inverted: false = scaling enabled)");

REXCVAR_DEFINE_BOOL(clock_source_raw, false, "Clock", "Use raw clock source without scaling");

REXCVAR_DEFINE_BOOL(clock_nonblocking, true, "Clock",
                    "UpdateGuestClock never blocks on the clock mutex: a caller that finds another thread in the "
                    "middle of an update returns that thread's published count (equivalent to waiting for it "
                    "and reading the same value, without the wait). false = the original blocking path");

REXCVAR_DEFINE_BOOL(clock_lock_free, true, "Clock",
                    "UpdateGuestClock without its mutex: guest ticks = base + (host ticks - base host ticks) * "
                    "ratio, from a base that moves only when the ratio changes (at start). The summed per-call "
                    "deltas of the locked path dropped each call's remainder, which made the guest clock run slow "
                    "by up to a tick every call (~0.3 % at 300,000 calls a second); this count does not drift. "
                    "false = the locked path");

REXCVAR_DEFINE_BOOL(clock_count_calls, false, "Clock",
                    "Count UpdateGuestClock's calls for the runtime census (banjo_diag_runtime_census's clock line). "
                    "Off, a time-base read takes no thread pointer and no counter (the census shows 0 calls)");

REXCVAR_DEFINE_BOOL(clock_nap_clamp, true, "Clock",
                    "A gap of more than 250 ms with no clock read at all (the console asleep or at HOME, the PC "
                    "asleep: the process suspended) is cut out of the guest's time, which goes on from where it was. "
                    "false: the guest sees the whole gap at once, as one huge frame");

namespace rex::chrono {

double guest_time_scalar_ = 1.0;
uint64_t guest_tick_frequency_ = Clock::host_tick_frequency_platform();
uint64_t guest_system_time_base_ = Clock::QueryHostSystemTime();
std::pair<uint64_t, uint64_t> guest_tick_ratio_ = std::make_pair(1, 1);

std::atomic<uint64_t> last_guest_tick_count_{0};
uint64_t last_host_tick_count_ = Clock::QueryHostTickCount();
std::mutex tick_mutex_;

const TickBase initial_tick_base_{last_host_tick_count_, 0, 1, 1, std::numeric_limits<uint64_t>::max()};
std::atomic<const TickBase*> tick_base_{&initial_tick_base_};
std::atomic<bool> lock_free_{true};

struct alignas(64) AlignedTickBase {
  TickBase base;
  GuestClockLine line;
};
AlignedTickBase tick_base_slots_[8];
size_t tick_base_slots_used_ = 0;
alignas(64) std::atomic<bool> fast_read_{false};

alignas(64) std::atomic<uint64_t> clock_mark_{0};
uint64_t mark_step_ticks_ = 0;
uint64_t nap_ticks_ = 0;
std::atomic<bool> nap_clamp_{false};

const GuestClockLine no_clock_line_{};
std::atomic<const GuestClockLine*> g_guest_clock_line{&no_clock_line_};
inline uint64_t SpanAt(const GuestClockLine& line, uint64_t mark) {
  return std::min(line.most, mark + mark_step_ticks_ - line.host);
}
inline void PublishInlineRead(AlignedTickBase* slot, uint64_t mark) {
  GuestClockLine& line = slot->line;
  line.Set(slot->base);
  line.span.store(!fast_read_.load(std::memory_order_relaxed)      ? 0
                  : nap_clamp_.load(std::memory_order_relaxed) ? SpanAt(line, mark)
                                                               : line.most,
                  std::memory_order_relaxed);
  if (const GuestClockLine* old = g_guest_clock_line.load(std::memory_order_relaxed); old != &no_clock_line_)
    const_cast<GuestClockLine*>(old)->span.store(0, std::memory_order_relaxed);
  g_guest_clock_line.store(&line, std::memory_order_release);
}

[[gnu::always_inline]] inline uint64_t HostTicksNow() {
#if REX_PLATFORM_SWITCH && defined(__aarch64__)
  uint64_t ticks;
  __asm__ __volatile__("mrs %0, cntpct_el0" : "=r"(ticks));
  return ticks;
#else
  return Clock::QueryHostTickCount();
#endif
}

[[gnu::always_inline]] inline uint64_t DivideByDen(const TickBase& base, uint64_t x) {
#if defined(__SIZEOF_INT128__)
  if (base.recip) [[likely]] {
    uint64_t q = uint64_t((static_cast<unsigned __int128>(x) * base.recip) >> 64);
    if (x - q * base.den >= base.den) ++q;
    return q;
  }
#endif
  return x / base.den;
}

inline uint64_t ReciprocalOf(uint64_t den) {
#if defined(__SIZEOF_INT128__)
  if (den < 2) return 0;
  const uint64_t all = std::numeric_limits<uint64_t>::max();
  return all / den + (all % den == den - 1 ? 1 : 0);
#else
  (void)den;
  return 0;
#endif
}

inline uint64_t GuestTicksAt(const TickBase& base, uint64_t host_tick_count) {
  const uint64_t delta = host_tick_count > base.host ? host_tick_count - base.host : 0;
  if (delta <= base.max_delta) [[likely]] {
    return base.guest + DivideByDen(base, delta * base.num);
  }
  return base.guest + delta / base.den * base.num + delta % base.den * base.num / base.den;
}

[[gnu::noinline, gnu::cold]] void CutNap(uint64_t now) {
  std::lock_guard<std::mutex> lock(tick_mutex_);
  const uint64_t mark = clock_mark_.load(std::memory_order_relaxed);
  if (now <= mark + nap_ticks_) return;
  const uint64_t resume = mark + mark_step_ticks_;
  const TickBase* old_base = tick_base_.load(std::memory_order_relaxed);
  TickBase next = *old_base;
  next.guest = GuestTicksAt(*old_base, resume);
  next.host = now;
  AlignedTickBase* slot = tick_base_slots_used_ < std::size(tick_base_slots_)
                              ? &tick_base_slots_[tick_base_slots_used_++]
                              : new AlignedTickBase;
  slot->base = next;
  tick_base_.store(&slot->base, std::memory_order_release);
  last_host_tick_count_ = now;
  clock_mark_.store(now, std::memory_order_release);
  PublishInlineRead(slot, now);
  static uint32_t naps = 0;
  ++naps;
  REXLOG_INFO("[clock] {} ms with no clock read cut out of the guest's time (the process suspended: asleep "
              "or at HOME; or no reads yet, at the start) ({} so far; clock_nap_clamp)",
              (now - resume) * 1000 / std::max<uint64_t>(1, Clock::QueryHostTickFrequency()), naps);
}

[[gnu::always_inline]] inline void NoteClockRead(uint64_t now) {
  uint64_t mark = clock_mark_.load(std::memory_order_acquire);
  if (now > mark + mark_step_ticks_) [[unlikely]] {
    if (now - mark > nap_ticks_) {
      CutNap(now);
      return;
    }
    while (now > mark && !clock_mark_.compare_exchange_weak(mark, now, std::memory_order_relaxed)) {
    }
    GuestClockLine& line = const_cast<GuestClockLine&>(*g_guest_clock_line.load(std::memory_order_acquire));
    if (now >= line.host && line.span.load(std::memory_order_relaxed) != 0)
      line.span.store(SpanAt(line, now), std::memory_order_relaxed);
  }
}

void RecomputeGuestTickScalar() {
  auto frac = std::make_pair(guest_tick_frequency_, Clock::QueryHostTickFrequency());
  if (guest_time_scalar_ > 1.0) {
    frac.first *= static_cast<uint64_t>(guest_time_scalar_ * 10.0);
    frac.second *= 10;
  } else {
    frac.first *= 10;
    frac.second *= static_cast<uint64_t>(10.0 / guest_time_scalar_);
  }
  reduce_fraction(frac);

  std::lock_guard<std::mutex> lock(tick_mutex_);
  guest_tick_ratio_ = frac;
  lock_free_.store(REXCVAR_GET(clock_lock_free), std::memory_order_relaxed);
  const uint64_t host_now = Clock::QueryHostTickCount();
  const TickBase* old_base = tick_base_.load(std::memory_order_relaxed);
  const TickBase next{host_now, GuestTicksAt(*old_base, host_now), frac.first, frac.second,
                      std::numeric_limits<uint64_t>::max() / frac.first, ReciprocalOf(frac.second)};
  AlignedTickBase* slot = tick_base_slots_used_ < std::size(tick_base_slots_)
                              ? &tick_base_slots_[tick_base_slots_used_++]
                              : new AlignedTickBase;
  slot->base = next;
  tick_base_.store(&slot->base, std::memory_order_release);
#if REX_CLOCK_RAW_AVAILABLE
  const bool raw = REXCVAR_GET(clock_source_raw);
#else
  const bool raw = false;
#endif
  fast_read_.store(REXCVAR_GET(clock_lock_free) && !REXCVAR_GET(clock_no_scaling) &&
                       !REXCVAR_GET(clock_count_calls) && !raw,
                   std::memory_order_release);
  const uint64_t host_frequency = std::max<uint64_t>(1, Clock::QueryHostTickFrequency());
  mark_step_ticks_ = host_frequency / 200;
  nap_ticks_ = host_frequency / 4;
  clock_mark_.store(host_now, std::memory_order_release);
  const bool clamp = REXCVAR_GET(clock_nap_clamp) && !REXCVAR_GET(clock_no_scaling);
  nap_clamp_.store(clamp, std::memory_order_release);
  PublishInlineRead(slot, host_now);
}

uint64_t UpdateGuestClock() {
  if (fast_read_.load(std::memory_order_relaxed)) [[likely]] {
    const uint64_t now = HostTicksNow();
    if (nap_clamp_.load(std::memory_order_relaxed)) [[likely]] {
      NoteClockRead(now);
    }
    const TickBase& base = *tick_base_.load(std::memory_order_acquire);
    return GuestTicksAt(base, now);
  }
  uint64_t host_tick_count = Clock::QueryHostTickCount();

  if (REXCVAR_GET(clock_no_scaling)) {
    return host_tick_count * guest_tick_ratio_.first / guest_tick_ratio_.second;
  }

  if (lock_free_.load(std::memory_order_relaxed)) {
    thread_local uint32_t calls = 0;
    if (++calls == 64) {
      calls = 0;
      REX_SYS_COUNT(rex::syscount::kClockCall, 64);
    }
    if (nap_clamp_.load(std::memory_order_relaxed)) {
      NoteClockRead(host_tick_count);
    }
    return GuestTicksAt(*tick_base_.load(std::memory_order_acquire), host_tick_count);
  }

  REX_SYS_COUNT(rex::syscount::kClockCall, 1);
  std::unique_lock<std::mutex> lock(tick_mutex_, std::defer_lock);
  if (lock.try_lock()) {
    uint64_t host_tick_delta =
        host_tick_count > last_host_tick_count_ ? host_tick_count - last_host_tick_count_ : 0;
    last_host_tick_count_ = host_tick_count;
    if (nap_clamp_.load(std::memory_order_relaxed) && host_tick_delta > nap_ticks_) {
      host_tick_delta = nap_ticks_;
    }
    uint64_t guest_tick_delta =
        host_tick_delta * guest_tick_ratio_.first / guest_tick_ratio_.second;
    const uint64_t guest_tick_count =
        last_guest_tick_count_.load(std::memory_order_relaxed) + guest_tick_delta;
    last_guest_tick_count_.store(guest_tick_count, std::memory_order_release);
    return guest_tick_count;
  } else {
    REX_SYS_COUNT(rex::syscount::kClockBlocked, 1);
    if (REXCVAR_GET(clock_nonblocking)) {
      return last_guest_tick_count_.load(std::memory_order_acquire);
    }
    lock.lock();
    return last_guest_tick_count_.load(std::memory_order_acquire);
  }
}

inline uint64_t QueryGuestSystemTimeOffset() {
  if (REXCVAR_GET(clock_no_scaling)) {
    return Clock::QueryHostSystemTime() - guest_system_time_base_;
  }

  auto guest_tick_count = UpdateGuestClock();

  uint64_t numerator = 10000000;
  uint64_t denominator = guest_tick_frequency_;
  reduce_fraction(numerator, denominator);

  return guest_tick_count * numerator / denominator;
}

uint64_t Clock::QueryHostTickFrequency() {
#if REX_CLOCK_RAW_AVAILABLE
  if (REXCVAR_GET(clock_source_raw)) {
    return host_tick_frequency_raw();
  }
#endif
  return host_tick_frequency_platform();
}
uint64_t Clock::QueryHostTickCount() {
#if REX_CLOCK_RAW_AVAILABLE
  if (REXCVAR_GET(clock_source_raw)) {
    return host_tick_count_raw();
  }
#endif
  return host_tick_count_platform();
}

double Clock::guest_time_scalar() {
  return guest_time_scalar_;
}

void Clock::set_guest_time_scalar(double scalar) {
  if (REXCVAR_GET(clock_no_scaling)) {
    return;
  }

  guest_time_scalar_ = scalar;
  RecomputeGuestTickScalar();
}

std::pair<uint64_t, uint64_t> Clock::guest_tick_ratio() {
  std::lock_guard<std::mutex> lock(tick_mutex_);
  return guest_tick_ratio_;
}

uint64_t Clock::guest_tick_frequency() {
  return guest_tick_frequency_;
}

void Clock::set_guest_tick_frequency(uint64_t frequency) {
  guest_tick_frequency_ = frequency;
  RecomputeGuestTickScalar();
}

uint64_t Clock::guest_system_time_base() {
  return guest_system_time_base_;
}

void Clock::set_guest_system_time_base(uint64_t time_base) {
  guest_system_time_base_ = time_base;
}

uint64_t Clock::QueryGuestTickCount() {
  auto guest_tick_count = UpdateGuestClock();
  return guest_tick_count;
}

uint64_t Clock::QueryGuestSystemTime() {
  if (REXCVAR_GET(clock_no_scaling)) {
    return Clock::QueryHostSystemTime();
  }

  auto guest_system_time_offset = QueryGuestSystemTimeOffset();
  return guest_system_time_base_ + guest_system_time_offset;
}

uint32_t Clock::QueryGuestUptimeMillis() {
  return static_cast<uint32_t>(std::min<uint64_t>(QueryGuestSystemTimeOffset() / 10000,
                                                  std::numeric_limits<uint32_t>::max()));
}

void Clock::SetGuestSystemTime(uint64_t system_time) {
  if (REXCVAR_GET(clock_no_scaling)) {
    return;
  }

  auto guest_system_time_offset = QueryGuestSystemTimeOffset();
  guest_system_time_base_ = system_time - guest_system_time_offset;
}

uint32_t Clock::ScaleGuestDurationMillis(uint32_t guest_ms) {
  if (REXCVAR_GET(clock_no_scaling)) {
    return guest_ms;
  }

  constexpr uint64_t max = std::numeric_limits<uint32_t>::max();

  if (guest_ms >= max) {
    return max;
  } else if (!guest_ms) {
    return 0;
  }
  uint64_t scaled_ms =
      static_cast<uint64_t>((static_cast<uint64_t>(guest_ms) / guest_time_scalar_));
  return static_cast<uint32_t>(std::min(scaled_ms, max));
}

int64_t Clock::ScaleGuestDurationFileTime(int64_t guest_file_time) {
  if (REXCVAR_GET(clock_no_scaling)) {
    return static_cast<uint64_t>(guest_file_time);
  }

  if (!guest_file_time) {
    return 0;
  } else if (guest_file_time > 0) {
    uint64_t guest_time = Clock::QueryGuestSystemTime();
    int64_t relative_time = guest_file_time - static_cast<int64_t>(guest_time);
    int64_t scaled_time = static_cast<int64_t>(relative_time / guest_time_scalar_);
    return static_cast<int64_t>(guest_time) + scaled_time;
  } else {
    uint64_t scaled_file_time =
        static_cast<uint64_t>(static_cast<int64_t>(guest_file_time / guest_time_scalar_));
    return scaled_file_time;
  }
}

void Clock::ScaleGuestDurationTimeval(int32_t* tv_sec, int32_t* tv_usec) {
  if (REXCVAR_GET(clock_no_scaling)) {
    return;
  }

  uint64_t scaled_sec = static_cast<uint64_t>(static_cast<uint64_t>(*tv_sec) / guest_time_scalar_);
  uint64_t scaled_usec =
      static_cast<uint64_t>(static_cast<uint64_t>(*tv_usec) / guest_time_scalar_);
  if (scaled_usec > std::numeric_limits<uint32_t>::max()) {
    uint64_t overflow_sec = scaled_usec / 1000000;
    scaled_usec -= overflow_sec * 1000000;
    scaled_sec += overflow_sec;
  }
  *tv_sec = int32_t(scaled_sec);
  *tv_usec = int32_t(scaled_usec);
}

}
