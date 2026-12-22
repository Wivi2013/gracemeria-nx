#pragma once

#include <array>
#include <cstdint>

namespace masseffect::native {

class DedupeVertices {
 public:
  static constexpr size_t kSlots = 16384;

  void NewFrame(uint64_t frame) {
    frame_ = frame == kEmpty ? 0 : frame;
  }

  void Forget() {
    ++generation_;
  }

  bool Search(uint64_t address, uint32_t bytes, uint32_t order, uint64_t& offset,
              uint64_t fingerprint = 0) {
    ++queries_;
    const uint64_t key = Key(address, order);
    const Entry& e = table_[Index(key, bytes)];
    if (e.frame != frame_ || e.generation != generation_ || e.key != key ||
        e.bytes != bytes) {
      return false;
    }
    if (fingerprint != 0 && e.fingerprint != fingerprint) {
      ++discrepancies_;
      return false;
    }
    ++hits_;
    bytes_saved_ += bytes;
    offset = e.offset;
    return true;
  }

  void Note(uint64_t address, uint32_t bytes, uint32_t order, uint64_t offset,
              uint64_t fingerprint = 0) {
    const uint64_t key = Key(address, order);
    Entry& e = table_[Index(key, bytes)];
    if (e.frame == frame_ && e.generation == generation_ &&
        (e.key != key || e.bytes != bytes)) {
      ++collisions_;
    }
    e.key = key;
    e.bytes = bytes;
    e.offset = offset;
    e.fingerprint = fingerprint;
    e.frame = frame_;
    e.generation = generation_;
  }

  uint64_t queries() const { return queries_; }
  uint64_t hits() const { return hits_; }
  uint64_t bytes_saved() const { return bytes_saved_; }
  uint64_t collisions() const { return collisions_; }
  uint64_t discrepancies() const { return discrepancies_; }

 private:
  static constexpr uint64_t kEmpty = ~uint64_t(0);

  struct Entry {
    uint64_t key = 0;
    uint64_t offset = 0;
    uint64_t fingerprint = 0;
    uint64_t frame = kEmpty;
    uint32_t bytes = 0;
    uint32_t generation = 0;
  };
  static_assert(sizeof(Entry) == 40, "an entry must fit in 40 bytes");

  static uint64_t Key(uint64_t address, uint32_t order) {
    return (address << 2) | (uint64_t(order) & 0x3);
  }

  static size_t Index(uint64_t key, uint32_t bytes) {
    uint64_t x = key ^ (uint64_t(bytes) * 0x9E3779B97F4A7C15ull);
    x ^= x >> 30;
    x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 27;
    return size_t(x) & (kSlots - 1);
  }

  std::array<Entry, kSlots> table_{};
  uint64_t frame_ = 0;
  uint32_t generation_ = 0;

  uint64_t queries_ = 0;
  uint64_t hits_ = 0;
  uint64_t bytes_saved_ = 0;
  uint64_t collisions_ = 0;
  uint64_t discrepancies_ = 0;
};

class ContainVertices {
 public:
  static constexpr size_t kSlots = 4096;
  static constexpr uint32_t kCopies = 8;

  void NewFrame(uint64_t frame) { frame_ = frame == kEmpty ? 0 : frame; }
  void Forget() { ++generation_; }

  bool Search(uint64_t base, uint64_t address, uint32_t bytes, uint32_t order, uint64_t& offset) {
    const Bucket& b = table_[Index(base)];
    if (b.frame != frame_ || b.generation != generation_ || b.base != base) return false;
    for (uint32_t i = 0; i < b.count; ++i) {
      const Copy& c = b.copies[i];
      if (c.order == order && c.lo <= address && address + bytes <= c.hi) {
        offset = c.offset + (address - c.lo);
        ++hits_;
        bytes_saved_ += bytes;
        return true;
      }
    }
    return false;
  }

  bool Hull(uint64_t base, uint32_t order, uint64_t& lo, uint64_t& hi, uint64_t max_bytes) const {
    const Bucket& b = table_[Index(base)];
    if (b.frame != frame_ || b.generation != generation_ || b.base != base) return false;
    bool grew = false;
    for (bool again = true; again;) {
      again = false;
      for (uint32_t i = 0; i < b.count; ++i) {
        const Copy& c = b.copies[i];
        if (c.order != order || c.lo > hi || c.hi < lo || (c.lo >= lo && c.hi <= hi)) continue;
        const uint64_t nlo = std::min(lo, c.lo), nhi = std::max(hi, c.hi);
        if (nhi - nlo > max_bytes) continue;
        lo = nlo;
        hi = nhi;
        again = grew = true;
      }
    }
    return grew;
  }

  void Note(uint64_t base, uint64_t address, uint32_t bytes, uint32_t order, uint64_t offset) {
    Bucket& b = table_[Index(base)];
    if (b.frame != frame_ || b.generation != generation_ || b.base != base) {
      b.base = base;
      b.frame = frame_;
      b.generation = generation_;
      b.count = 0;
    }
    for (uint32_t i = 0; i < b.count;) {
      const Copy& c = b.copies[i];
      if (c.order == order && c.lo >= address && c.hi <= address + bytes) {
        b.copies[i] = b.copies[--b.count];
      } else {
        ++i;
      }
    }
    const Copy n{address, address + bytes, offset, order};
    if (b.count < kCopies) {
      b.copies[b.count++] = n;
      return;
    }
    uint32_t smallest = 0;
    for (uint32_t i = 1; i < kCopies; ++i)
      if (b.copies[i].hi - b.copies[i].lo < b.copies[smallest].hi - b.copies[smallest].lo) smallest = i;
    if (bytes > b.copies[smallest].hi - b.copies[smallest].lo) b.copies[smallest] = n;
  }

  uint64_t hits() const { return hits_; }
  uint64_t bytes_saved() const { return bytes_saved_; }

 private:
  static constexpr uint64_t kEmpty = ~uint64_t(0);
  struct Copy {
    uint64_t lo = 0, hi = 0;
    uint64_t offset = 0;
    uint32_t order = 0;
  };
  struct Bucket {
    uint64_t base = 0;
    uint64_t frame = kEmpty;
    uint32_t generation = 0;
    uint32_t count = 0;
    std::array<Copy, kCopies> copies{};
  };
  static size_t Index(uint64_t base) {
    uint64_t x = base * 0x9E3779B97F4A7C15ull;
    x ^= x >> 29;
    return size_t(x) & (kSlots - 1);
  }
  std::array<Bucket, kSlots> table_{};
  uint64_t frame_ = 0;
  uint32_t generation_ = 0;
  uint64_t hits_ = 0, bytes_saved_ = 0;
};

}
