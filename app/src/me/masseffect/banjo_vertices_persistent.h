#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace masseffect::native {

class PersistVertices {
 public:
  static constexpr size_t kSlots = 32768;
  static constexpr uint32_t kProbes = 4;
  static constexpr uint32_t kConfirmations = 2;
  static constexpr uint32_t kIdleFrames = 1800;
  static constexpr uint32_t kCalmFrames = 4096;

  struct Entry {
    uint64_t key = 0;
    uint64_t hash = 0;
    uint64_t sample = 0;
    uint64_t through = 0;
    uint32_t offset = 0;
    uint32_t bytes = 0;
    uint32_t signature = 0;
    uint32_t epoch = 0;
    uint32_t interval = 0;
    uint32_t frame = 0;
    uint32_t until = 0;
    uint8_t confirmations = 0;
    uint8_t changes = 0;
    bool seen = false;
  };
  static_assert(sizeof(Entry) == 64, "an entry is one cache line");

  enum class Outcome : uint8_t { kCopy, kHit, kPromote };

  void Configure(uint64_t arena_bytes, uint32_t frames_in_flight) {
    arena_bytes_ = arena_bytes;
    frames_in_flight_ = frames_in_flight;
    table_.assign(arena_bytes ? kSlots : 0, Entry{});
  }
  bool active() const { return arena_bytes_ != 0 && !stopped_; }

  bool NewFrame(uint64_t frame) {
    frame_ = uint32_t(frame);
    bool new_epoch = false;
    if (reset_wanted_ && !resetting_) {
      resetting_ = true;
      new_epoch = true;
      ++epoch_;
      ++interval_;
      reset_done_at_ = frame_ + frames_in_flight_ + 1;
      if (resets_ && frame_ - reset_frame_ < 600 && ++quick_resets_ >= 3) stopped_ = true;
      reset_frame_ = frame_;
    }
    if (resetting_ && int32_t(frame_ - reset_done_at_) >= 0) {
      resetting_ = false;
      reset_wanted_ = false;
      used_ = 0;
      given_up_bytes_ = 0;
      resident_ = 0;
      resident_bytes_ = 0;
      ++resets_;
    }
    return new_epoch;
  }

  void Forget() { ++interval_; }

  Entry* Open(uint64_t address, uint32_t bytes, uint32_t order, uint32_t signature) {
    const uint64_t key = (address << 2) | (uint64_t(order) & 0x3) | 0x8000000000000000ull;
    const size_t first = Index(key, bytes, signature);
    Entry* victim = nullptr;
    for (uint32_t p = 0; p < kProbes; ++p) {
      Entry& e = table_[(first + p) & (kSlots - 1)];
      if (e.key == key && e.bytes == bytes && e.signature == signature) return &e;
      if (!e.key) {
        victim = &e;
        break;
      }
      const uint32_t idle = frame_ - e.frame;
      if (idle < (e.epoch == epoch_ ? kIdleFrames : 2u)) continue;
      if (!victim || idle > frame_ - victim->frame) victim = &e;
    }
    if (!victim) {
      ++dropped_;
      return nullptr;
    }
    if (victim->key && victim->epoch == epoch_) GiveUp(*victim);
    *victim = Entry{};
    victim->key = key;
    victim->bytes = bytes;
    victim->signature = signature;
    victim->frame = frame_;
    return victim;
  }

  size_t SlotOf(const Entry& e) const { return size_t(&e - table_.data()); }

  const Entry* Peek(uint64_t address, uint32_t bytes, uint32_t order, uint32_t signature) const {
    const uint64_t key = (address << 2) | (uint64_t(order) & 0x3) | 0x8000000000000000ull;
    const size_t first = Index(key, bytes, signature);
    for (uint32_t p = 0; p < kProbes; ++p) {
      const Entry& e = table_[(first + p) & (kSlots - 1)];
      if (e.key == key && e.bytes == bytes && e.signature == signature) return &e;
      if (!e.key) return nullptr;
    }
    return nullptr;
  }

  int Proven(const Entry& e, uint64_t sample, uint64_t position) const {
    if (e.epoch != epoch_ || e.sample != sample) return 0;
    if (e.interval == interval_) return 1;
    return position && position <= e.through ? 2 : 0;
  }
  bool LeftAlone(const Entry& e) const { return int32_t(e.until - frame_) > 0; }

  Outcome Judge(Entry& e, uint64_t hash, uint64_t sample, uint64_t submitted) {
    ++judged_;
    bytes_judged_ += e.bytes;
    if (e.seen && e.hash == hash) {
      if (e.epoch == epoch_) {
        e.interval = interval_;
        e.through = submitted;
        e.sample = sample;
        e.frame = frame_;
        if (e.changes && frame_ - e.until > kCalmFrames) e.changes = 0;
        return Outcome::kHit;
      }
      if (e.frame != frame_ && e.confirmations < 255) ++e.confirmations;
      e.frame = frame_;
      return e.confirmations >= kConfirmations && !resetting_ ? Outcome::kPromote : Outcome::kCopy;
    }
    if (e.seen) {
      ++changed_;
      if (e.epoch == epoch_) GiveUp(e);
      e.changes = uint8_t(std::min<uint32_t>(e.changes + 1u, 15u));
      e.until = frame_;
      if (e.changes >= 2) {
        e.until += 32u << std::min<uint32_t>(e.changes, 7u);
        ++left_alone_;
      }
    }
    e.seen = true;
    e.hash = hash;
    e.confirmations = 0;
    e.frame = frame_;
    return Outcome::kCopy;
  }

  bool Allocate(uint32_t bytes, uint32_t multiple, uint64_t& offset) {
    if (resetting_ || stopped_) return false;
    const uint64_t m = multiple ? multiple : 4;
    const uint64_t start = (used_ + m - 1) / m * m;
    if (start + bytes > arena_bytes_ || start + bytes > UINT32_MAX) {
      reset_wanted_ = true;
      ++full_;
      return false;
    }
    offset = start;
    used_ = start + bytes;
    return true;
  }

  void Commit(Entry& e, uint64_t offset, uint64_t sample, uint64_t submitted) {
    e.offset = uint32_t(offset);
    e.epoch = epoch_;
    e.interval = interval_;
    e.through = submitted;
    e.sample = sample;
    ++promoted_;
    bytes_promoted_ += e.bytes;
    ++resident_;
    resident_bytes_ += e.bytes;
  }

  void Stop() {
    stopped_ = true;
    ++epoch_;
    ++interval_;
  }

  void NoteHit(uint32_t bytes, int proven) {
    ++(proven == 2 ? hits_submitted_ : proven ? hits_proven_ : hits_judged_);
    bytes_hit_ += bytes;
  }

  bool stopped() const { return stopped_; }
  uint32_t epoch() const { return epoch_; }
  uint64_t used() const { return used_; }
  uint64_t arena_bytes() const { return arena_bytes_; }
  uint64_t resident() const { return resident_; }
  uint64_t resident_bytes() const { return resident_bytes_; }
  uint64_t given_up_bytes() const { return given_up_bytes_; }
  uint64_t resets() const { return resets_; }
  uint64_t hits_proven() const { return hits_proven_; }
  uint64_t hits_submitted() const { return hits_submitted_; }
  uint64_t hits_judged() const { return hits_judged_; }
  uint64_t bytes_hit() const { return bytes_hit_; }
  uint64_t judged() const { return judged_; }
  uint64_t bytes_judged() const { return bytes_judged_; }
  uint64_t promoted() const { return promoted_; }
  uint64_t bytes_promoted() const { return bytes_promoted_; }
  uint64_t changed() const { return changed_; }
  uint64_t left_alone() const { return left_alone_; }
  uint64_t dropped() const { return dropped_; }
  uint64_t full() const { return full_; }

 private:
  void GiveUp(Entry& e) {
    e.epoch = 0;
    given_up_bytes_ += e.bytes;
    resident_ -= resident_ ? 1 : 0;
    resident_bytes_ -= std::min<uint64_t>(resident_bytes_, e.bytes);
  }

  static size_t Index(uint64_t key, uint32_t bytes, uint32_t signature) {
    uint64_t x = key ^ (uint64_t(bytes) * 0x9E3779B97F4A7C15ull) ^ (uint64_t(signature) << 32);
    x ^= x >> 30;
    x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 27;
    return size_t(x) & (kSlots - 1);
  }

  std::vector<Entry> table_;
  uint64_t arena_bytes_ = 0;
  uint64_t used_ = 0;
  uint32_t frames_in_flight_ = 3;
  uint32_t frame_ = 0;
  uint32_t epoch_ = 1;
  uint32_t interval_ = 1;
  bool reset_wanted_ = false, resetting_ = false, stopped_ = false;
  uint32_t reset_done_at_ = 0, reset_frame_ = 0, quick_resets_ = 0;

  uint64_t resident_ = 0, resident_bytes_ = 0, given_up_bytes_ = 0, resets_ = 0;
  uint64_t hits_proven_ = 0, hits_submitted_ = 0, hits_judged_ = 0, bytes_hit_ = 0, judged_ = 0, bytes_judged_ = 0;
  uint64_t promoted_ = 0, bytes_promoted_ = 0, changed_ = 0, left_alone_ = 0, dropped_ = 0, full_ = 0;
};

}
