/**
 * @file        core/threading_posix.cpp
 * @brief       POSIX platform threading implementations
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 * @license     BSD 3-Clause License
 */

#include <rex/platform.h>
#include <rex/latched_switch.h>
#include <rex/thread.h>

static_assert(REX_PLATFORM_LINUX || REX_PLATFORM_MAC, "This file is POSIX-only");

#include <signal.h>

#include <atomic>
#include <cstdint>
#include <chrono>
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <ctime>
#include <deque>
#include <condition_variable>
#include <limits>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <pthread.h>
#include <semaphore.h>

#if defined(__APPLE__)
#include <cstdio>

#include <fcntl.h>
#endif
#if defined(__SWITCH__)
#include "threading_switch.h"
#include "address_event_core.h"
#include <malloc.h>
#include <sys/reent.h>
#else
#include <sys/syscall.h>
#endif
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#include <rex/assert.h>
#include <rex/chrono/chrono_steady_cast.h>
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/sys_counters.h>
#include <rex/thread/semaphore_word.h>
#include <rex/thread/timer_queue.h>

#include <sched.h>

#if REX_PLATFORM_ANDROID
#include <dlfcn.h>

#include <rex/main_android.h>
#include <rex/string.h>
#endif

#if REX_PLATFORM_LINUX
#define REX_HAS_SIGEV_THREAD_ID 1
#ifdef __GLIBC__
#define sigev_notify_thread_id _sigev_un._tid
#endif
#if __GLIBC__ == 2 && __GLIBC_MINOR__ < 30
#define gettid() syscall(SYS_gettid)
#endif
#else
#define REX_HAS_SIGEV_THREAD_ID 0
#endif

REXCVAR_DECLARE(int32_t, switch_guest_stack_mb);

REXCVAR_DEFINE_INT32(switch_thread_stack_pool, 4, "Threading",
                     "Switch: guest thread stacks kept for the next threads instead of going back to the heap (4-64; "
                     "more for a game that makes many threads at a load: fewer heap blocks taken and given back, more "
                     "heap held)")
    .range(4, 64)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(thread_suspend_tokens, true, "Threading",
                    "Switch: a Resume posts the suspend semaphore only for a thread that suspended itself on it, "
                    "and resumes with svcSetThreadActivity only a thread paused that way. false: both on every "
                    "resume to 0, as before (a stale token: a later self-suspension does not stop)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(thread_wait_blocking, true, "Threading",
                    "Event-driven waits: WaitMultiple parks on a wake point instead of polling every 1 ms, "
                    "and alertable waits are woken by the queued APC hint instead of a 1 ms poll slice. "
                    "false = the original 1 ms polling (A/B; also the fallback if a hang is suspected)");
REXCVAR_DEFINE_BOOL(thread_event_address_wait, true, "Threading",
                    "Switch: a thread blocked on an event sleeps on an address (svcWaitForAddress) instead of the "
                    "event mutex's condition variable, so waking it no longer hands it the mutex before it runs (a "
                    "Set of the same event then waited behind a woken thread with no core yet: 5.5 % of the game "
                    "thread in SASRT's handheld race). An auto-reset Set that finds a thread blocked releases it "
                    "directly, a manual-reset Set every blocked thread (the 360's semantics). false = the condition "
                    "variable, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(thread_condition_lock_spin, 64, "Threading",
                     "Port 674 (prototype-nx, 2026-12-04): tries of a condition's taken mutex (an event's, a semaphore's, "
                     "a mutant's) before blocking in the kernel, a CPU yield hint between tries; the same exclusion, only "
                     "how a taken lock is waited for changes. 0 = block at once, as before")
    .range(0, 1024)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(thread_semaphore_address_wait, false, "Threading",
                    "blur-nx (the Renut audit's #10; the Switch, with thread_event_address_wait): a thread blocked on a "
                    "semaphore sleeps on an address as an event's does (port 65), and a release hands each unit to a "
                    "blocked thread first, so it wakes with it and takes no mutex before it runs. false: the condition "
                    "variable, as before (an A/B first)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(thread_event_spin, 0, "Threading",
                     "blur-nx (the Renut audit's #13; the Switch, with thread_event_address_wait): a wait on an "
                     "unsignalled event watches it this many CPU yields (about 10 ns each) before it blocks, so a Set "
                     "soon after costs no sleep and wake. 0: block at once, as before (an A/B: it trades CPU time)")
    .range(0, 100000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(thread_signal_skip_idle, true, "Threading",
                    "Setting an event or releasing a semaphore that no thread is blocked on does not call the "
                    "condition variable's notify (on Horizon always a syscall, svcSignalProcessWideKey, even with "
                    "nobody waiting): the waiters of each condition are counted under its own mutex. false = notify "
                    "on every signal, as before");
REXCVAR_DEFINE_BOOL(thread_semaphore_wake_one, true, "Threading",
                    "Releasing a semaphore wakes one blocked thread per count released (and a thread that takes a "
                    "count wakes the next only while counts are left), instead of every blocked thread. The same "
                    "counts go to blocked threads; fewer wake-ups and less lock contention. false = notify_all as "
                    "before");
REXCVAR_DEFINE_BOOL(thread_mutant_release_lockfree, true, "Threading",
                    "tw2de_nx (exact): a mutant's release takes its condition's mutex only when a thread is blocked on "
                    "it (the count and the blocked-waiter count read and written as sequentially consistent atomics: "
                    "either the waiter sees the mutant free, or the release sees the waiter and notifies it). "
                    "tw2de_nx: 1.2-1.4 us a release saved, 1,450 releases a frame. false = the mutex at every "
                    "release, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {
bool MutantLockfree() {
  static std::atomic<int8_t> on_latch{0};
  const bool on = ::rex::LatchedFlag(on_latch, [&] { return bool(REXCVAR_GET(thread_mutant_release_lockfree)); });
  return on;
}
}

REXCVAR_DEFINE_BOOL(thread_mutant_acquire_fast, false, "Threading",
                    "tekken6-nx: WaitForSingleObject on a free mutant, or on one the calling thread owns already "
                    "(recursion), takes it with one compare-and-swap, without the condition's mutex or the wait "
                    "bookkeeping (the owner and the count of threads in the mutant's slow path are one atomic word). "
                    "false = every wait takes the mutex, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(thread_semaphore_fast, true, "Threading",
                    "A wait that finds a semaphore's unit, a poll that finds none and a release nobody waits for change one "
                    "atomic word, without the condition's mutex (exact; not with thread_semaphore_address_wait). false = the "
                    "mutex at every wait and release, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(thread_event_pulse_exact, false, "Threading",
                    "tekken6-nx (the Switch, with thread_event_address_wait): PulseEvent releases the threads waiting "
                    "on the event at that moment (manual reset: every one, auto reset: one) and leaves it unsignalled, "
                    "and does nothing with nobody waiting; SignalObjectAndWait counts the thread as waiting on the "
                    "event before it signals, so a pulse or Set in between still releases it. A pulse of an event a "
                    "WaitForMultipleObjects caller waits on stays the old one. false = Set, 10 us, Reset, and signal "
                    "then wait, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {
bool MutantAcquireFast() {
  static const bool on = REXCVAR_GET(thread_mutant_acquire_fast);
  return on;
}
[[maybe_unused]] bool EventPulseExact() {
  static std::atomic<int8_t> on_latch{0};
  const bool on = ::rex::LatchedFlag(on_latch, [&] { return bool(REXCVAR_GET(thread_event_pulse_exact)); });
  return on;
}
}

REXCVAR_DEFINE_INT32(thread_alertable_slice_ms, 8, "Threading",
                     "With thread_wait_blocking: longest an alertable wait sleeps before it re-checks the "
                     "APC queue (safety net; the wake-up normally arrives through the queued callback). "
                     "Ignored (1 ms) with thread_wait_blocking = false");
REXCVAR_DEFINE_INT32(thread_multiwait_safety_ms, 20, "Threading",
                     "With thread_wait_blocking: a parked WaitMultiple re-polls its handles at least this "
                     "often even if nobody poked it (safety net against a state change that did not notify)");

#if defined(__SWITCH__)
REXCVAR_DEFINE_BOOL(switch_yield_backoff, true, "Kernel",
                    "Switch: a thread that yields more than 16 times in a row within 20 us each (a polling loop) sleeps "
                    "100 us per yield from then on, instead of spinning a core (ds3-nx). false: every yield is "
                    "svcSleepThread(0)");
REXCVAR_DEFINE_INT32(switch_yield_backoff_us, 100, "Kernel",
                     "Switch: the sleep of switch_yield_backoff's polling loops, in microseconds (1-2000)");
REXCVAR_DEFINE_INT32(switch_yield_backoff_after, 16, "Kernel",
                     "Switch: the quick yields in a row (each within 20 us of the last) after which "
                     "switch_yield_backoff sleeps (1-1000)");
REXCVAR_DEFINE_INT32(switch_yield_spin, 0, "Kernel",
                     "Switch (near-exact #26, timing only): the first switch_yield_spin_first yields of a quick run "
                     "spin this many `yield` instructions instead of svcSleepThread(0) (no kernel call; the core is "
                     "not given up). 0: off");
REXCVAR_DEFINE_INT32(switch_yield_spin_first, 4, "Kernel",
                     "Switch: how many yields of a quick run switch_yield_spin replaces (1-16)");
extern "C" thread_local bool g_rex_yield_backoff_exempt;
REXCVAR_DEFINE_BOOL(switch_yield_wake_on_progress, false, "Kernel",
                    "Switch (#34, timing only): switch_yield_backoff's sleep ends early when the title reports progress "
                    "(RexProgressBump: Blur's jobs finishing or being pushed). false: a plain sleep");
#endif

namespace {
std::atomic<uint32_t> g_rex_progress{0};
std::atomic<uint32_t> g_rex_progress_sleepers{0};
}
extern "C" void RexProgressBump() {
  g_rex_progress.fetch_add(1, std::memory_order_release);
#if defined(__SWITCH__)
  if (g_rex_progress_sleepers.load(std::memory_order_seq_cst) != 0) {
    RexSwitchWakeAddress(reinterpret_cast<volatile uint32_t*>(&g_rex_progress), INT32_MAX);
  }
#endif
}

namespace rex::thread {

#if REX_PLATFORM_ANDROID
static void* android_libc_;
static int (*android_pthread_getname_np_)(pthread_t pthread, char* buf, size_t n);

void AndroidInitialize() {
  if (rex::GetAndroidApiLevel() >= 26) {
    android_libc_ = dlopen("libc.so", RTLD_NOW);
    assert_not_null(android_libc_);
    if (android_libc_) {
      android_pthread_getname_np_ = reinterpret_cast<decltype(android_pthread_getname_np_)>(
          dlsym(android_libc_, "pthread_getname_np"));
      assert_not_null(android_pthread_getname_np_);
    }
  }
}

void AndroidShutdown() {
  android_pthread_getname_np_ = nullptr;
  if (android_libc_) {
    dlclose(android_libc_);
    android_libc_ = nullptr;
  }
}
#endif

template <typename _Rep, typename _Period>
inline timespec DurationToTimeSpec(std::chrono::duration<_Rep, _Period> duration) {
  auto nanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(duration);
  auto div = ldiv(nanoseconds.count(), 1000000000L);
  return timespec{div.quot, div.rem};
}

enum class SignalType {
  kThreadSuspend,
  kThreadUserCallback,
#if REX_PLATFORM_ANDROID
  kThreadTerminate,
#endif
  k_Count
};

int GetSystemSignal(SignalType num) {
#if defined(__APPLE__) || defined(__SWITCH__)
  switch (num) {
    case SignalType::kThreadSuspend:
      return SIGUSR1;
    case SignalType::kThreadUserCallback:
      return SIGUSR2;
    default:
      assert_unhandled_case(num);
      return SIGUSR1;
  }
#else
  auto result = SIGRTMIN + static_cast<int>(num);
  assert_true(result < SIGRTMAX);
  return result;
#endif
}

SignalType GetSystemSignalType(int num) {
#if defined(__APPLE__) || defined(__SWITCH__)
  switch (num) {
    case SIGUSR1:
      return SignalType::kThreadSuspend;
    case SIGUSR2:
      return SignalType::kThreadUserCallback;
    default:
      assert_unhandled_case(num);
      return SignalType::kThreadSuspend;
  }
#else
  return static_cast<SignalType>(num - SIGRTMIN);
#endif
}

std::array<std::atomic<bool>, static_cast<size_t>(SignalType::k_Count)> signal_handler_installed =
    {};

static void signal_handler(int signal, siginfo_t* info, void* context);

void install_signal_handler(SignalType type) {
#if defined(__SWITCH__)
  (void)type;
#else
  bool expected = false;
  if (!signal_handler_installed[static_cast<size_t>(type)].compare_exchange_strong(expected,
                                                                                   true)) {
    return;
  }
  struct sigaction action{};
  action.sa_flags = SA_SIGINFO | SA_RESTART;
  action.sa_sigaction = signal_handler;
  sigemptyset(&action.sa_mask);
  if (sigaction(GetSystemSignal(type), &action, nullptr) != 0) {
    signal_handler_installed[static_cast<size_t>(type)] = false;
  }
#endif
}

void EnableAffinityConfiguration() {}

uint32_t current_thread_system_id() {
#if defined(__APPLE__)
  return static_cast<uint32_t>(pthread_mach_thread_np(pthread_self()));
#elif defined(__SWITCH__)
  return RexSwitchCurrentThreadId();
#else
  return static_cast<uint32_t>(syscall(SYS_gettid));
#endif
}

void MaybeYield() {
#if defined(__SWITCH__)
  if (REXCVAR_GET(switch_yield_backoff) && !g_rex_yield_backoff_exempt) {
    thread_local std::chrono::steady_clock::time_point previous{};
    thread_local uint32_t in_a_row = 0;
    const auto now = std::chrono::steady_clock::now();
    in_a_row = now - previous < std::chrono::microseconds(20) ? in_a_row + 1 : 0;
    const int32_t spin = std::clamp(REXCVAR_GET(switch_yield_spin), 0, 100000);
    if (spin && in_a_row >= 1 && in_a_row <= uint32_t(std::clamp(REXCVAR_GET(switch_yield_spin_first), 1, 16))) {
      for (int32_t i = 0; i < spin; ++i) __asm__ __volatile__("yield");
      previous = std::chrono::steady_clock::now();
      __sync_synchronize();
      return;
    }
    if (in_a_row > uint32_t(std::clamp(REXCVAR_GET(switch_yield_backoff_after), 1, 1000))) {
      const long rest_us = std::clamp(REXCVAR_GET(switch_yield_backoff_us), 1, 2000);
      if (REXCVAR_GET(switch_yield_wake_on_progress)) {
        thread_local uint32_t seen = 0;
        const uint32_t now_progress = g_rex_progress.load(std::memory_order_acquire);
        if (now_progress == seen) {
          g_rex_progress_sleepers.fetch_add(1, std::memory_order_seq_cst);
          RexSwitchWaitIfEqual(reinterpret_cast<volatile uint32_t*>(&g_rex_progress), seen, int64_t(rest_us) * 1000);
          g_rex_progress_sleepers.fetch_sub(1, std::memory_order_relaxed);
        } else {
          sched_yield();
        }
        seen = g_rex_progress.load(std::memory_order_acquire);
      } else {
        const timespec rest = {0, rest_us * 1000L};
        nanosleep(&rest, nullptr);
      }
      previous = std::chrono::steady_clock::now() - std::chrono::microseconds(1);
    } else {
      sched_yield();
      previous = std::chrono::steady_clock::now();
    }
    __sync_synchronize();
    return;
  }
#endif
  sched_yield();
  __sync_synchronize();
}

void SyncMemory() {
  __sync_synchronize();
}

void Sleep(std::chrono::microseconds duration) {
  timespec rqtp = DurationToTimeSpec(duration);
  timespec rmtp = {};
  auto p_rqtp = &rqtp;
  auto p_rmtp = &rmtp;
  int ret = 0;
  do {
    ret = nanosleep(p_rqtp, p_rmtp);
    std::swap(p_rqtp, p_rmtp);
  } while (ret == -1 && errno == EINTR);
}

thread_local bool alertable_state_ = false;
bool DispatchCurrentThreadUserCallback();

TlsHandle AllocateTlsHandle() {
  auto key = static_cast<pthread_key_t>(-1);
  auto res = pthread_key_create(&key, nullptr);
  assert_zero(res);
  assert_true(key != static_cast<pthread_key_t>(-1));
  return static_cast<TlsHandle>(key);
}

bool FreeTlsHandle(TlsHandle handle) {
  return pthread_key_delete(static_cast<pthread_key_t>(handle)) == 0;
}

uintptr_t GetTlsValue(TlsHandle handle) {
  return reinterpret_cast<uintptr_t>(pthread_getspecific(static_cast<pthread_key_t>(handle)));
}

bool SetTlsValue(TlsHandle handle, uintptr_t value) {
  return pthread_setspecific(static_cast<pthread_key_t>(handle), reinterpret_cast<void*>(value)) ==
         0;
}

#if defined(__APPLE__)
static sem_t* RexCreateAnonymousSemaphore() {
  static std::atomic<uint64_t> counter{0};
  char name[64];
  std::snprintf(name, sizeof(name), "/rexsusp_%d_%llu", static_cast<int>(getpid()),
                static_cast<unsigned long long>(counter.fetch_add(1, std::memory_order_relaxed)));
  sem_t* sem = sem_open(name, O_CREAT | O_EXCL, 0600, 0);
  if (sem != SEM_FAILED) {
    sem_unlink(name);
  }
  return sem;
}
#endif

struct WakePoint {
  std::mutex m;
  std::condition_variable cv;
  std::atomic<uint64_t> seq{0};

  void Poke() {
    std::lock_guard<std::mutex> lock(m);
    seq.fetch_add(1, std::memory_order_relaxed);
    cv.notify_all();
  }
};


[[gnu::always_inline]] inline void LockConditionMutex(std::unique_lock<std::mutex>& lock) {
  if (lock.try_lock()) [[likely]]
    return;
  static const int32_t tries = REXCVAR_GET(thread_condition_lock_spin);
  for (int32_t i = 0; i < tries; ++i) {
#if defined(__aarch64__)
    __asm__ __volatile__("yield");
#elif defined(__x86_64__)
    __builtin_ia32_pause();
#endif
    if (lock.try_lock())
      return;
  }
  lock.lock();
}

class PosixConditionBase {
 public:
  PosixConditionBase() {
#if REX_PLATFORM_LINUX
    pthread_mutexattr_t attr;
    if (pthread_mutexattr_init(&attr) == 0) {
      if (pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST) == 0) {
        auto native_mutex = static_cast<pthread_mutex_t*>(mutex_.native_handle());
        pthread_mutex_destroy(native_mutex);
        pthread_mutex_init(native_mutex, &attr);
      }
      pthread_mutexattr_destroy(&attr);
    }
#endif
  }

  virtual ~PosixConditionBase() = default;
  virtual bool Signal() = 0;

  void RegisterMulti(WakePoint* wp) {
    std::lock_guard<std::mutex> lock(multi_mutex_);
    multi_waiters_.push_back(wp);
    multi_count_.fetch_add(1, std::memory_order_seq_cst);
  }
  void UnregisterMulti(WakePoint* wp) {
    std::lock_guard<std::mutex> lock(multi_mutex_);
    for (auto it = multi_waiters_.begin(); it != multi_waiters_.end(); ++it) {
      if (*it == wp) {
        multi_waiters_.erase(it);
        break;
      }
    }
    multi_count_.fetch_sub(1, std::memory_order_seq_cst);
  }
  void NotifyMulti() {
    if (multi_count_.load(std::memory_order_seq_cst) == 0) {
      return;
    }
    std::lock_guard<std::mutex> lock(multi_mutex_);
    for (WakePoint* wp : multi_waiters_) {
      wp->Poke();
    }
  }
  uint32_t multi_count() const { return multi_count_.load(std::memory_order_seq_cst); }
  virtual bool ArmWait(uint32_t* armed_gen) {
    (void)armed_gen;
    return false;
  }
  virtual void DisarmWait(uint32_t armed_gen) { (void)armed_gen; }
  virtual WaitResult WaitArmed(std::chrono::milliseconds timeout, const std::atomic<bool>* interrupt,
                               uint32_t armed_gen) {
    (void)armed_gen;
    return Wait(timeout, interrupt);
  }

  virtual void InterruptWaiters() {
    std::lock_guard<std::mutex> lock(mutex_);
    cond_.notify_all();
  }

  virtual WaitResult Wait(std::chrono::milliseconds timeout,
                          const std::atomic<bool>* interrupt = nullptr) {
    if (slow_hooks_) {
      if (TryFastAcquire()) return WaitResult::kSuccess;
      if (timeout.count() == 0 && FastEmpty()) return WaitResult::kTimeout;
    }
    SlowSection slow_section(this);
    bool executed;
    auto predicate = [this, interrupt] {
      return this->signaled() || (interrupt && interrupt->load(std::memory_order_acquire));
    };
#if defined(__SWITCH__)
    const auto deadline = timeout == std::chrono::milliseconds::max()
                              ? std::chrono::steady_clock::time_point::max()
                              : std::chrono::steady_clock::now() + timeout;
    std::unique_lock<std::mutex> lock(mutex_, std::defer_lock);
    if (timeout == std::chrono::milliseconds::max()) {
      lock.lock();
    } else {
      while (!lock.try_lock()) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
          return WaitResult::kTimeout;
        }
        const auto remaining = std::chrono::ceil<std::chrono::microseconds>(deadline - now);
        std::this_thread::sleep_for(std::min(remaining, std::chrono::microseconds(100)));
      }
    }
#elif REX_PLATFORM_LINUX
    auto native_mutex = static_cast<pthread_mutex_t*>(mutex_.native_handle());
    int lock_result = pthread_mutex_lock(native_mutex);
    if (lock_result == EOWNERDEAD) {
      pthread_mutex_consistent(native_mutex);
    } else if (lock_result != 0) {
      return WaitResult::kFailed;
    }
    std::unique_lock<std::mutex> lock(mutex_, std::adopt_lock);
#else
    std::unique_lock<std::mutex> lock(mutex_, std::defer_lock);
    LockConditionMutex(lock);
#endif
    if (predicate()) {
      executed = true;
    } else {
      if (MutantLockfree())
        __atomic_fetch_add(&cond_waiters_, 1u, __ATOMIC_SEQ_CST);
      else
        ++cond_waiters_;
      if (timeout == std::chrono::milliseconds::max()) {
        cond_.wait(lock, predicate);
        executed = true;
      } else {
#if defined(__SWITCH__)
        executed = cond_.wait_until(lock, deadline, predicate);
#else
        executed = cond_.wait_for(lock, timeout, predicate);
#endif
      }
      if (MutantLockfree())
        __atomic_fetch_sub(&cond_waiters_, 1u, __ATOMIC_SEQ_CST);
      else
        --cond_waiters_;
    }
    if (executed) {
      if (interrupt && !signaled()) {
        return WaitResult::kTimeout;
      }
      post_execution();
      return WaitResult::kSuccess;
    } else {
      return WaitResult::kTimeout;
    }
  }

  static std::pair<WaitResult, size_t> WaitMultiple(PosixConditionBase* const* handles, size_t count,
                                                    bool wait_all,
                                                    std::chrono::milliseconds timeout,
                                                    WakePoint* wake = nullptr,
                                                    const std::atomic<bool>* interrupt = nullptr) {
    assert_true(count != 0);

    if (count == 1) {
      auto result = handles[0]->Wait(timeout, interrupt);
      return std::make_pair(result, 0);
    }

    auto start_time = std::chrono::steady_clock::now();
    auto end_time = (timeout == std::chrono::milliseconds::max())
                        ? std::chrono::steady_clock::time_point::max()
                        : start_time + timeout;

    struct MultiRegistration {
      PosixConditionBase* const* handles;
      size_t count;
      WakePoint* wake;
      MultiRegistration(PosixConditionBase* const* h, size_t n, WakePoint* w) : handles(h), count(n), wake(w) {
        if (wake) {
          for (size_t i = 0; i < count; ++i) handles[i]->RegisterMulti(wake);
        }
      }
      ~MultiRegistration() {
        if (wake) {
          for (size_t i = 0; i < count; ++i) handles[i]->UnregisterMulti(wake);
        }
      }
    } registration(handles, count, wake);
    struct MultiSlowSections {
      PosixConditionBase* const* handles;
      size_t count;
      MultiSlowSections(PosixConditionBase* const* h, size_t n) : handles(h), count(n) {
        for (size_t i = 0; i < count; ++i) {
          if (handles[i]->slow_hooks_) handles[i]->SlowEnter();
        }
      }
      ~MultiSlowSections() {
        for (size_t i = 0; i < count; ++i) {
          if (handles[i]->slow_hooks_) handles[i]->SlowLeave();
        }
      }
    } slow_sections(handles, count);
    const auto safety = std::chrono::milliseconds(std::max(1, REXCVAR_GET(thread_multiwait_safety_ms)));

    thread_local std::vector<std::unique_lock<std::mutex>> thread_locks;
    auto& locks = thread_locks;
    struct LocksReleased {
      std::vector<std::unique_lock<std::mutex>>& list;
      ~LocksReleased() { list.clear(); }
    } locks_released{locks};
    locks.clear();
    locks.reserve(count);
    while (true) {
      const uint64_t seen = wake ? wake->seq.load(std::memory_order_acquire) : 0;
      size_t first_signaled = std::numeric_limits<size_t>::max();
      bool condition_met = false;
      bool all_locked = true;

      for (size_t i = 0; i < count; ++i) {
#if REX_PLATFORM_LINUX
        auto native_mutex = static_cast<pthread_mutex_t*>(handles[i]->mutex_.native_handle());
        int result = pthread_mutex_trylock(native_mutex);
        if (result == 0 || result == EOWNERDEAD) {
          if (result == EOWNERDEAD) {
            pthread_mutex_consistent(native_mutex);
          }
          locks.emplace_back(handles[i]->mutex_, std::adopt_lock);
        } else {
          all_locked = false;
          break;
        }
#else
        locks.emplace_back(handles[i]->mutex_, std::try_to_lock);
        if (!locks.back().owns_lock()) {
          all_locked = false;
          break;
        }
#endif
      }

      if (!all_locked) {
        locks.clear();
        const auto now = std::chrono::steady_clock::now();
        if (now >= end_time) {
          return std::make_pair<WaitResult, size_t>(WaitResult::kTimeout, 0);
        }
#if defined(__SWITCH__)
        const auto pause = timeout == std::chrono::milliseconds::max()
                               ? std::chrono::microseconds(100)
                               : std::min(std::chrono::ceil<std::chrono::microseconds>(end_time - now),
                                          std::chrono::microseconds(100));
        std::this_thread::sleep_for(pause);
#else
        std::this_thread::yield();
#endif
        continue;
      }

      if (wait_all) {
        bool all_signaled = true;
        for (size_t i = 0; i < count; ++i) {
          if (!handles[i]->signaled()) {
            all_signaled = false;
            break;
          }
          if (first_signaled == std::numeric_limits<size_t>::max()) {
            first_signaled = i;
          }
        }
        condition_met = all_signaled;
      } else {
        for (size_t i = 0; i < count; ++i) {
          if (handles[i]->signaled()) {
            first_signaled = i;
            condition_met = true;
            break;
          }
        }
      }

      if (condition_met) {
        if (wait_all) {
          for (size_t i = 0; i < count; ++i) {
            handles[i]->post_execution();
          }
        } else {
          handles[first_signaled]->post_execution();
        }
        return std::make_pair(WaitResult::kSuccess, first_signaled);
      }

      locks.clear();

      auto now = std::chrono::steady_clock::now();
      if (now >= end_time) {
        return std::make_pair<WaitResult, size_t>(WaitResult::kTimeout, 0);
      }

      if (wake) {
        if (interrupt && interrupt->load(std::memory_order_acquire)) {
          return std::make_pair<WaitResult, size_t>(WaitResult::kTimeout, 0);
        }
        auto wake_deadline = now + safety;
        if (end_time < wake_deadline) {
          wake_deadline = end_time;
        }
        REX_SYS_COUNT(rex::syscount::kMultiBlock, 1);
        std::unique_lock<std::mutex> park(wake->m);
        const bool woke = wake->cv.wait_until(park, wake_deadline, [&] {
          return wake->seq.load(std::memory_order_relaxed) != seen ||
                 (interrupt && interrupt->load(std::memory_order_acquire));
        });
        park.unlock();
        if (woke) {
          if (interrupt && interrupt->load(std::memory_order_acquire)) {
            return std::make_pair<WaitResult, size_t>(WaitResult::kTimeout, 0);
          }
          REX_SYS_COUNT(rex::syscount::kMultiWake, 1);
        } else if (std::chrono::steady_clock::now() < end_time) {
          REX_SYS_COUNT(rex::syscount::kMultiSafety, 1);
        }
        continue;
      }

      REX_SYS_COUNT(rex::syscount::kMultiPoll, 1);
      if (timeout == std::chrono::milliseconds::max()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      } else {
        auto remaining = std::chrono::duration_cast<std::chrono::microseconds>(end_time - now);
        auto sleep_time = std::min(remaining, std::chrono::microseconds(1000));
        std::this_thread::sleep_for(sleep_time);
      }
    }
  }

  virtual void* native_handle() const {
    return const_cast<std::condition_variable&>(cond_).native_handle();
  }

 protected:
  inline virtual bool signaled() const = 0;
  inline virtual void post_execution() = 0;
  bool slow_hooks_ = false;
  virtual void SlowEnter() {}
  virtual void SlowLeave() {}
  virtual bool TryFastAcquire() { return false; }
  virtual bool FastEmpty() const { return false; }
  struct SlowSection {
    PosixConditionBase* c;
    explicit SlowSection(PosixConditionBase* cond) : c(cond->slow_hooks_ ? cond : nullptr) {
      if (c) c->SlowEnter();
    }
    ~SlowSection() {
      if (c) c->SlowLeave();
    }
    SlowSection(const SlowSection&) = delete;
    SlowSection& operator=(const SlowSection&) = delete;
  };
  void WakeWaiters(uint32_t waiters) {
    static std::atomic<int8_t> skip_idle_latch{0};
    const bool skip_idle = ::rex::LatchedFlag(skip_idle_latch, [&] { return bool(REXCVAR_GET(thread_signal_skip_idle)); });
    if (waiters != 0 || !skip_idle) {
      cond_.notify_all();
    } else {
      REX_SYS_COUNT(rex::syscount::kSignalIdle, 1);
    }
  }
  std::condition_variable cond_;
  std::mutex mutex_;
  uint32_t cond_waiters_ = 0;

 private:
  std::mutex multi_mutex_;
  std::vector<WakePoint*> multi_waiters_;
  std::atomic<uint32_t> multi_count_{0};
};

template <typename T>
class PosixCondition {};

template <>
class PosixCondition<Event> : public PosixConditionBase {
 public:
  PosixCondition(bool manual_reset, bool initial_state)
      : signal_(initial_state), manual_reset_(manual_reset) {
#if defined(__SWITCH__)
    address_.SetStrict(AddressWaitOn() && EventPulseExact());
#endif
  }
  virtual ~PosixCondition() = default;

  bool Signal() override {
#if defined(__SWITCH__)
    if (AddressWaitOn()) {
      int32_t wake;
      {
        auto lock = std::unique_lock<std::mutex>(mutex_, std::defer_lock);
        LockConditionMutex(lock);
        wake = address_.SetLocked(manual_reset_, signal_);
      }
      if (wake) {
        address_.Wake(wake);
      } else {
        REX_SYS_COUNT(rex::syscount::kSignalIdle, 1);
      }
      NotifyMulti();
      return true;
    }
#endif
    uint32_t waiters;
    {
      auto lock = std::unique_lock<std::mutex>(mutex_, std::defer_lock);
      LockConditionMutex(lock);
      signal_ = true;
      waiters = cond_waiters_;
    }
    WakeWaiters(waiters);
    NotifyMulti();
    return true;
  }

  void Reset() {
    auto lock = std::unique_lock<std::mutex>(mutex_, std::defer_lock);
    LockConditionMutex(lock);
    signal_ = false;
  }

  bool PulseExact() {
#if defined(__SWITCH__)
    if (!AddressWaitOn() || !EventPulseExact() || multi_count() != 0) {
      return false;
    }
    int32_t wake;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      wake = address_.PulseLocked(manual_reset_);
    }
    if (wake) {
      address_.Wake(wake);
    } else {
      REX_SYS_COUNT(rex::syscount::kSignalIdle, 1);
    }
    return true;
#else
    return false;
#endif
  }

#if defined(__SWITCH__)
  WaitResult Wait(std::chrono::milliseconds timeout, const std::atomic<bool>* interrupt = nullptr) override {
    return AddressWait(timeout, interrupt, false, 0);
  }

  bool ArmWait(uint32_t* armed_gen) override {
    if (!AddressWaitOn() || !EventPulseExact()) {
      return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    *armed_gen = address_.ArmLocked();
    return true;
  }
  void DisarmWait(uint32_t armed_gen) override {
    bool set;
    int32_t wake;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      set = address_.DisarmLocked(manual_reset_, signal_, armed_gen, &wake);
    }
    if (wake) {
      address_.Wake(wake);
    }
    if (set) {
      NotifyMulti();
    }
  }
  WaitResult WaitArmed(std::chrono::milliseconds timeout, const std::atomic<bool>* interrupt,
                       uint32_t armed_gen) override {
    return AddressWait(timeout, interrupt, true, armed_gen);
  }

  WaitResult AddressWait(std::chrono::milliseconds timeout, const std::atomic<bool>* interrupt, bool armed,
                         uint32_t armed_gen) {
    if (!AddressWaitOn()) {
      return PosixConditionBase::Wait(timeout, interrupt);
    }
    static std::atomic<int64_t> spin_latch{std::numeric_limits<int64_t>::min()};
    const int32_t spin = int32_t(::rex::LatchedInt(spin_latch, [&] { return int32_t(REXCVAR_GET(thread_event_spin)); }));
    if (spin > 0 && timeout.count() != 0 && !armed) {
      for (int32_t i = 0; i < spin && !__atomic_load_n(&signal_, __ATOMIC_ACQUIRE); ++i) {
#if defined(__aarch64__)
        asm volatile("yield" ::: "memory");
#endif
      }
    }
    const bool infinite = timeout == std::chrono::milliseconds::max();
    const auto deadline = infinite ? std::chrono::steady_clock::time_point::max()
                                   : std::chrono::steady_clock::now() + timeout;
    std::unique_lock<std::mutex> lock(mutex_, std::defer_lock);
    if (infinite || armed) {
      lock.lock();
    } else {
      while (!lock.try_lock()) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
          return WaitResult::kTimeout;
        }
        const auto remaining = std::chrono::ceil<std::chrono::microseconds>(deadline - now);
        std::this_thread::sleep_for(std::min(remaining, std::chrono::microseconds(100)));
      }
    }
    if (armed && address_.TakeGrantLocked(armed_gen)) {
      return WaitResult::kSuccess;
    }
    if (signal_) {
      if (armed) address_.LeaveLocked();
      post_execution();
      return WaitResult::kSuccess;
    }
    if (interrupt && interrupt->load(std::memory_order_acquire)) {
      if (armed) address_.LeaveLocked();
      return WaitResult::kTimeout;
    }
    if (!infinite && std::chrono::steady_clock::now() >= deadline) {
      if (armed) address_.LeaveLocked();
      return WaitResult::kTimeout;
    }
    constexpr int64_t kSafetyNs = 100'000'000;
    bool late_grant = false;
    switch (address_.Block(lock, signal_, interrupt, infinite, deadline, kSafetyNs, armed, armed_gen, &late_grant)) {
      case detail::AddressWaitResult::kSignaled:
        post_execution();
        return WaitResult::kSuccess;
      case detail::AddressWaitResult::kGranted:
        if (late_grant) REX_SYS_SWITCH_COUNT(rex::syscount::kSwitchLateGrant, 1);
        return WaitResult::kSuccess;
      default:
        return WaitResult::kTimeout;
    }
  }

  void InterruptWaiters() override {
    if (!AddressWaitOn()) {
      PosixConditionBase::InterruptWaiters();
      return;
    }
    int32_t wake;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      wake = address_.InterruptLocked();
    }
    if (wake) {
      address_.Wake(wake);
    }
  }
#endif

 private:
#if defined(__SWITCH__)
  static bool AddressWaitOn() {
    static std::atomic<int8_t> on_latch{0};
    const bool on = ::rex::LatchedFlag(on_latch, [&] { return bool(REXCVAR_GET(thread_event_address_wait)); });
    return on;
  }
  struct HorizonArbiter {
    static bool WaitIfEqual(std::atomic<uint32_t>* word, uint32_t value, int64_t ns) {
      return RexSwitchWaitIfEqual(reinterpret_cast<volatile uint32_t*>(word), value, ns);
    }
    static void Wake(std::atomic<uint32_t>* word, int32_t count) {
      RexSwitchWakeAddress(reinterpret_cast<volatile uint32_t*>(word), count);
    }
  };
  detail::AddressEventCore<HorizonArbiter> address_;
#endif
  inline bool signaled() const override { return signal_; }
  inline void post_execution() override {
    if (!manual_reset_) {
      signal_ = false;
    }
  }
  bool signal_;
  const bool manual_reset_;
};

template <>
class PosixCondition<Semaphore> : public PosixConditionBase {
 public:
  PosixCondition(uint32_t initial_count, uint32_t maximum_count)
      : count_(initial_count), maximum_count_(maximum_count), word_(initial_count, maximum_count) {
#if defined(__SWITCH__)
    has_count_ = initial_count > 0;
    fast_ = REXCVAR_GET(thread_semaphore_fast) && !AddressWaitOn() && maximum_count <= SemaphoreWord::kMost;
#else
    fast_ = REXCVAR_GET(thread_semaphore_fast) && maximum_count <= SemaphoreWord::kMost;
#endif
    slow_hooks_ = fast_;
  }

  bool Signal() override { return Release(1, nullptr); }

  SemaphoreWord* fast_word() { return fast_ ? &word_ : nullptr; }

  bool Release(uint32_t release_count, int* out_previous_count) {
    if (fast_) return FastRelease(release_count, out_previous_count);
#if defined(__SWITCH__)
    if (AddressWaitOn()) {
      int32_t wake = 0;
      {
        auto lock = std::unique_lock<std::mutex>(mutex_, std::defer_lock);
        LockConditionMutex(lock);
        if (release_count > maximum_count_ - count_) {
          return false;
        }
        if (out_previous_count) {
          *out_previous_count = count_;
        }
        for (uint32_t i = 0; i < release_count; ++i) {
          bool to_count = false;
          wake += address_.SetLocked(false, to_count);
          if (to_count) ++count_;
        }
        has_count_ = count_ > 0;
      }
      if (wake) {
        address_.Wake(wake);
      } else {
        REX_SYS_COUNT(rex::syscount::kSignalIdle, 1);
      }
      NotifyMulti();
      return true;
    }
#endif
    auto lock = std::unique_lock<std::mutex>(mutex_, std::defer_lock);
    LockConditionMutex(lock);
    if (release_count > maximum_count_ - count_) {
      return false;
    }
    if (out_previous_count) {
      *out_previous_count = count_;
    }
    count_ += release_count;
    const uint32_t waiters = cond_waiters_;
    lock.unlock();
    WakeFor(release_count, waiters);
    NotifyMulti();
    return true;
  }

#if defined(__SWITCH__)
  WaitResult Wait(std::chrono::milliseconds timeout, const std::atomic<bool>* interrupt = nullptr) override {
    if (!AddressWaitOn()) {
      return PosixConditionBase::Wait(timeout, interrupt);
    }
    const bool infinite = timeout == std::chrono::milliseconds::max();
    const auto deadline = infinite ? std::chrono::steady_clock::time_point::max()
                                   : std::chrono::steady_clock::now() + timeout;
    std::unique_lock<std::mutex> lock(mutex_, std::defer_lock);
    if (infinite) {
      lock.lock();
    } else {
      while (!lock.try_lock()) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
          return WaitResult::kTimeout;
        }
        const auto remaining = std::chrono::ceil<std::chrono::microseconds>(deadline - now);
        std::this_thread::sleep_for(std::min(remaining, std::chrono::microseconds(100)));
      }
    }
    if (count_ > 0) {
      post_execution();
      return WaitResult::kSuccess;
    }
    if (interrupt && interrupt->load(std::memory_order_acquire)) {
      return WaitResult::kTimeout;
    }
    if (!infinite && std::chrono::steady_clock::now() >= deadline) {
      return WaitResult::kTimeout;
    }
    constexpr int64_t kSafetyNs = 100'000'000;
    switch (address_.Block(lock, has_count_, interrupt, infinite, deadline, kSafetyNs)) {
      case detail::AddressWaitResult::kSignaled:
        post_execution();
        return WaitResult::kSuccess;
      case detail::AddressWaitResult::kGranted:
        return WaitResult::kSuccess;
      default:
        return WaitResult::kTimeout;
    }
  }

  void InterruptWaiters() override {
    if (!AddressWaitOn()) {
      PosixConditionBase::InterruptWaiters();
      return;
    }
    int32_t wake;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      wake = address_.InterruptLocked();
    }
    if (wake) {
      address_.Wake(wake);
    }
  }
#endif

 private:
  void SlowEnter() override { word_.Enter(); }
  void SlowLeave() override { word_.Leave(); }
  bool TryFastAcquire() override { return word_.TryTake(); }
  bool FastEmpty() const override { return word_.Empty(); }
  bool FastRelease(uint32_t release_count, int* out_previous_count) {
    switch (word_.TryGive(release_count, out_previous_count)) {
      case SemaphoreWord::Give::kDone:
        REX_SYS_COUNT(rex::syscount::kSignalIdle, 1);
        return true;
      case SemaphoreWord::Give::kLimit:
        return false;
      case SemaphoreWord::Give::kSlow:
        break;
    }
    uint32_t waiters;
    {
      auto lock = std::unique_lock<std::mutex>(mutex_, std::defer_lock);
      LockConditionMutex(lock);
      if (!word_.GiveLocked(release_count, out_previous_count)) return false;
      waiters = cond_waiters_;
    }
    WakeFor(release_count, waiters);
    NotifyMulti();
    return true;
  }
  void WakeFor(uint32_t release_count, uint32_t waiters) {
    static std::atomic<int8_t> wake_one_latch{0};
    const bool wake_one = ::rex::LatchedFlag(wake_one_latch, [&] { return bool(REXCVAR_GET(thread_semaphore_wake_one)); });
    if (wake_one && waiters != 0) {
      for (uint32_t i = 0, n = std::min(release_count, waiters); i < n; ++i) {
        cond_.notify_one();
      }
    } else {
      WakeWaiters(waiters);
    }
  }
  inline bool signaled() const override { return fast_ ? word_.Count() > 0 : count_ > 0; }
  inline void post_execution() override {
    if (fast_)
      count_ = word_.TakeLocked();
    else
      count_--;
#if defined(__SWITCH__)
    has_count_ = count_ > 0;
    if (AddressWaitOn()) {
      return;
    }
#endif
    static std::atomic<int8_t> wake_one_latch{0};
    const bool wake_one = ::rex::LatchedFlag(wake_one_latch, [&] { return bool(REXCVAR_GET(thread_semaphore_wake_one)); });
    if (wake_one) {
      if (count_ > 0 && cond_waiters_ > 0) {
        cond_.notify_one();
      }
      return;
    }
    WakeWaiters(cond_waiters_);
  }
#if defined(__SWITCH__)
  static bool AddressWaitOn() {
    static std::atomic<int8_t> on_latch{0};
    const bool on = ::rex::LatchedFlag(on_latch, [&] { return bool(REXCVAR_GET(thread_event_address_wait) && REXCVAR_GET(thread_semaphore_address_wait)); });
    return on;
  }
  struct HorizonArbiter {
    static bool WaitIfEqual(std::atomic<uint32_t>* word, uint32_t value, int64_t ns) {
      return RexSwitchWaitIfEqual(reinterpret_cast<volatile uint32_t*>(word), value, ns);
    }
    static void Wake(std::atomic<uint32_t>* word, int32_t count) {
      RexSwitchWakeAddress(reinterpret_cast<volatile uint32_t*>(word), count);
    }
  };
  detail::AddressEventCore<HorizonArbiter> address_;
  bool has_count_ = false;
#endif
  uint32_t count_;
  const uint32_t maximum_count_;
  bool fast_ = false;
  SemaphoreWord word_;
};

template <>
class PosixCondition<Mutant> : public PosixConditionBase {
 public:
  explicit PosixCondition(bool initial_owner) : count_(0), fast_(MutantAcquireFast()) {
    slow_hooks_ = fast_;
    if (initial_owner) {
      if (fast_) {
        fast_count_.store(1, std::memory_order_relaxed);
        state_.store(ThreadKey(), std::memory_order_seq_cst);
        return;
      }
      count_ = 1;
      owner_ = std::this_thread::get_id();
    }
  }

  bool Signal() override { return Release(); }

  bool Release() {
    if (fast_) {
      return FastRelease();
    }
    if (MutantLockfree()) {
      if (owner_ == std::this_thread::get_id() && __atomic_load_n(&count_, __ATOMIC_RELAXED) > 0) {
        if (__atomic_fetch_sub(&count_, 1u, __ATOMIC_SEQ_CST) == 1) {
          static std::atomic<int8_t> skip_idle_latch{0};
          const bool skip_idle = ::rex::LatchedFlag(skip_idle_latch, [&] { return bool(REXCVAR_GET(thread_signal_skip_idle)); });
          if (__atomic_load_n(&cond_waiters_, __ATOMIC_SEQ_CST) != 0 || !skip_idle) {
            { std::lock_guard<std::mutex> lock(mutex_); }
            cond_.notify_all();
          } else {
            REX_SYS_COUNT(rex::syscount::kSignalIdle, 1);
          }
          NotifyMulti();
        }
        return true;
      }
      return false;
    }
    if (owner_ == std::this_thread::get_id() && count_ > 0) {
      bool released = false;
      {
        auto lock = std::unique_lock<std::mutex>(mutex_, std::defer_lock);
        LockConditionMutex(lock);
        --count_;
        released = count_ == 0;
      }
      if (released) {
        cond_.notify_all();
        NotifyMulti();
      }
      return true;
    }
    return false;
  }

  void* native_handle() const override { return const_cast<std::mutex&>(mutex_).native_handle(); }

 private:
  inline bool signaled() const override {
    if (fast_) {
      const uint64_t owner = state_.load(std::memory_order_seq_cst) & kOwnerMask;
      return owner == 0 || owner == ThreadKey();
    }
    if (MutantLockfree())
      return __atomic_load_n(&count_, __ATOMIC_SEQ_CST) == 0 || owner_ == std::this_thread::get_id();
    return count_ == 0 || owner_ == std::this_thread::get_id();
  }
  inline void post_execution() override {
    if (fast_) {
      const uint64_t me = ThreadKey();
      uint64_t s = state_.load(std::memory_order_relaxed);
      if ((s & kOwnerMask) == me) {
        fast_count_.fetch_add(1, std::memory_order_relaxed);
        return;
      }
      assert_true((s & kOwnerMask) == 0);
      while (!state_.compare_exchange_weak(s, (s & ~kOwnerMask) | me, std::memory_order_acq_rel,
                                           std::memory_order_relaxed)) {
      }
      fast_count_.store(1, std::memory_order_relaxed);
      return;
    }
    if (MutantLockfree())
      __atomic_fetch_add(&count_, 1u, __ATOMIC_SEQ_CST);
    else
      count_++;
    owner_ = std::this_thread::get_id();
  }

  static constexpr uint64_t kOwnerMask = 0xFFFFFFFFull;
  static constexpr uint64_t kSlowOne = 1ull << 32;
  static uint64_t ThreadKey() {
    static std::atomic<uint32_t> next{1};
    thread_local uint32_t key = 0;
    if (key == 0) [[unlikely]] {
      uint32_t k = next.fetch_add(1, std::memory_order_relaxed);
      while (k == 0) k = next.fetch_add(1, std::memory_order_relaxed);
      key = k;
    }
    return key;
  }
  void SlowEnter() override { state_.fetch_add(kSlowOne, std::memory_order_seq_cst); }
  void SlowLeave() override { state_.fetch_sub(kSlowOne, std::memory_order_seq_cst); }
  bool TryFastAcquire() override {
    const uint64_t me = ThreadKey();
    uint64_t s = state_.load(std::memory_order_relaxed);
    if ((s & kOwnerMask) == me) {
      if (fast_count_.load(std::memory_order_relaxed) == 0) {
        return false;
      }
      fast_count_.fetch_add(1, std::memory_order_relaxed);
      return true;
    }
    if (s == 0 && state_.compare_exchange_strong(s, me, std::memory_order_acquire, std::memory_order_relaxed)) {
      fast_count_.store(1, std::memory_order_relaxed);
      return true;
    }
    return false;
  }
  bool FastRelease() {
    const uint64_t me = ThreadKey();
    if ((state_.load(std::memory_order_relaxed) & kOwnerMask) != me) {
      return false;
    }
    const uint32_t count = fast_count_.load(std::memory_order_relaxed);
    if (count == 0) {
      return false;
    }
    if (count > 1) {
      fast_count_.store(count - 1, std::memory_order_relaxed);
      return true;
    }
    fast_count_.store(0, std::memory_order_relaxed);
    if (!MutantLockfree()) {
      {
        std::lock_guard<std::mutex> lock(mutex_);
        state_.fetch_and(~kOwnerMask, std::memory_order_seq_cst);
      }
      cond_.notify_all();
      NotifyMulti();
      return true;
    }
    const uint64_t prev = state_.fetch_and(~kOwnerMask, std::memory_order_seq_cst);
    if ((prev >> 32) != 0) {
      uint32_t waiters;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        waiters = cond_waiters_;
      }
      WakeWaiters(waiters);
    } else {
      REX_SYS_COUNT(rex::syscount::kSignalIdle, 1);
    }
    NotifyMulti();
    return true;
  }

  uint32_t count_;
  std::thread::id owner_;
  const bool fast_;
  std::atomic<uint64_t> state_{0};
  std::atomic<uint32_t> fast_count_{0};
};

template <>
class PosixCondition<Timer> : public PosixConditionBase {
 public:
  explicit PosixCondition(bool manual_reset)
      : callback_(nullptr), signal_(false), manual_reset_(manual_reset) {}

  virtual ~PosixCondition() { Cancel(); }

  bool Signal() override {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      signal_ = true;
    }
    cond_.notify_all();
    NotifyMulti();
    return true;
  }

  void SetOnce(std::chrono::steady_clock::time_point due_time, std::function<void()> opt_callback) {
    Cancel();

    std::lock_guard<std::mutex> lock(mutex_);

    callback_ = std::move(opt_callback);
    signal_ = false;
    wait_item_ = QueueTimerOnce(&CompletionRoutine, this, due_time);
  }

  void SetRepeating(std::chrono::steady_clock::time_point due_time,
                    std::chrono::milliseconds period, std::function<void()> opt_callback) {
    Cancel();

    std::lock_guard<std::mutex> lock(mutex_);

    callback_ = std::move(opt_callback);
    signal_ = false;
    wait_item_ = QueueTimerRecurring(&CompletionRoutine, this, due_time, period);
  }

  void Cancel() {
    if (auto wait_item = wait_item_.lock()) {
      wait_item->Disarm();
    }
  }

  void* native_handle() const override {
    assert_always();
    return nullptr;
  }

 private:
  static void CompletionRoutine(void* userdata) {
    assert_not_null(userdata);
    auto timer = reinterpret_cast<PosixCondition<Timer>*>(userdata);
    timer->Signal();
    std::function<void()> callback;
    {
      std::lock_guard<std::mutex> lock(timer->mutex_);
      callback = timer->callback_;
    }
    if (callback) {
      callback();
    }
  }

 private:
  inline bool signaled() const override { return signal_; }
  inline void post_execution() override {
    if (!manual_reset_) {
      signal_ = false;
    }
  }
  std::weak_ptr<TimerQueueWaitItem> wait_item_;
  std::function<void()> callback_;
  bool signal_;
  const bool manual_reset_;
};

struct ThreadStartData {
  std::function<void()> start_routine;
  bool create_suspended;
  Thread* thread_obj;
};

#if defined(__SWITCH__)
namespace switch_reaper {
struct Item {
  pthread_t thread;
  std::chrono::steady_clock::time_point due;
  void* stack;
  size_t stack_bytes;
};
std::mutex g_mutex;
std::condition_variable g_cv;
std::deque<Item> g_queue;
bool g_started = false;
std::atomic<uint64_t> g_reaped{0};
std::condition_variable g_drained;
bool g_joining = false;

constexpr size_t kPoolMinStack = size_t(8) << 20;
constexpr size_t kPoolMaxBlocks = 64;
size_t PoolBlocks() {
  static const size_t blocks = size_t(std::clamp<int32_t>(REXCVAR_GET(switch_thread_stack_pool), 4, 64));
  return blocks;
}
size_t PoolMaxBytes() { return PoolBlocks() * (size_t(20) << 20); }
struct Stack {
  void* base;
  size_t bytes;
};
std::array<Stack, kPoolMaxBlocks> g_pool{};
size_t g_pool_count = 0;
size_t g_pool_bytes = 0;
std::atomic<uint64_t> g_stacks_new{0};
std::atomic<uint64_t> g_stacks_reused{0};
std::atomic<uint64_t> g_early_joins{0};
std::atomic<uint64_t> g_stacks_live{0};
std::atomic<uint64_t> g_stacks_peak{0};

extern "C" char __tls_start[];
extern "C" char __tls_end[];
extern "C" __attribute__((visibility("default"))) size_t __tls_align;

size_t LibnxStackOverhead() {
  const size_t tls = (static_cast<size_t>(__tls_end - __tls_start) + 0xF) & ~size_t(0xF);
  const size_t reent = (sizeof(struct _reent) + 0xF) & ~size_t(0xF);
  const size_t align = std::max<size_t>(__tls_align, 2 * sizeof(void*));
  return ((tls + reent + align - 1) & ~(align - 1)) + 0x30;
}

size_t PooledStackBytes(size_t stack_size) {
  static const size_t overhead = LibnxStackOverhead();
  static const size_t min_stack =
      std::min(kPoolMinStack, size_t(std::max<int32_t>(2, REXCVAR_GET(switch_guest_stack_mb))) << 20);
  if (stack_size < min_stack || overhead > min_stack) {
    return 0;
  }
  return (stack_size + overhead + 0xFFF) & ~size_t(0xFFF);
}

void* PopPooledLocked(size_t bytes) {
  for (size_t i = g_pool_count; i-- > 0;) {
    if (g_pool[i].bytes == bytes) {
      void* const base = g_pool[i].base;
      g_pool[i] = g_pool[--g_pool_count];
      g_pool_bytes -= bytes;
      return base;
    }
  }
  return nullptr;
}

void NoteStackTaken() {
  const uint64_t live = g_stacks_live.fetch_add(1, std::memory_order_relaxed) + 1;
  uint64_t peak = g_stacks_peak.load(std::memory_order_relaxed);
  while (live > peak && !g_stacks_peak.compare_exchange_weak(peak, live, std::memory_order_relaxed)) {
  }
}

void* TakeStack(size_t bytes) {
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (void* const base = PopPooledLocked(bytes)) {
      g_stacks_reused.fetch_add(1, std::memory_order_relaxed);
      NoteStackTaken();
      return base;
    }
  }
  void* const base = memalign(0x1000, bytes);
  if (base != nullptr) {
    g_stacks_new.fetch_add(1, std::memory_order_relaxed);
    NoteStackTaken();
  }
  return base;
}

void GiveStack(void* base, size_t bytes) {
  if (base == nullptr) {
    return;
  }
  g_stacks_live.fetch_sub(1, std::memory_order_relaxed);
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_pool_count < PoolBlocks() && g_pool_bytes + bytes <= PoolMaxBytes()) {
      g_pool[g_pool_count++] = {base, bytes};
      g_pool_bytes += bytes;
      g_drained.notify_all();
      return;
    }
  }
  free(base);
}

size_t ReleaseSpareStacks() {
  Stack spare[kPoolMaxBlocks];
  size_t count = 0, bytes = 0;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    count = g_pool_count;
    for (size_t i = 0; i < count; ++i) spare[i] = g_pool[i];
    bytes = g_pool_bytes;
    g_pool_count = 0;
    g_pool_bytes = 0;
  }
  for (size_t i = 0; i < count; ++i) free(spare[i].base);
  return bytes;
}

void* Loop(void*) {
  std::unique_lock<std::mutex> lock(g_mutex);
  for (;;) {
    if (g_queue.empty()) {
      g_cv.wait(lock);
      continue;
    }
    const auto due = g_queue.front().due;
    if (std::chrono::steady_clock::now() < due) {
      g_cv.wait_until(lock, due);
      continue;
    }
    const Item item = g_queue.front();
    g_queue.pop_front();
    g_joining = true;
    lock.unlock();
    pthread_join(item.thread, nullptr);
    GiveStack(item.stack, item.stack_bytes);
    const uint64_t reaped = g_reaped.fetch_add(1, std::memory_order_relaxed) + 1;
    if (reaped <= 4 || reaped % 16 == 0) {
      size_t kept = 0;
      size_t kept_bytes = 0;
      {
        std::lock_guard<std::mutex> pool_lock(g_mutex);
        kept = g_pool_count;
        kept_bytes = g_pool_bytes;
      }
      REXSYS_INFO("[threads] {} finished host threads released (kernel slot and stack); stacks: {} from the heap, "
                  "{} reused, {} kept ({} MB, at most {}), {} at most in use at once; {} creations helped by "
                  "joining finished threads early",
                  reaped, g_stacks_new.load(std::memory_order_relaxed),
                  g_stacks_reused.load(std::memory_order_relaxed), kept, kept_bytes >> 20, PoolBlocks(),
                  g_stacks_peak.load(std::memory_order_relaxed), g_early_joins.load(std::memory_order_relaxed));
    }
    lock.lock();
    g_joining = false;
    g_drained.notify_all();
  }
  return nullptr;
}

size_t Pending() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return g_queue.size() + (g_joining ? 1 : 0);
}

bool WaitDrained(std::chrono::milliseconds timeout) {
  std::unique_lock<std::mutex> lock(g_mutex);
  return g_drained.wait_for(lock, timeout, [] { return g_queue.empty() && !g_joining; });
}

void* JoinFinishedNow(size_t bytes, std::chrono::milliseconds timeout, size_t* pending) {
  std::unique_lock<std::mutex> lock(g_mutex);
  *pending = g_queue.size() + (g_joining ? 1 : 0);
  const auto now = std::chrono::steady_clock::now();
  for (Item& item : g_queue) {
    item.due = std::min(item.due, now);
  }
  g_cv.notify_one();
  void* stack = nullptr;
  g_drained.wait_for(lock, timeout, [&] {
    stack = bytes != 0 ? PopPooledLocked(bytes) : nullptr;
    return stack != nullptr || (g_queue.empty() && !g_joining);
  });
  if (stack != nullptr) {
    g_stacks_reused.fetch_add(1, std::memory_order_relaxed);
    NoteStackTaken();
  }
  return stack;
}

void Queue(pthread_t thread, void* stack, size_t stack_bytes) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!g_started) {
    pthread_attr_t attr;
    pthread_t reaper;
    if (pthread_attr_init(&attr) == 0) {
      pthread_attr_setstacksize(&attr, 64 * 1024);
      g_started = pthread_create(&reaper, &attr, Loop, nullptr) == 0;
      pthread_attr_destroy(&attr);
    }
  }
  g_queue.push_back({thread, std::chrono::steady_clock::now() + std::chrono::seconds(1), stack, stack_bytes});
  g_cv.notify_one();
}
}
#endif

template <>
class PosixCondition<Thread> : public PosixConditionBase {
  enum class State {
    kUninitialized,
    kRunning,
    kSuspended,
    kFinished,
  };

 public:
  PosixCondition()
      : thread_(0),
        signaled_(false),
        exit_code_(0),
        state_(State::kUninitialized),
        suspend_count_(0) {
#if defined(__APPLE__)
    suspend_sem_ = RexCreateAnonymousSemaphore();
#else
    sem_init(&suspend_sem_, 0, 0);
#endif
#if REX_PLATFORM_ANDROID
    android_pre_api_26_name_[0] = '\0';
#endif
  }
  bool Initialize(Thread::CreationParameters params, ThreadStartData* start_data) {
    start_data->create_suspended = params.create_suspended;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0)
      return false;
    if (pthread_attr_setstacksize(&attr, params.stack_size) != 0) {
      pthread_attr_destroy(&attr);
      return false;
    }
    if (params.initial_priority != 0) {
      sched_param sched{};
      sched.sched_priority = params.initial_priority + 1;
      if (pthread_attr_setschedpolicy(&attr, SCHED_FIFO) != 0) {
        pthread_attr_destroy(&attr);
        return false;
      }
      if (pthread_attr_setschedparam(&attr, &sched) != 0) {
        pthread_attr_destroy(&attr);
        return false;
      }
    }
#if defined(__SWITCH__)
    const size_t pooled_bytes = switch_reaper::PooledStackBytes(params.stack_size);
    auto create = [&](void* stack) -> int {
      if (pooled_bytes == 0) {
        return pthread_create(&thread_, &attr, ThreadStartRoutine, start_data);
      }
      if (stack == nullptr) {
        stack = switch_reaper::TakeStack(pooled_bytes);
        if (stack == nullptr) {
          return ENOMEM;
        }
      }
      stack_ = stack;
      stack_bytes_ = pooled_bytes;
      int result = pthread_attr_setstack(&attr, stack, pooled_bytes);
      if (result == 0) {
        result = pthread_create(&thread_, &attr, ThreadStartRoutine, start_data);
      }
      if (result != 0) {
        stack_ = nullptr;
        stack_bytes_ = 0;
        switch_reaper::GiveStack(stack, pooled_bytes);
      }
      return result;
    };
    int created = create(nullptr);
    if (created != 0) {
      const auto asked = std::chrono::steady_clock::now();
      size_t pending = 0;
      void* const stack = switch_reaper::JoinFinishedNow(pooled_bytes, std::chrono::milliseconds(250), &pending);
      if (stack != nullptr || pending != 0) {
        const int first = created;
        created = create(stack);
        if (created == 0) {
          const uint64_t helped = switch_reaper::g_early_joins.fetch_add(1, std::memory_order_relaxed) + 1;
          if (helped <= 4) {
            REXSYS_INFO("[threads] creating a thread with a {} KB stack failed ({}): {} finished threads were joined "
                        "at once instead of a second after they ended, and the thread was created {:.2f} ms later "
                        "(early join {}; the reaper's report line counts the next ones)",
                        params.stack_size >> 10, first, pending,
                        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - asked).count(),
                        helped);
          }
        }
      }
    }
    for (int attempt = 1; created != 0 && attempt <= 3; ++attempt) {
      char why[320];
      RexSwitchDescribeThreadFailure(params.stack_size, why, sizeof(why));
      REXSYS_WARN("[threads] creating a thread with a {} KB stack failed ({}), attempt {} of 4: {}; {} finished "
                  "threads not released yet",
                  params.stack_size >> 10, created, attempt, static_cast<const char*>(why),
                  switch_reaper::Pending());
      switch_reaper::WaitDrained(std::chrono::milliseconds(1500));
      created = create(nullptr);
      if (created == 0) {
        REXSYS_WARN("[threads] the thread was created at attempt {}", attempt + 1);
      }
    }
#else
    int created = pthread_create(&thread_, &attr, ThreadStartRoutine, start_data);
#endif
    if (created != 0) {
      pthread_attr_destroy(&attr);
      return false;
    }
    pthread_attr_destroy(&attr);
    return true;
  }

  explicit PosixCondition(pthread_t thread)
      : thread_(thread),
        signaled_(false),
        exit_code_(0),
        state_(State::kRunning),
        suspend_count_(0) {
#if defined(__APPLE__)
    suspend_sem_ = RexCreateAnonymousSemaphore();
#else
    sem_init(&suspend_sem_, 0, 0);
#endif
#if REX_PLATFORM_ANDROID
    android_pre_api_26_name_[0] = '\0';
#endif
  }

  virtual ~PosixCondition() {
  }

  bool Signal() override { return true; }

  std::string name() const {
    WaitStarted();
    auto result = std::array<char, 17>{'\0'};
    std::unique_lock<std::mutex> lock(state_mutex_);
    if (state_ != State::kUninitialized && state_ != State::kFinished) {
#if REX_PLATFORM_ANDROID
      if (android_pthread_getname_np_) {
        if (android_pthread_getname_np_(thread_, result.data(), result.size() - 1) != 0) {
          assert_always();
        }
      } else {
        std::lock_guard<std::mutex> lock(android_pre_api_26_name_mutex_);
        rex::string::copy_truncating(result.data(), android_pre_api_26_name_, result.size());
      }
#else
      if (pthread_getname_np(thread_, result.data(), result.size() - 1) != 0) {
        assert_always();
      }
#endif
    }
    return std::string(result.data());
  }

  void set_name(const std::string& name) {
    WaitStarted();
    std::unique_lock<std::mutex> lock(state_mutex_);
    if (state_ != State::kUninitialized && state_ != State::kFinished) {
#if defined(__APPLE__)
      if (pthread_equal(thread_, pthread_self())) {
        pthread_setname_np(std::string(name).c_str());
      }
#else
      pthread_setname_np(thread_, std::string(name).c_str());
#endif
#if REX_PLATFORM_ANDROID
      SetAndroidPreApi26Name(name);
#endif
    }
  }

#if REX_PLATFORM_ANDROID
  void SetAndroidPreApi26Name(const std::string_view name) {
    if (android_pthread_getname_np_) {
      return;
    }
    std::lock_guard<std::mutex> lock(android_pre_api_26_name_mutex_);
    rex::string::copy_truncating(android_pre_api_26_name_, name,
                                 rex::countof(android_pre_api_26_name_));
  }
#endif

#if defined(__APPLE__)
  uint32_t system_id() const { return static_cast<uint32_t>(pthread_mach_thread_np(thread_)); }
#elif defined(__SWITCH__)
  uint32_t system_id() const {
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(thread_));
  }
#else
  uint32_t system_id() const { return static_cast<uint32_t>(thread_); }
#endif

#if defined(__SWITCH__)
  void ClaimJoin() {
    if (thread_ && !join_claimed_.exchange(true)) switch_reaper::Queue(thread_, stack_, stack_bytes_);
  }
  bool HandleGone() const { return join_claimed_.load(std::memory_order_acquire); }
#else
  bool HandleGone() const { return false; }
#endif

  uint64_t affinity_mask() {
    WaitStarted();
    if (HandleGone()) return 0;
#if defined(__APPLE__)
    auto cpu_count = std::min<uint32_t>(logical_processor_count(), 64);
    if (cpu_count == 64) {
      return std::numeric_limits<uint64_t>::max();
    }
    return (uint64_t(1) << cpu_count) - 1;
#else
    cpu_set_t cpu_set;
#if REX_PLATFORM_ANDROID
    if (sched_getaffinity(pthread_gettid_np(thread_), sizeof(cpu_set_t), &cpu_set) != 0) {
      assert_always();
    }
#else
    if (pthread_getaffinity_np(thread_, sizeof(cpu_set_t), &cpu_set) != 0) {
      assert_always();
    }
#endif
    uint64_t result = 0;
    auto cpu_count = std::min(CPU_SETSIZE, 64);
    for (auto i = 0u; i < cpu_count; i++) {
      auto set = CPU_ISSET(i, &cpu_set);
      result |= set << i;
    }
    return result;
#endif
  }

  void set_affinity_mask(uint64_t mask) {
    WaitStarted();
    if (HandleGone()) return;
#if defined(__APPLE__)
    (void)mask;
#else
    cpu_set_t cpu_set;
    CPU_ZERO(&cpu_set);
    for (auto i = 0u; i < 64; i++) {
      if (mask & (1ULL << i)) {
        CPU_SET(i, &cpu_set);
      }
    }
#if REX_PLATFORM_ANDROID
    if (sched_setaffinity(pthread_gettid_np(thread_), sizeof(cpu_set_t), &cpu_set) != 0) {
      assert_always();
    }
#else
    if (pthread_setaffinity_np(thread_, sizeof(cpu_set_t), &cpu_set) != 0) {
      assert_always();
    }
#endif
#endif
  }

  int priority() {
    WaitStarted();
    if (HandleGone()) return -1;
    int policy;
    sched_param param{};
    int ret = pthread_getschedparam(thread_, &policy, &param);
    if (ret != 0) {
      return -1;
    }

    return param.sched_priority;
  }

  void set_priority(int new_priority) {
    WaitStarted();
    if (HandleGone()) return;
    sched_param param{};
    param.sched_priority = new_priority;
    int result = pthread_setschedparam(thread_, SCHED_FIFO, &param);
    if (result != 0) {
      switch (result) {
        case EPERM:
          REXSYS_WARN("set_priority: permission denied");
          break;
        case EINVAL:
          assert_always();
          break;
        default:
          REXSYS_WARN("set_priority: pthread_setschedparam failed ({})", result);
          break;
      }
    }
  }

  void QueueUserCallback(std::function<void()> callback) {
    WaitStarted();
    {
      std::unique_lock<std::mutex> lock(callback_mutex_);
      user_callbacks_.push_back(std::move(callback));
      has_pending_user_callbacks_.store(true, std::memory_order_release);
    }

    if (pthread_equal(thread_, pthread_self())) {
      if (alertable_state_) {
        DispatchQueuedUserCallbacks();
      }
      return;
    }

    WakeAlertableWaiter();

#if defined(__SWITCH__)
    int result = 0;
#elif defined(__APPLE__)
    int result = pthread_kill(thread_, GetSystemSignal(SignalType::kThreadUserCallback));
#else
    sigval value{};
    value.sival_ptr = this;
#if REX_PLATFORM_ANDROID
    int result = sigqueue(pthread_gettid_np(thread_),
                          GetSystemSignal(SignalType::kThreadUserCallback), value);
#else
    int result = pthread_sigqueue(thread_, GetSystemSignal(SignalType::kThreadUserCallback), value);
#endif
#endif
    if (result != 0) {
      REXSYS_WARN("QueueUserCallback: signal delivery failed ({})", result);
    }
  }

  void SetWakeTarget(PosixConditionBase* cond, WakePoint* point) {
    std::lock_guard<std::mutex> lock(wake_mutex_);
    wake_cond_ = cond;
    wake_point_ = point;
  }
  void WakeAlertableWaiter() {
    std::lock_guard<std::mutex> lock(wake_mutex_);
    if (wake_cond_) {
      wake_cond_->InterruptWaiters();
    }
    if (wake_point_) {
      wake_point_->Poke();
    }
  }
  const std::atomic<bool>* pending_user_callbacks_flag() const {
    return &has_pending_user_callbacks_;
  }

  bool DispatchQueuedUserCallbacks() {
    if (!has_pending_user_callbacks_.load(std::memory_order_acquire)) {
      return false;
    }

    std::function<void()> callback;
    {
      std::unique_lock<std::mutex> lock(callback_mutex_);
      if (user_callbacks_.empty()) {
        has_pending_user_callbacks_.store(false, std::memory_order_release);
        return false;
      }
      callback = std::move(user_callbacks_.front());
      user_callbacks_.pop_front();
      has_pending_user_callbacks_.store(!user_callbacks_.empty(), std::memory_order_release);
    }
    if (callback) {
      callback();
    }
    return true;
  }

  bool Resume(uint32_t* out_previous_suspend_count = nullptr) {
    if (out_previous_suspend_count) {
      *out_previous_suspend_count = 0;
    }
    WaitStarted();
    std::unique_lock<std::mutex> lock(state_mutex_);
    if (suspend_count_ == 0) {
      return false;
    }
    if (out_previous_suspend_count) {
      *out_previous_suspend_count = suspend_count_;
    }
    --suspend_count_;
    if (suspend_count_ == 0 && state_ == State::kSuspended) {
      state_ = State::kRunning;
#if defined(__SWITCH__)
      static const bool tokens = REXCVAR_GET(thread_suspend_tokens);
      if ((!tokens || svc_paused_) && !pthread_equal(thread_, pthread_self()) && !HandleGone()) {
        RexSwitchResumeThread(thread_);
      }
      svc_paused_ = false;
      if (!tokens || token_owed_) {
        token_owed_ = false;
        sem_post(suspend_sem_ptr());
      }
#else
      sem_post(suspend_sem_ptr());
#endif
    }
    state_signal_.notify_all();
    return true;
  }

  bool Suspend(uint32_t* out_previous_suspend_count = nullptr) {
    if (out_previous_suspend_count) {
      *out_previous_suspend_count = 0;
    }
    WaitStarted();
    bool is_current_thread = pthread_self() == thread_;
    {
      std::unique_lock<std::mutex> lock(state_mutex_);
      if (out_previous_suspend_count) {
        *out_previous_suspend_count = suspend_count_;
      }
      state_ = State::kSuspended;
      ++suspend_count_;
#if defined(__SWITCH__)
      if (is_current_thread) {
        token_owed_ = true;
      }
#endif
    }

    if (is_current_thread) {
      WaitSuspended();
      return true;
    }

#if defined(__SWITCH__)
    if (HandleGone() || RexSwitchPauseThread(thread_) != 0) {
      return false;
    }
    {
      std::unique_lock<std::mutex> lock(state_mutex_);
      svc_paused_ = true;
    }
    return true;
#else
    int result = pthread_kill(thread_, GetSystemSignal(SignalType::kThreadSuspend));
    return result == 0;
#endif
  }

  void Terminate(int exit_code) {
    bool is_current_thread = pthread_self() == thread_;
    {
      std::unique_lock<std::mutex> lock(state_mutex_);
      if (state_ == State::kFinished) {
        if (is_current_thread) {
          assert_always();
          for (;;) {
          }
        }
        return;
      }
      state_ = State::kFinished;
    }
#if defined(__SWITCH__)
    if (is_current_thread) ClaimJoin();
#endif

    {
      std::lock_guard<std::mutex> lock(mutex_);

      exit_code_ = exit_code;
      signaled_ = true;
      cond_.notify_all();
    }
    NotifyMulti();
    if (is_current_thread) {
      pthread_exit(reinterpret_cast<void*>(exit_code));
    } else {
#if REX_PLATFORM_ANDROID
      if (pthread_kill(thread_, GetSystemSignal(SignalType::kThreadTerminate)) != 0) {
        assert_always();
      }
#else
      if (pthread_cancel(thread_) != 0) {
        assert_always();
      }
#endif
    }
  }

  void WaitStarted() const {
    std::unique_lock<std::mutex> lock(state_mutex_);
    state_signal_.wait(lock, [this] { return state_ != State::kUninitialized; });
  }

  void WaitSuspended() {
    int ret;
    do {
      ret = sem_wait(suspend_sem_ptr());
    } while (ret == -1 && errno == EINTR);
  }

  void* native_handle() const override { return reinterpret_cast<void*>(thread_); }

 private:
  static void* ThreadStartRoutine(void* parameter);
  inline bool signaled() const override { return signaled_; }
  inline void post_execution() override {
    if (thread_ && !join_claimed_.exchange(true)) {
      pthread_join(thread_, nullptr);
#if defined(__SWITCH__)
      switch_reaper::GiveStack(stack_, stack_bytes_);
#endif
    }
#if defined(__APPLE__)
    if (suspend_sem_ != SEM_FAILED) {
      sem_close(suspend_sem_);
      suspend_sem_ = SEM_FAILED;
    }
#else
    sem_destroy(&suspend_sem_);
#endif
  }
  pthread_t thread_;
  std::atomic<bool> join_claimed_{false};
#if defined(__SWITCH__)
  void* stack_ = nullptr;
  size_t stack_bytes_ = 0;
#endif
  bool signaled_;
  int exit_code_;
  State state_;
  uint32_t suspend_count_;
#if defined(__SWITCH__)
  bool token_owed_ = false;
  bool svc_paused_ = false;
#endif
#if defined(__APPLE__)
  sem_t* suspend_sem_ = SEM_FAILED;
  sem_t* suspend_sem_ptr() { return suspend_sem_; }
#else
  sem_t suspend_sem_;
  sem_t* suspend_sem_ptr() { return &suspend_sem_; }
#endif
  mutable std::mutex state_mutex_;
  mutable std::mutex callback_mutex_;
  mutable std::condition_variable state_signal_;
  std::deque<std::function<void()>> user_callbacks_;
  std::atomic<bool> has_pending_user_callbacks_{false};
  std::mutex wake_mutex_;
  PosixConditionBase* wake_cond_ = nullptr;
  WakePoint* wake_point_ = nullptr;
#if REX_PLATFORM_ANDROID
  mutable std::mutex android_pre_api_26_name_mutex_;
  char android_pre_api_26_name_[16];
#endif
};

class PosixWaitHandle {
 public:
  virtual ~PosixWaitHandle();
  virtual PosixConditionBase& condition() = 0;
};

PosixWaitHandle::~PosixWaitHandle() = default;

thread_local PosixCondition<Thread>* current_thread_condition_ = nullptr;

bool DispatchCurrentThreadUserCallback() {
  if (!current_thread_condition_) {
    Thread::GetCurrentThread();
  }
  return current_thread_condition_ && current_thread_condition_->DispatchQueuedUserCallbacks();
}

namespace {

std::chrono::milliseconds AlertablePollSlice() {
  if (!REXCVAR_GET(thread_wait_blocking)) {
    return std::chrono::milliseconds(1);
  }
  return std::chrono::milliseconds(std::clamp(REXCVAR_GET(thread_alertable_slice_ms), 1, 1000));
}

class ScopedAlertWake {
 public:
  ScopedAlertWake(PosixConditionBase* cond, WakePoint* point) {
    if (!REXCVAR_GET(thread_wait_blocking)) {
      return;
    }
    if (!current_thread_condition_) {
      Thread::GetCurrentThread();
    }
    thread_ = current_thread_condition_;
    if (thread_) {
      thread_->SetWakeTarget(cond, point);
    }
  }
  ~ScopedAlertWake() {
    if (thread_) {
      thread_->SetWakeTarget(nullptr, nullptr);
    }
  }
  const std::atomic<bool>* flag() const {
    return thread_ ? thread_->pending_user_callbacks_flag() : nullptr;
  }

 private:
  PosixCondition<Thread>* thread_ = nullptr;
};

class ScopedAlertableState {
 public:
  explicit ScopedAlertableState(bool alertable) : alertable_(alertable) {
    if (alertable_) {
      alertable_state_ = true;
    }
  }
  ~ScopedAlertableState() {
    if (alertable_) {
      alertable_state_ = false;
    }
  }

 private:
  bool alertable_;
};

std::chrono::steady_clock::time_point ComputeAlertableDeadline(std::chrono::milliseconds timeout) {
  if (timeout == std::chrono::milliseconds::max()) {
    return std::chrono::steady_clock::time_point::max();
  }
  return std::chrono::steady_clock::now() + timeout;
}

bool HasAlertableTimeoutElapsed(std::chrono::steady_clock::time_point deadline) {
  return deadline != std::chrono::steady_clock::time_point::max() &&
         std::chrono::steady_clock::now() >= deadline;
}

std::chrono::milliseconds ComputeAlertableWaitTimeout(
    std::chrono::steady_clock::time_point deadline) {
  if (deadline == std::chrono::steady_clock::time_point::max()) {
    return AlertablePollSlice();
  }
  auto remaining = std::chrono::ceil<std::chrono::milliseconds>(
      deadline - std::chrono::steady_clock::now());
  if (remaining <= std::chrono::milliseconds::zero()) {
    return std::chrono::milliseconds::zero();
  }
  return std::min(remaining, AlertablePollSlice());
}

}

template <typename T>
class PosixConditionHandle : public T, public PosixWaitHandle {
 public:
  PosixConditionHandle() = default;
  explicit PosixConditionHandle(bool);
  explicit PosixConditionHandle(pthread_t thread);
  PosixConditionHandle(bool manual_reset, bool initial_state);
  PosixConditionHandle(uint32_t initial_count, uint32_t maximum_count);
  ~PosixConditionHandle() override = default;

  PosixCondition<T>& condition() override { return handle_; }
  void* native_handle() const override { return handle_.native_handle(); }
  void* posix_wait_handle() override { return static_cast<PosixWaitHandle*>(this); }

 protected:
  PosixCondition<T> handle_;
  friend PosixCondition<T>;
};

template <>
PosixConditionHandle<Semaphore>::PosixConditionHandle(uint32_t initial_count,
                                                      uint32_t maximum_count)
    : handle_(initial_count, maximum_count) {}

template <>
PosixConditionHandle<Mutant>::PosixConditionHandle(bool initial_owner) : handle_(initial_owner) {}

template <>
PosixConditionHandle<Timer>::PosixConditionHandle(bool manual_reset) : handle_(manual_reset) {}

template <>
PosixConditionHandle<Event>::PosixConditionHandle(bool manual_reset, bool initial_state)
    : handle_(manual_reset, initial_state) {}

template <>
PosixConditionHandle<Thread>::PosixConditionHandle(pthread_t thread) : handle_(thread) {}

inline PosixWaitHandle* AsPosixWaitHandle(WaitHandle* handle) {
  return handle ? static_cast<PosixWaitHandle*>(handle->posix_wait_handle()) : nullptr;
}

WaitResult Wait(WaitHandle* wait_handle, bool is_alertable, std::chrono::milliseconds timeout) {
  auto posix_wait_handle = AsPosixWaitHandle(wait_handle);
  if (posix_wait_handle == nullptr) {
    return WaitResult::kFailed;
  }
  if (!is_alertable) {
    return posix_wait_handle->condition().Wait(timeout);
  }

  ScopedAlertableState alertable_state_guard(true);
  auto deadline = ComputeAlertableDeadline(timeout);
  ScopedAlertWake wake(&posix_wait_handle->condition(), nullptr);
  const std::atomic<bool>* interrupt = wake.flag();

  while (true) {
    if (DispatchCurrentThreadUserCallback()) {
      return WaitResult::kUserCallback;
    }
    auto result =
        posix_wait_handle->condition().Wait(ComputeAlertableWaitTimeout(deadline), interrupt);
    if (result != WaitResult::kTimeout) {
      return result;
    }
    if (HasAlertableTimeoutElapsed(deadline)) {
      return WaitResult::kTimeout;
    }
    REX_SYS_COUNT(interrupt && interrupt->load(std::memory_order_relaxed) ? rex::syscount::kAlertWake
                                                                          : rex::syscount::kAlertSlice,
                  1);
  }
}

WaitResult SignalAndWait(WaitHandle* wait_handle_to_signal, WaitHandle* wait_handle_to_wait_on,
                         bool is_alertable, std::chrono::milliseconds timeout) {
  auto result = WaitResult::kFailed;
  auto posix_wait_handle_to_signal = AsPosixWaitHandle(wait_handle_to_signal);
  auto posix_wait_handle_to_wait_on = AsPosixWaitHandle(wait_handle_to_wait_on);
  if (posix_wait_handle_to_signal == nullptr || posix_wait_handle_to_wait_on == nullptr) {
    return WaitResult::kFailed;
  }
  struct ArmedWait {
    PosixConditionBase* condition = nullptr;
    uint32_t gen = 0;
    ~ArmedWait() {
      if (condition) condition->DisarmWait(gen);
    }
    WaitResult Wait(PosixConditionBase& on, std::chrono::milliseconds t, const std::atomic<bool>* interrupt) {
      if (!condition) return on.Wait(t, interrupt);
      condition = nullptr;
      return on.WaitArmed(t, interrupt, gen);
    }
  } armed;
  if (posix_wait_handle_to_wait_on->condition().ArmWait(&armed.gen)) {
    armed.condition = &posix_wait_handle_to_wait_on->condition();
  }
  if (!posix_wait_handle_to_signal->condition().Signal()) {
    return WaitResult::kFailed;
  }

  if (!is_alertable) {
    return armed.Wait(posix_wait_handle_to_wait_on->condition(), timeout, nullptr);
  }

  ScopedAlertableState alertable_state_guard(true);
  auto deadline = ComputeAlertableDeadline(timeout);
  ScopedAlertWake wake(&posix_wait_handle_to_wait_on->condition(), nullptr);
  const std::atomic<bool>* interrupt = wake.flag();
  while (true) {
    if (DispatchCurrentThreadUserCallback()) {
      return WaitResult::kUserCallback;
    }
    result = armed.Wait(posix_wait_handle_to_wait_on->condition(), ComputeAlertableWaitTimeout(deadline), interrupt);
    if (result != WaitResult::kTimeout) {
      return result;
    }
    if (HasAlertableTimeoutElapsed(deadline)) {
      return WaitResult::kTimeout;
    }
  }
}

std::pair<WaitResult, size_t> WaitMultiple(WaitHandle* wait_handles[], size_t wait_handle_count,
                                           bool wait_all, bool is_alertable,
                                           std::chrono::milliseconds timeout) {
  PosixConditionBase* inline_conditions[64];
  std::vector<PosixConditionBase*> heap_conditions;
  PosixConditionBase** conditions = inline_conditions;
  if (wait_handle_count > 64) {
    heap_conditions.resize(wait_handle_count);
    conditions = heap_conditions.data();
  }
  const size_t count = wait_handle_count;
  for (size_t i = 0u; i < wait_handle_count; ++i) {
    auto handle = AsPosixWaitHandle(wait_handles[i]);
    if (handle == nullptr) {
      return std::make_pair(WaitResult::kFailed, 0);
    }
    conditions[i] = &handle->condition();
  }
  const bool blocking = REXCVAR_GET(thread_wait_blocking);
  WakePoint wake_point;
  WakePoint* wake = blocking && count > 1 ? &wake_point : nullptr;
  if (!is_alertable) {
    return PosixConditionBase::WaitMultiple(conditions, count, wait_all, timeout, wake, nullptr);
  }

  ScopedAlertableState alertable_state_guard(true);
  auto deadline = ComputeAlertableDeadline(timeout);
  ScopedAlertWake alert_wake(blocking && count == 1 ? conditions[0] : nullptr, wake);
  const std::atomic<bool>* interrupt = alert_wake.flag();
  while (true) {
    if (DispatchCurrentThreadUserCallback()) {
      return std::make_pair(WaitResult::kUserCallback, 0);
    }
    auto result = PosixConditionBase::WaitMultiple(conditions, count, wait_all, ComputeAlertableWaitTimeout(deadline),
                                                   wake, interrupt);
    if (result.first != WaitResult::kTimeout) {
      return result;
    }
    if (HasAlertableTimeoutElapsed(deadline)) {
      return std::make_pair(WaitResult::kTimeout, 0);
    }
    REX_SYS_COUNT(interrupt && interrupt->load(std::memory_order_relaxed) ? rex::syscount::kAlertWake
                                                                          : rex::syscount::kAlertSlice,
                  1);
  }
}

SleepResult AlertableSleep(std::chrono::microseconds duration) {
  alertable_state_ = true;
  auto deadline = std::chrono::steady_clock::now() + duration;
  const bool blocking = REXCVAR_GET(thread_wait_blocking);
  WakePoint wake_point;
  ScopedAlertWake alert_wake(nullptr, blocking ? &wake_point : nullptr);
  const std::atomic<bool>* interrupt = alert_wake.flag();
  const auto slice = std::chrono::duration_cast<std::chrono::microseconds>(AlertablePollSlice());
  while (true) {
    if (DispatchCurrentThreadUserCallback()) {
      alertable_state_ = false;
      return SleepResult::kAlerted;
    }
    auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
      alertable_state_ = false;
      return SleepResult::kSuccess;
    }
    auto remaining = std::chrono::duration_cast<std::chrono::microseconds>(deadline - now);
    const auto nap = std::min(remaining, slice);
    if (blocking && interrupt) {
      std::unique_lock<std::mutex> park(wake_point.m);
      wake_point.cv.wait_until(park, now + nap, [&] {
        return interrupt->load(std::memory_order_acquire);
      });
    } else {
      Sleep(nap);
    }
    REX_SYS_COUNT(interrupt && interrupt->load(std::memory_order_relaxed) ? rex::syscount::kAlertWake
                                                                          : rex::syscount::kAlertSlice,
                  1);
  }
}

class PosixEvent : public PosixConditionHandle<Event> {
 public:
  PosixEvent(bool manual_reset, bool initial_state)
      : PosixConditionHandle(manual_reset, initial_state) {}
  ~PosixEvent() override = default;
  void Set() override { handle_.Signal(); }
  void Reset() override { handle_.Reset(); }
  void Pulse() override {
    if (handle_.PulseExact()) {
      return;
    }
    using namespace std::chrono_literals;
    handle_.Signal();
    MaybeYield();
    Sleep(10us);
    handle_.Reset();
  }
};

std::unique_ptr<Event> Event::CreateManualResetEvent(bool initial_state) {
  return std::make_unique<PosixEvent>(true, initial_state);
}

std::unique_ptr<Event> Event::CreateAutoResetEvent(bool initial_state) {
  return std::make_unique<PosixEvent>(false, initial_state);
}

class PosixSemaphore : public PosixConditionHandle<Semaphore> {
 public:
  SemaphoreWord* fast_word() override { return handle_.fast_word(); }
  PosixSemaphore(int initial_count, int maximum_count)
      : PosixConditionHandle(static_cast<uint32_t>(initial_count),
                             static_cast<uint32_t>(maximum_count)) {}
  ~PosixSemaphore() override = default;
  bool Release(int release_count, int* out_previous_count) override {
    if (release_count < 1) {
      return false;
    }
    return handle_.Release(static_cast<uint32_t>(release_count), out_previous_count);
  }
};

std::unique_ptr<Semaphore> Semaphore::Create(int initial_count, int maximum_count) {
  if (initial_count < 0 || initial_count > maximum_count || maximum_count <= 0) {
    return nullptr;
  }
  return std::make_unique<PosixSemaphore>(initial_count, maximum_count);
}

class PosixMutant : public PosixConditionHandle<Mutant> {
 public:
  explicit PosixMutant(bool initial_owner) : PosixConditionHandle(initial_owner) {}
  ~PosixMutant() override = default;
  bool Release() override { return handle_.Release(); }
};

std::unique_ptr<Mutant> Mutant::Create(bool initial_owner) {
  return std::make_unique<PosixMutant>(initial_owner);
}

class PosixTimer : public PosixConditionHandle<Timer> {
  using WClock_ = Timer::WClock_;
  using GClock_ = Timer::GClock_;

 public:
  explicit PosixTimer(bool manual_reset) : PosixConditionHandle(manual_reset) {}
  ~PosixTimer() override = default;

  bool SetOnceAfter(rex::chrono::hundrednanoseconds rel_time,
                    std::function<void()> opt_callback = nullptr) override {
    return SetOnceAt(GClock_::now() + rel_time, std::move(opt_callback));
  }
  bool SetOnceAt(WClock_::time_point due_time,
                 std::function<void()> opt_callback = nullptr) override {
    return SetOnceAt(std::chrono::clock_cast<GClock_>(due_time), std::move(opt_callback));
  };
  bool SetOnceAt(GClock_::time_point due_time,
                 std::function<void()> opt_callback = nullptr) override {
    handle_.SetOnce(due_time, std::move(opt_callback));
    return true;
  }

  bool SetRepeatingAfter(rex::chrono::hundrednanoseconds rel_time, std::chrono::milliseconds period,
                         std::function<void()> opt_callback = nullptr) override {
    return SetRepeatingAt(GClock_::now() + rel_time, period, std::move(opt_callback));
  }
  bool SetRepeatingAt(WClock_::time_point due_time, std::chrono::milliseconds period,
                      std::function<void()> opt_callback = nullptr) override {
    return SetRepeatingAt(std::chrono::clock_cast<GClock_>(due_time), period,
                          std::move(opt_callback));
  }
  bool SetRepeatingAt(GClock_::time_point due_time, std::chrono::milliseconds period,
                      std::function<void()> opt_callback = nullptr) override {
    handle_.SetRepeating(due_time, period, std::move(opt_callback));
    return true;
  }
  bool Cancel() override {
    handle_.Cancel();
    return true;
  }
};

std::unique_ptr<Timer> Timer::CreateManualResetTimer() {
  return std::make_unique<PosixTimer>(true);
}

std::unique_ptr<Timer> Timer::CreateSynchronizationTimer() {
  return std::make_unique<PosixTimer>(false);
}

class PosixThread : public PosixConditionHandle<Thread> {
 public:
  PosixThread() = default;
  explicit PosixThread(pthread_t thread) : PosixConditionHandle(thread) {}
  ~PosixThread() override = default;

  bool Initialize(CreationParameters params, std::function<void()> start_routine) {
    auto start_data = new ThreadStartData({std::move(start_routine), false, this});
    return handle_.Initialize(params, start_data);
  }

  void set_name(std::string name) override {
    handle_.WaitStarted();
    Thread::set_name(name);
    if (name.length() > 15) {
      name = name.substr(0, 15);
    }
    handle_.set_name(name);
  }

  uint32_t system_id() const override { return handle_.system_id(); }

  uint64_t affinity_mask() override { return handle_.affinity_mask(); }
  void set_affinity_mask(uint64_t mask) override { handle_.set_affinity_mask(mask); }

  int priority() override { return handle_.priority(); }
  void set_priority(int new_priority) override { handle_.set_priority(new_priority); }

  void QueueUserCallback(std::function<void()> callback) override {
    handle_.QueueUserCallback(std::move(callback));
  }

  bool Resume(uint32_t* out_previous_suspend_count) override {
    return handle_.Resume(out_previous_suspend_count);
  }

  bool Suspend(uint32_t* out_previous_suspend_count) override {
    return handle_.Suspend(out_previous_suspend_count);
  }

  void Terminate(int exit_code) override { handle_.Terminate(exit_code); }

  void WaitSuspended() { handle_.WaitSuspended(); }
};

thread_local PosixThread* current_thread_ = nullptr;

void* PosixCondition<Thread>::ThreadStartRoutine(void* parameter) {
#if !REX_PLATFORM_ANDROID
  if (pthread_setcanceltype(PTHREAD_CANCEL_ASYNCHRONOUS, nullptr) != 0) {
    assert_always();
  }
#endif
  set_current_thread_name("");

  auto start_data = static_cast<ThreadStartData*>(parameter);
  assert_not_null(start_data);
  assert_not_null(start_data->thread_obj);

  auto thread = dynamic_cast<PosixThread*>(start_data->thread_obj);
  auto start_routine = std::move(start_data->start_routine);
  auto create_suspended = start_data->create_suspended;
  delete start_data;

  current_thread_ = thread;
  current_thread_condition_ = &thread->handle_;
  {
    std::unique_lock<std::mutex> lock(thread->handle_.state_mutex_);
    thread->handle_.state_ = create_suspended ? State::kSuspended : State::kRunning;
    if (create_suspended) {
      thread->handle_.suspend_count_ = 1;
    }
    thread->handle_.state_signal_.notify_all();
  }

  if (create_suspended) {
    std::unique_lock<std::mutex> lock(thread->handle_.state_mutex_);
    thread->handle_.state_signal_.wait(lock,
                                       [thread] { return thread->handle_.suspend_count_ == 0; });
  }

  start_routine();

  {
    std::unique_lock<std::mutex> lock(thread->handle_.state_mutex_);
    thread->handle_.state_ = State::kFinished;
  }
#if defined(__SWITCH__)
  thread->handle_.ClaimJoin();
#endif

  {
    std::unique_lock<std::mutex> lock(thread->handle_.mutex_);
    thread->handle_.exit_code_ = 0;
    thread->handle_.signaled_ = true;
    thread->handle_.cond_.notify_all();
  }
  thread->handle_.NotifyMulti();

  current_thread_ = nullptr;
  current_thread_condition_ = nullptr;
  return nullptr;
}

std::unique_ptr<Thread> Thread::Create(CreationParameters params,
                                       std::function<void()> start_routine) {
  install_signal_handler(SignalType::kThreadSuspend);
  install_signal_handler(SignalType::kThreadUserCallback);
#if REX_PLATFORM_ANDROID
  install_signal_handler(SignalType::kThreadTerminate);
#endif
  auto thread = std::make_unique<PosixThread>();
  if (!thread->Initialize(params, std::move(start_routine)))
    return nullptr;
  assert_not_null(thread);
  return thread;
}

Thread* Thread::GetCurrentThread() {
  if (current_thread_) {
    return current_thread_;
  }

  install_signal_handler(SignalType::kThreadSuspend);
  install_signal_handler(SignalType::kThreadUserCallback);
#if REX_PLATFORM_ANDROID
  install_signal_handler(SignalType::kThreadTerminate);
#endif

  pthread_t handle = pthread_self();

  current_thread_ = new PosixThread(handle);
  current_thread_condition_ = &current_thread_->condition();

  return current_thread_;
}

void Thread::Exit(int exit_code) {
  if (current_thread_) {
    current_thread_->Terminate(exit_code);
  } else {
    pthread_exit(reinterpret_cast<void*>(exit_code));
  }
  assert_always();
}

void set_current_thread_name(const std::string_view name) {
#if defined(__APPLE__)
  pthread_setname_np(std::string(name).c_str());
#else
  pthread_setname_np(pthread_self(), std::string(name).c_str());
#endif
#if REX_PLATFORM_ANDROID
  if (!android_pthread_getname_np_ && current_thread_) {
    current_thread_->condition().SetAndroidPreApi26Name(name);
  }
#endif
}

static void signal_handler(int signal, siginfo_t* , void* ) {
  switch (GetSystemSignalType(signal)) {
    case SignalType::kThreadSuspend: {
      if (!current_thread_) {
        return;
      }
      current_thread_->WaitSuspended();
    } break;
    case SignalType::kThreadUserCallback: {
    } break;
#if REX_PLATFORM_ANDROID
    case SignalType::kThreadTerminate: {
      pthread_exit(reinterpret_cast<void*>(-1));
    } break;
#endif
    default:
      assert_always();
  }
}

}

#if defined(__SWITCH__)
extern "C" size_t RexSwitchReleaseSpareStacks(void) { return rex::thread::switch_reaper::ReleaseSpareStacks(); }
extern "C" uint64_t RexSwitchStacksTaken(void) {
  namespace r = rex::thread::switch_reaper;
  return r::g_stacks_new.load(std::memory_order_relaxed) + r::g_stacks_reused.load(std::memory_order_relaxed);
}
extern "C" void RexSwitchStackFigures(size_t* live, size_t* kept, size_t* kept_bytes) {
  namespace r = rex::thread::switch_reaper;
  *live = size_t(r::g_stacks_live.load(std::memory_order_relaxed));
  std::lock_guard<std::mutex> lock(r::g_mutex);
  *kept = r::g_pool_count;
  *kept_bytes = r::g_pool_bytes;
}
#endif
