#pragma once

#include <atomic>
#include <bit>
#include <cstdint>

namespace renut::gpu::thumbnail {

template <uint32_t kSlots>
class ResolvedVaTable {
  static_assert(kSlots >= 16 && (kSlots & (kSlots - 1)) == 0, "a power of two, at least one probe's length");
  static constexpr uint32_t kBits = std::countr_zero(kSlots);

 public:
  static constexpr uint32_t kProbes = 16;

  void Note(uint32_t va) {
    if (va <= 1)
      return;
    for (int attempt = 0; attempt < 4; ++attempt) {
      uint32_t free_at = kSlots, free_seen = 0;
      for (uint32_t i = 0, at = Home(va); i < kProbes; ++i, at = (at + 1) & (kSlots - 1)) {
        const uint32_t v = slots_[at].load(std::memory_order_relaxed);
        if (v == va)
          return;
        if ((v == 0 || v == 1) && free_at == kSlots) {
          free_at = at;
          free_seen = v;
        }
        if (v == 0)
          break;
      }
      if (free_at == kSlots)
        break;
      if (slots_[free_at].compare_exchange_strong(free_seen, va, std::memory_order_relaxed))
        return;
    }
    slots_[Home(va)].store(va, std::memory_order_relaxed);
  }

  bool Maybe(uint32_t va) const {
    if (va <= 1)
      return false;
    for (uint32_t i = 0, at = Home(va); i < kProbes; ++i, at = (at + 1) & (kSlots - 1)) {
      const uint32_t v = slots_[at].load(std::memory_order_relaxed);
      if (v == va)
        return true;
      if (v == 0)
        return false;
    }
    return false;
  }

  void Forget(uint32_t va) {
    if (va <= 1)
      return;
    for (uint32_t i = 0, at = Home(va); i < kProbes; ++i, at = (at + 1) & (kSlots - 1)) {
      uint32_t v = slots_[at].load(std::memory_order_relaxed);
      if (v == va)
        slots_[at].compare_exchange_strong(v, 1u, std::memory_order_relaxed);
      else if (v == 0)
        return;
    }
  }

  static uint32_t Home(uint32_t va) { return (va * 2654435761u) >> (32 - kBits); }

 private:
  std::atomic<uint32_t> slots_[kSlots] = {};
};

inline uint32_t GuestPixelWord(uint32_t word, uint32_t endian) {
  if (endian == 2)
    return word;
  uint32_t v = __builtin_bswap32(word);
  if (endian == 1)
    v = ((v & 0x00FF00FFu) << 8) | ((v >> 8) & 0x00FF00FFu);
  else if (endian == 3)
    v = (v << 16) | (v >> 16);
  return v;
}

}
