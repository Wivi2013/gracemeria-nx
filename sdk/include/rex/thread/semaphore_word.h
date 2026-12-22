#pragma once

#include <atomic>
#include <cstdint>

namespace rex::thread {

class SemaphoreWord {
 public:
  static constexpr uint64_t kSlowOne = 1ull << 32;
  static constexpr uint32_t kMost = 0x7FFFFFFFu;

  SemaphoreWord(uint32_t count, uint32_t maximum) : word_(count), maximum_(maximum) {}
  SemaphoreWord(const SemaphoreWord&) = delete;
  SemaphoreWord& operator=(const SemaphoreWord&) = delete;

  [[gnu::always_inline]] inline bool TryTake() {
#if defined(__aarch64__) && defined(__GNUC__) && !defined(REX_SEMAPHORE_WORD_PLAIN)
    uint64_t next;
    uint32_t failed;
    asm volatile(
        "1: ldaxr %x[next], [%[word]]\n"
        "   sub %x[next], %x[next], #1\n"
        "   tst %x[next], #0xffffffff80000000\n"
        "   b.ne 2f\n"
        "   stlxr %w[failed], %x[next], [%[word]]\n"
        "   cbnz %w[failed], 1b\n"
        "   b 3f\n"
        "2: clrex\n"
        "   mov %w[failed], #1\n"
        "3:\n"
        : [next] "=&r"(next), [failed] "=&r"(failed)
        : [word] "r"(&word_)
        : "cc", "memory");
    return failed == 0;
#else
    uint64_t s = word_.load(std::memory_order_relaxed);
    while (s - 1 <= kMost - 1) {
      if (word_.compare_exchange_weak(s, s - 1, std::memory_order_seq_cst, std::memory_order_relaxed)) return true;
    }
    return false;
#endif
  }

  [[gnu::always_inline]] inline bool Empty() const { return uint32_t(word_.load(std::memory_order_acquire)) == 0; }

  enum class Give { kDone, kLimit, kSlow };
  [[gnu::always_inline]] inline Give TryGive(uint32_t n, int32_t* previous) {
    uint64_t s = word_.load(std::memory_order_relaxed);
    do {
      if ((s >> 32) != 0) return Give::kSlow;
      if (n > maximum_ - uint32_t(s)) return Give::kLimit;
    } while (!word_.compare_exchange_weak(s, s + n, std::memory_order_seq_cst, std::memory_order_relaxed));
    if (previous) *previous = int32_t(uint32_t(s));
    return Give::kDone;
  }

  void Enter() { word_.fetch_add(kSlowOne, std::memory_order_seq_cst); }
  void Leave() { word_.fetch_sub(kSlowOne, std::memory_order_seq_cst); }

  uint32_t Count() const { return uint32_t(word_.load(std::memory_order_seq_cst)); }
  uint32_t TakeLocked() {
    uint64_t s = word_.load(std::memory_order_relaxed);
    while (uint32_t(s) != 0) {
      if (word_.compare_exchange_weak(s, s - 1, std::memory_order_seq_cst, std::memory_order_relaxed)) return uint32_t(s) - 1;
    }
    return 0;
  }
  bool GiveLocked(uint32_t n, int32_t* previous) {
    uint64_t s = word_.load(std::memory_order_relaxed);
    do {
      if (n > maximum_ - uint32_t(s)) return false;
    } while (!word_.compare_exchange_weak(s, s + n, std::memory_order_seq_cst, std::memory_order_relaxed));
    if (previous) *previous = int32_t(uint32_t(s));
    return true;
  }

 private:
  std::atomic<uint64_t> word_;
  const uint32_t maximum_;
};

}
