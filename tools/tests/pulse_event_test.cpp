#include <windows.h>
#include <synchapi.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "../../sdk/src/core/address_event_core.h"

using namespace std::chrono;
using rex::thread::detail::AddressEventCore;
using rex::thread::detail::AddressWaitResult;

namespace {

struct WinArbiter {
  static bool WaitIfEqual(std::atomic<uint32_t>* word, uint32_t value, int64_t ns) {
    DWORD ms = ns < 0 ? INFINITE : DWORD((ns + 999999) / 1000000);
    uint32_t v = value;
    if (WaitOnAddress(reinterpret_cast<volatile void*>(word), &v, sizeof(v), ms)) return true;
    return GetLastError() != ERROR_TIMEOUT;
  }
  static void Wake(std::atomic<uint32_t>* word, int32_t count) {
    if (count == 1)
      WakeByAddressSingle(reinterpret_cast<void*>(word));
    else
      WakeByAddressAll(reinterpret_cast<void*>(word));
  }
};

bool g_exact = true;
std::atomic<uint64_t> g_late_grants{0};
int g_failures = 0;

enum class R { kSuccess, kTimeout };

class Event {
 public:
  Event(bool manual_reset, bool initial) : signal_(initial), manual_reset_(manual_reset) { core_.SetStrict(g_exact); }

  void Set() {
    int32_t wake;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      wake = core_.SetLocked(manual_reset_, signal_);
    }
    if (wake) core_.Wake(wake);
  }
  void Reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    signal_ = false;
  }
  void Pulse() {
    if (g_exact) {
      int32_t wake;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        wake = core_.PulseLocked(manual_reset_);
      }
      if (wake) core_.Wake(wake);
      return;
    }
    Set();
    std::this_thread::yield();
    std::this_thread::sleep_for(microseconds(10));
    Reset();
  }
  bool ArmWait(uint32_t* armed_gen) {
    if (!g_exact) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    *armed_gen = core_.ArmLocked();
    return true;
  }
  void DisarmWait(uint32_t armed_gen) {
    int32_t wake;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      core_.DisarmLocked(manual_reset_, signal_, armed_gen, &wake);
    }
    if (wake) core_.Wake(wake);
  }
  R Wait(milliseconds timeout) { return AddressWait(timeout, false, 0); }
  R WaitArmed(milliseconds timeout, uint32_t armed_gen) { return AddressWait(timeout, true, armed_gen); }

  R AddressWait(milliseconds timeout, bool armed, uint32_t armed_gen) {
    const bool infinite = timeout == milliseconds::max();
    const auto deadline = infinite ? steady_clock::time_point::max() : steady_clock::now() + timeout;
    std::unique_lock<std::mutex> lock(mutex_, std::defer_lock);
    if (infinite || armed) {
      lock.lock();
    } else {
      while (!lock.try_lock()) {
        if (steady_clock::now() >= deadline) return R::kTimeout;
        std::this_thread::sleep_for(microseconds(100));
      }
    }
    if (armed && core_.TakeGrantLocked(armed_gen)) return R::kSuccess;
    if (signal_) {
      if (armed) core_.LeaveLocked();
      if (!manual_reset_) signal_ = false;
      return R::kSuccess;
    }
    if (!infinite && steady_clock::now() >= deadline) {
      if (armed) core_.LeaveLocked();
      return R::kTimeout;
    }
    bool late = false;
    switch (core_.Block(lock, signal_, nullptr, infinite, deadline, 100'000'000, armed, armed_gen, &late)) {
      case AddressWaitResult::kSignaled:
        if (!manual_reset_) signal_ = false;
        return R::kSuccess;
      case AddressWaitResult::kGranted:
        if (late) g_late_grants.fetch_add(1, std::memory_order_relaxed);
        return R::kSuccess;
      default:
        return R::kTimeout;
    }
  }

  uint32_t blocked() {
    std::lock_guard<std::mutex> lock(mutex_);
    return core_.blocked_locked();
  }
  uint32_t grants() {
    std::lock_guard<std::mutex> lock(mutex_);
    return core_.grants_locked();
  }
  bool signalled() {
    std::lock_guard<std::mutex> lock(mutex_);
    return signal_;
  }

 private:
  std::mutex mutex_;
  bool signal_;
  const bool manual_reset_;
  AddressEventCore<WinArbiter> core_;
};

struct ArmedWait {
  Event* event = nullptr;
  uint32_t gen = 0;
  ~ArmedWait() {
    if (event) event->DisarmWait(gen);
  }
};
R SignalAndWait(Event& to_signal, Event& wait_on, milliseconds timeout = milliseconds::max()) {
  ArmedWait armed;
  if (wait_on.ArmWait(&armed.gen)) armed.event = &wait_on;
  to_signal.Set();
  if (!armed.event) return wait_on.Wait(timeout);
  armed.event = nullptr;
  return wait_on.WaitArmed(timeout, armed.gen);
}

void Check(bool ok, const char* what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) ++g_failures;
}
void CheckIdle(Event& e, const char* what) {
  char buf[160];
  std::snprintf(buf, sizeof(buf), "%s: counters back at 0 (blocked %u, grants %u)", what, e.blocked(), e.grants());
  Check(e.blocked() == 0 && e.grants() == 0, buf);
}

void Cases() {
  {
    Event e(true, false);
    uint32_t g = 0;
    Check(e.ArmWait(&g), "manual pulse before the wait: armed");
    e.Pulse();
    Check(e.WaitArmed(milliseconds(0), g) == R::kSuccess, "manual pulse before the wait: the armed wait is released");
    Check(!e.signalled(), "manual pulse before the wait: the event stays unsignalled");
    CheckIdle(e, "manual pulse before the wait");
  }
  {
    Event e(false, false);
    uint32_t g = 0;
    e.ArmWait(&g);
    e.Pulse();
    Check(e.WaitArmed(milliseconds(0), g) == R::kSuccess, "auto pulse before the wait: the armed wait is released");
    Check(e.Wait(milliseconds(0)) == R::kTimeout, "auto pulse before the wait: nothing left for the next wait");
    CheckIdle(e, "auto pulse before the wait");
  }
  {
    Event m(true, false), a(false, false);
    m.Pulse();
    a.Pulse();
    Check(m.Wait(milliseconds(0)) == R::kTimeout && a.Wait(milliseconds(0)) == R::kTimeout,
          "pulse with nobody waiting: nothing for a later wait (manual and auto)");
    CheckIdle(m, "pulse with nobody waiting (manual)");
    CheckIdle(a, "pulse with nobody waiting (auto)");
  }
  {
    Event e(false, false);
    uint32_t g = 0;
    e.ArmWait(&g);
    e.Set();
    e.DisarmWait(g);
    Check(e.Wait(milliseconds(0)) == R::kSuccess, "auto Set, armed thread does not wait: the Set becomes the signal");
    CheckIdle(e, "auto Set, armed thread does not wait");
  }
  {
    Event e(true, false);
    uint32_t g = 0;
    e.ArmWait(&g);
    e.Pulse();
    e.DisarmWait(g);
    Check(e.Wait(milliseconds(0)) == R::kTimeout, "manual pulse, armed thread does not wait: dropped");
    CheckIdle(e, "manual pulse, armed thread does not wait");
  }
  {
    Event e(true, false);
    uint32_t g = 0;
    e.ArmWait(&g);
    e.Set();
    e.Reset();
    Check(e.WaitArmed(milliseconds(0), g) == R::kSuccess, "manual Set + Reset before the armed wait: released");
    CheckIdle(e, "manual Set + Reset before the armed wait");
  }
  {
    Event e(false, false);
    std::atomic<int> released{0};
    std::thread blocked([&] {
      if (e.Wait(milliseconds(5000)) == R::kSuccess) released.fetch_add(1);
    });
    while (e.blocked() == 0) std::this_thread::yield();
    e.Set();
    uint32_t g = 0;
    e.ArmWait(&g);
    Check(e.WaitArmed(milliseconds(0), g) == R::kTimeout, "Set before the arm: the armed thread does not take it");
    blocked.join();
    Check(released.load() == 1, "Set before the arm: the blocked thread is released");
    CheckIdle(e, "Set before the arm");
  }
  {
    Event e(false, false);
    std::atomic<int> released{0};
    std::thread blocked([&] {
      if (e.Wait(milliseconds(5000)) == R::kSuccess) released.fetch_add(1);
    });
    while (e.blocked() == 0) std::this_thread::yield();
    uint32_t g = 0;
    e.ArmWait(&g);
    e.Pulse();
    const bool armed_released = e.WaitArmed(milliseconds(0), g) == R::kSuccess;
    std::this_thread::sleep_for(milliseconds(50));
    const int first = released.load() + (armed_released ? 1 : 0);
    if (armed_released) {
      e.Pulse();
    }
    blocked.join();
    Check(first == 1, "auto pulse with two waiters: exactly one released by the first");
    Check(released.load() == 1, "auto pulses: the blocked thread released once");
    CheckIdle(e, "auto pulses with two waiters");
  }
}

std::atomic<bool> g_stop{false};
std::atomic<uint64_t> g_rounds{0};

std::vector<std::thread> Barrier() {
  constexpr int kWorkers = 7;
  static Event lock(false, true), cv(true, false);
  static int arrived = 0;
  std::vector<std::thread> threads;
  for (int i = 0; i < kWorkers; ++i) {
    threads.emplace_back([] {
      while (!g_stop.load()) {
        lock.Wait(milliseconds::max());
        ++arrived;
        SignalAndWait(lock, cv);
      }
    });
  }
  threads.emplace_back([] {
    while (!g_stop.load()) {
      lock.Wait(milliseconds::max());
      if (arrived == kWorkers) {
        arrived = 0;
        cv.Pulse();
        g_rounds.fetch_add(1);
      }
      lock.Set();
      std::this_thread::yield();
    }
    for (int i = 0; i < 1000; ++i) cv.Set(), std::this_thread::sleep_for(milliseconds(1));
  });
  return threads;
}

struct CondValue {
  Event lock{false, true}, ev{false, false};
  int value = 0;
  void SetValue(int v) {
    lock.Wait(milliseconds::max());
    value = v;
    lock.Set();
    ev.Set();
  }
  void WaitValue(int target) {
    lock.Wait(milliseconds::max());
    while (value != target && !g_stop.load()) {
      SignalAndWait(lock, ev);
      lock.Wait(milliseconds::max());
    }
    lock.Set();
  }
};

std::vector<std::thread> PingPong() {
  static CondValue cv;
  std::vector<std::thread> threads;
  threads.emplace_back([] {
    while (!g_stop.load()) {
      cv.WaitValue(1);
      cv.SetValue(0);
    }
  });
  threads.emplace_back([] {
    while (!g_stop.load()) {
      cv.SetValue(1);
      cv.WaitValue(0);
      g_rounds.fetch_add(1);
    }
    for (int i = 0; i < 1000; ++i) cv.ev.Set(), std::this_thread::sleep_for(milliseconds(1));
  });
  return threads;
}

bool RunPattern(const char* name, std::vector<std::thread> (*start)(), int secs) {
  g_stop = false;
  g_rounds = 0;
  auto threads = start();
  uint64_t last = 0;
  for (int s = 0; s < secs; ++s) {
    std::this_thread::sleep_for(std::chrono::seconds(1));
    const uint64_t now = g_rounds.load();
    if (now == last) {
      std::printf("%s %s: no round for 1 s after %llu rounds (a lost wake-up); releases taken by a later waiter %llu\n",
                  g_exact ? "FAIL" : "old ", name, static_cast<unsigned long long>(now),
                  static_cast<unsigned long long>(g_late_grants.load()));
      std::fflush(stdout);
      std::_Exit(g_exact ? 1 : 3);
    }
    last = now;
  }
  g_stop = true;
  for (auto& t : threads) t.join();
  std::printf("ok   %s: %llu rounds in %d s, no lost wake-up; releases taken by a later waiter %llu\n", name,
              static_cast<unsigned long long>(g_rounds.load()), secs,
              static_cast<unsigned long long>(g_late_grants.load()));
  if (g_exact && g_late_grants.load() != 0) {
    std::printf("FAIL %s: a release taken by a later waiter with strict grants\n", name);
    ++g_failures;
  }
  return true;
}

}

int main(int argc, char** argv) {
  const int seconds = argc > 1 ? std::max(1, std::atoi(argv[1])) : 5;
  g_exact = !(argc > 2 && std::strcmp(argv[2], "old") == 0);
  std::printf("[%s]\n", g_exact ? "thread_event_pulse_exact on" : "old: thread_event_pulse_exact off");
  if (g_exact) Cases();
  RunPattern("barrier", Barrier, seconds);
  RunPattern("pingpong", PingPong, seconds);
  std::printf("%s\n", g_failures ? "FAILED" : "ALL OK");
  return g_failures ? 1 : 0;
}
