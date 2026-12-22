#pragma once

#include <atomic>
#include <cstdint>

namespace me::native {

template <class Value>
class ObjectEntryTable {
 public:
  static constexpr uint32_t kSlots = 4096, kProbes = 64;

  void Publish(uint32_t object, Value entry) {
    uint32_t i = SlotOf(object);
    for (uint32_t probe = 0; probe < kProbes; ++probe, i = (i + 1) & (kSlots - 1)) {
      const uint32_t key = keys_[i].load(std::memory_order_relaxed);
      if (key == object) {
        values_[i].store(entry, std::memory_order_release);
        return;
      }
      if (key == 0) {
        values_[i].store(entry, std::memory_order_relaxed);
        keys_[i].store(object, std::memory_order_release);
        return;
      }
    }
    full_.store(true, std::memory_order_release);
  }

  bool Lookup(uint32_t object, Value& entry) const {
    uint32_t i = SlotOf(object);
    for (uint32_t probe = 0; probe < kProbes; ++probe, i = (i + 1) & (kSlots - 1)) {
      const uint32_t key = keys_[i].load(std::memory_order_acquire);
      if (key == object) {
        entry = values_[i].load(std::memory_order_acquire);
        return true;
      }
      if (key == 0) {
        entry = nullptr;
        return !full_.load(std::memory_order_acquire);
      }
    }
    return false;
  }

 private:
  static uint32_t SlotOf(uint32_t object) { return (((object >> 4) * 0x9E3779B1u) >> 20) & (kSlots - 1); }

  std::atomic<uint32_t> keys_[kSlots]{};
  std::atomic<Value> values_[kSlots]{};
  std::atomic<bool> full_{false};
};

}
