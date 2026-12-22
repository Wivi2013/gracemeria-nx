#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

namespace rex::thread::detail {

enum class AddressWaitResult { kSignaled, kGranted, kInterrupted, kTimeout };

template <typename Arbiter>
class AddressEventCore {
 public:
  void SetStrict(bool on) { strict_ = on; }

  int32_t SetLocked(bool manual_reset, bool& signal) {
    int32_t wake = 0;
    if (manual_reset) {
      __atomic_store_n(&signal, true, __ATOMIC_SEQ_CST);
      if (blocked_ > grants_) {
        grants_ = blocked_;
        wake = -1;
      }
    } else if (blocked_ > grants_) {
      ++grants_;
      wake = 1;
    } else {
      __atomic_store_n(&signal, true, __ATOMIC_SEQ_CST);
    }
    if (wake) {
      gen_.fetch_add(1, std::memory_order_relaxed);
      wake = NoteGrantLocked(wake);
    }
    return wake;
  }

  int32_t InterruptLocked() {
    if (!blocked_) return 0;
    gen_.fetch_add(1, std::memory_order_relaxed);
    return -1;
  }

  void Wake(int32_t count) { Arbiter::Wake(&gen_, count); }

  int32_t PulseLocked(bool manual_reset) {
    if (blocked_ <= grants_) return 0;
    int32_t wake;
    if (manual_reset) {
      grants_ = blocked_;
      wake = -1;
    } else {
      ++grants_;
      wake = 1;
    }
    gen_.fetch_add(1, std::memory_order_relaxed);
    return NoteGrantLocked(wake);
  }

  uint32_t ArmLocked() {
    ++blocked_;
    return gen_.load(std::memory_order_relaxed);
  }
  bool TakeGrantLocked(uint32_t armed_gen) {
    if (!grants_ || !GrantForLocked(armed_gen, true)) return false;
    --grants_;
    --blocked_;
    return true;
  }
  void LeaveLocked() { --blocked_; }
  bool DisarmLocked(bool manual_reset, bool& signal, uint32_t armed_gen, int32_t* wake) {
    *wake = 0;
    --blocked_;
    bool pass_on = false;
    if (grants_ && GrantForLocked(armed_gen, true)) {
      --grants_;
      pass_on = true;
    } else if (grants_ > blocked_) {
      --grants_;
      pass_on = true;
    }
    if (!pass_on || manual_reset) return false;
    __atomic_store_n(&signal, true, __ATOMIC_SEQ_CST);
    if (blocked_) {
      gen_.fetch_add(1, std::memory_order_relaxed);
      *wake = -1;
    }
    return true;
  }

  template <typename Lock, typename Clock = std::chrono::steady_clock>
  AddressWaitResult Block(Lock& lock, const bool& signal, const std::atomic<bool>* interrupt, bool infinite,
                          typename Clock::time_point deadline, int64_t safety_ns, bool counted = false,
                          uint32_t armed_gen = 0, bool* late_grant = nullptr) {
    if (!counted) ++blocked_;
    const uint32_t start = counted ? armed_gen : gen_.load(std::memory_order_relaxed);
    for (;;) {
      const uint32_t seen = gen_.load(std::memory_order_relaxed);
      lock.unlock();
      int64_t ns = safety_ns;
      if (!infinite) {
        const auto now = Clock::now();
        const int64_t left =
            now >= deadline ? 0 : std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now).count();
        if (left < ns) ns = left;
      }
      const bool woken = Arbiter::WaitIfEqual(&gen_, seen, ns);
      lock.lock();
      if (grants_ && GrantForLocked(start, strict_)) {
        if (late_grant) *late_grant = !GrantForLocked(start, true);
        --grants_;
        --blocked_;
        if (!woken && gen_.load(std::memory_order_relaxed) == seen) NoteSafety();
        return AddressWaitResult::kGranted;
      }
      if (signal) {
        --blocked_;
        if (!woken && gen_.load(std::memory_order_relaxed) == seen) NoteSafety();
        return AddressWaitResult::kSignaled;
      }
      if (interrupt && interrupt->load(std::memory_order_acquire)) {
        --blocked_;
        return AddressWaitResult::kInterrupted;
      }
      if (!infinite && Clock::now() >= deadline) {
        --blocked_;
        return AddressWaitResult::kTimeout;
      }
    }
  }

  uint32_t blocked_locked() const { return blocked_; }
  uint32_t grants_locked() const { return grants_; }
  static uint64_t safety_releases() { return safety_releases_.load(std::memory_order_relaxed); }

 private:
  static void NoteSafety() { safety_releases_.fetch_add(1, std::memory_order_relaxed); }
  int32_t NoteGrantLocked(int32_t wake) {
    last_grant_gen_ = gen_.load(std::memory_order_relaxed);
    if (strict_ && wake == 1 && blocked_ > 1) return -1;
    return wake;
  }
  bool GrantForLocked(uint32_t start, bool strict) const {
    return !strict || static_cast<int32_t>(last_grant_gen_ - start) > 0;
  }

  std::atomic<uint32_t> gen_{0};
  uint32_t blocked_ = 0;
  uint32_t grants_ = 0;
  uint32_t last_grant_gen_ = 0;
  bool strict_ = false;
  static inline std::atomic<uint64_t> safety_releases_{0};
};

}
