#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace me::native::split {

inline constexpr uint32_t kPageShift = 4, kPageRegisters = 1u << kPageShift;
template <uint32_t kRegisters>
struct DirtyPages {
  static constexpr uint32_t kPages = (kRegisters + kPageRegisters - 1) >> kPageShift;
  static constexpr uint32_t kWords = (kPages + 63) / 64;
  uint64_t bits[kWords] = {};
  bool any = false;
  void Mark(uint32_t index) {
    const uint32_t page = index >> kPageShift;
    bits[page >> 6] |= uint64_t(1) << (page & 63);
    any = true;
  }
  void MarkRange(uint32_t index, uint32_t count) {
    if (!count) return;
    for (uint32_t page = index >> kPageShift, last = (index + count - 1) >> kPageShift; page <= last; ++page)
      bits[page >> 6] |= uint64_t(1) << (page & 63);
    any = true;
  }
  void Clear() {
    std::memset(bits, 0, sizeof(bits));
    any = false;
  }
};

struct Header {
  uint32_t kind;
  uint32_t bytes;
};

class Queue {
 public:
  Queue(size_t bytes, const std::atomic<bool>* active) : data_(bytes), mask_(bytes - 1), active_(active) {}
  size_t capacity() const { return data_.size(); }

  uint8_t* Begin(uint32_t kind, uint32_t bytes) {
    const uint64_t need = Total(bytes);
    const uint64_t at = write_ & mask_;
    if (at + need > data_.size()) {
      WaitSpace(data_.size() - at);
      Header pad{kPadding, uint32_t(data_.size() - at - sizeof(Header))};
      std::memcpy(&data_[at], &pad, sizeof(pad));
      write_ += data_.size() - at;
    }
    WaitSpace(need);
    Header h{kind, bytes};
    pending_ = write_;
    std::memcpy(&data_[write_ & mask_], &h, sizeof(h));
    return &data_[(write_ & mask_) + sizeof(Header)];
  }
  void End(uint32_t bytes) {
    write_ = pending_ + Total(bytes);
    published_.store(write_, std::memory_order_release);
    if (sleeping_.load(std::memory_order_seq_cst)) {
      { std::lock_guard<std::mutex> lock(mutex_); }
      cv_.notify_one();
    }
  }
  bool Drained() const { return read_.load(std::memory_order_acquire) == published_.load(std::memory_order_acquire); }
  void WaitDrained() {
    while (!Drained() && active_->load(std::memory_order_acquire)) std::this_thread::yield();
  }

  const Header* Next(std::chrono::microseconds timeout) {
    for (uint32_t laps = 0;; ++laps) {
      const uint64_t published = published_.load(std::memory_order_acquire);
      if (consumer_ != published) {
        const Header* h = reinterpret_cast<const Header*>(&data_[consumer_ & mask_]);
        if (h->kind == kPadding) {
          consumer_ += sizeof(Header) + h->bytes;
          read_.store(consumer_, std::memory_order_release);
          continue;
        }
        return h;
      }
      if (laps < 32) {
        std::this_thread::yield();
        continue;
      }
      std::unique_lock<std::mutex> lock(mutex_);
      sleeping_.store(true, std::memory_order_seq_cst);
      if (published_.load(std::memory_order_seq_cst) == consumer_) cv_.wait_for(lock, timeout);
      sleeping_.store(false, std::memory_order_seq_cst);
      if (published_.load(std::memory_order_acquire) == consumer_) return nullptr;
    }
  }
  void Pop(const Header* h) {
    consumer_ += Total(h->bytes);
    read_.store(consumer_, std::memory_order_release);
  }

  static constexpr uint32_t kPadding = 0xFFFFFFFFu;

 private:
  static uint64_t Total(uint32_t bytes) { return (sizeof(Header) + uint64_t(bytes) + 7) & ~uint64_t(7); }
  void WaitSpace(uint64_t need) {
    for (uint32_t laps = 0; write_ + need - read_.load(std::memory_order_acquire) > data_.size() &&
                            active_->load(std::memory_order_acquire);
         ++laps) {
      ++full_waits_;
      if (laps < 64) std::this_thread::yield();
      else std::this_thread::sleep_for(std::chrono::microseconds(20));
    }
  }

  std::vector<uint8_t> data_;
  uint64_t mask_;
  uint64_t write_ = 0, pending_ = 0;
  uint64_t consumer_ = 0;
  std::atomic<uint64_t> published_{0}, read_{0};
  std::mutex mutex_;
  std::condition_variable cv_;
  std::atomic<bool> sleeping_{false};
  const std::atomic<bool>* active_;

 public:
  uint64_t full_waits_ = 0;
};

}
