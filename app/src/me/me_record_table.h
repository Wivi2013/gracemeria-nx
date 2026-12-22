#pragma once

#include <cstdint>
#include <utility>
#include <vector>

namespace me::native {

template <class Record>
class DrawRecordTable {
 public:
  static constexpr uint32_t kBuckets = 4096, kPerBucket = 8, kEmpty = 0xFFFFFFFFu;
  struct Slot {
    Record record;
    uint32_t start = 0;
    bool valid = false;
  };

  DrawRecordTable()
      : slots_(kBuckets * kPerBucket), starts_(kBuckets * kPerBucket, kEmpty), orders_(kBuckets * kPerBucket, 0) {}

  void Insert(Record&& record, uint32_t start, bool dense) {
    const uint32_t first = ((start >> 13) & (kBuckets - 1)) * kPerBucket;
    Slot* bucket = &slots_[first];
    Slot* slot = nullptr;
    if (dense) {
      const uint32_t* starts = &starts_[first];
      uint32_t same = kPerBucket, empty = kPerBucket;
      for (uint32_t i = 0; i < kPerBucket; ++i) {
        if (starts[i] == start && same == kPerBucket) same = i;
        if (starts[i] == kEmpty && empty == kPerBucket) empty = i;
      }
      if (same != kPerBucket) slot = &bucket[same];
      else if (empty != kPerBucket) slot = &bucket[empty];
    } else {
      for (uint32_t i = 0; i < kPerBucket && !slot; ++i)
        if (bucket[i].valid && bucket[i].start == start) slot = &bucket[i];
      for (uint32_t i = 0; i < kPerBucket && !slot; ++i)
        if (!bucket[i].valid) slot = &bucket[i];
    }
    if (!slot) {
      const uint64_t* orders = &orders_[first];
      uint32_t oldest = 0;
      for (uint32_t i = 1; i < kPerBucket; ++i)
        if (orders[i] < orders[oldest]) oldest = i;
      slot = &bucket[oldest];
    }
    slot->record = std::move(record);
    slot->start = start;
    slot->valid = true;
    const size_t index = size_t(slot - slots_.data());
    starts_[index] = start;
    orders_[index] = ++order_;
  }

  Slot* FindScan(uint32_t address) {
    Slot* best = nullptr;
    for (uint32_t k = 0; k < 2; ++k) {
      const uint32_t b = ((address >> 13) - k) & (kBuckets - 1);
      Slot* bucket = &slots_[b * kPerBucket];
      for (uint32_t i = 0; i < kPerBucket; ++i) {
        Slot& s = bucket[i];
        if (s.valid && s.start <= address && (!best || s.start > best->start)) best = &s;
      }
    }
    return best;
  }

  Slot* FindDense(uint32_t address) {
    uint32_t best_start = 0, best_index = UINT32_MAX;
    for (uint32_t k = 0; k < 2; ++k) {
      const uint32_t first = (((address >> 13) - k) & (kBuckets - 1)) * kPerBucket;
      const uint32_t* starts = &starts_[first];
      for (uint32_t i = 0; i < kPerBucket; ++i) {
        const uint32_t start = starts[i];
        if (start <= address && (best_index == UINT32_MAX || start > best_start)) {
          best_start = start;
          best_index = first + i;
        }
      }
    }
    return best_index == UINT32_MAX ? nullptr : &slots_[best_index];
  }

  void Consume(Slot* slot) {
    slot->valid = false;
    starts_[size_t(slot - slots_.data())] = kEmpty;
  }

  size_t IndexOf(const Slot* slot) const { return size_t(slot - slots_.data()); }

 private:
  std::vector<Slot> slots_;
  std::vector<uint32_t> starts_;
  std::vector<uint64_t> orders_;
  uint64_t order_ = 0;
};

}
