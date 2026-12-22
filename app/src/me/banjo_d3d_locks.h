#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>

namespace banjo::d3d::locks {

inline constexpr uint32_t kPageShift = 12;
inline constexpr uint32_t kPages = (512u << 20) >> kPageShift;

inline std::unique_ptr<std::atomic<uint32_t>[]> g_page_seq{new std::atomic<uint32_t>[kPages]()};
inline std::atomic<uint32_t> g_seq{1};
inline std::atomic<uint64_t> g_locks{0}, g_pages_marked{0};

inline void Mark(uint32_t address, uint32_t bytes) {
  if (!bytes) return;
  const uint32_t a = address & 0x1FFFFFFFu;
  const uint64_t end = uint64_t(a) + bytes;
  const uint32_t first = a >> kPageShift;
  const uint32_t last = uint32_t(std::min<uint64_t>(end - 1, (512ull << 20) - 1) >> kPageShift);
  const uint32_t seq = g_seq.fetch_add(1, std::memory_order_acq_rel) + 1;
  for (uint32_t p = first; p <= last; ++p) g_page_seq[p].store(seq, std::memory_order_release);
  g_locks.fetch_add(1, std::memory_order_relaxed);
  g_pages_marked.fetch_add(last - first + 1, std::memory_order_relaxed);
}

inline uint32_t Now() { return g_seq.load(std::memory_order_acquire); }

inline bool Untouched(uint32_t address, uint32_t bytes, uint32_t since) {
  if (!bytes) return true;
  const uint32_t a = address & 0x1FFFFFFFu;
  const uint64_t end = uint64_t(a) + bytes;
  const uint32_t first = a >> kPageShift;
  const uint32_t last = uint32_t(std::min<uint64_t>(end - 1, (512ull << 20) - 1) >> kPageShift);
  for (uint32_t p = first; p <= last; ++p)
    if (g_page_seq[p].load(std::memory_order_acquire) > since) return false;
  return true;
}

}
