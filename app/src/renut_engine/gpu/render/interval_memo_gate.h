#pragma once

#include <cstdint>

namespace renut::gpu {

class IntervalMemoGate {
 public:
  static constexpr uint32_t kWindow = 4096;
  static constexpr uint32_t kRestWindows = 16;
  static constexpr uint32_t kLeastShare = 8;

  [[gnu::always_inline]] inline bool Ask() {
    if (resting_) {
      --resting_;
      return false;
    }
    return true;
  }
  [[gnu::always_inline]] inline bool Answered(bool hit) {
    hits_ += hit;
    if (++asks_ < kWindow) return false;
    const bool rest = hits_ * kLeastShare < kWindow;
    last_hits_ = hits_;
    asks_ = hits_ = 0;
    if (rest) resting_ = kWindow * kRestWindows;
    return rest;
  }
  uint32_t last_hits() const { return last_hits_; }
  bool resting() const { return resting_ != 0; }

 private:
  uint32_t asks_ = 0, hits_ = 0, resting_ = 0, last_hits_ = 0;
};

}
