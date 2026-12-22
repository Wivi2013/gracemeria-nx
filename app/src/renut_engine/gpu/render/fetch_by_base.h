#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_map>

namespace renut::gpu {

inline bool FetchByBaseCandidate(uint32_t header_va, uint32_t dword0, uint32_t dword1) {
  return header_va == 0 && (dword0 & 3u) != 2u && (dword1 >> 12) != 0;
}

inline uint32_t FetchAsTextureWord0(uint32_t dword0) { return (dword0 & ~3u) | 2u; }

inline bool FetchByBaseHeaderHolds(uint32_t fetch_dword1, uint32_t header_dword0, uint32_t header_dword1) {
  return (header_dword0 & 3u) == 2u && (header_dword1 >> 12) == (fetch_dword1 >> 12) && (header_dword1 >> 12) != 0;
}

class HeaderByBaseMap {
 public:
  static constexpr size_t kMax = 4096;

  void Note(uint32_t page, uint32_t va) {
    if (!page || !va)
      return;
    Mirror &m = mirror_[page & 255u];
    if (m.va == va && m.page == page)
      return;
    if (map_.size() >= kMax && map_.find(page) == map_.end()) {
      map_.clear();
      for (Mirror &e : mirror_)
        e = Mirror{};
      ++clears_;
    }
    map_[page] = va;
    m.page = page;
    m.va = va;
  }
  uint32_t Find(uint32_t page) const {
    const auto it = map_.find(page);
    return it == map_.end() ? 0u : it->second;
  }
  size_t size() const { return map_.size(); }
  uint32_t clears() const { return clears_; }

 private:
  struct Mirror {
    uint32_t page = 0, va = 0;
  };
  std::unordered_map<uint32_t, uint32_t> map_;
  Mirror mirror_[256];
  uint32_t clears_ = 0;
};

inline bool ByBaseCensusDue(uint64_t now_ms, uint64_t last_ms, uint32_t lines, uint32_t max_lines, uint64_t counted_now,
                            uint64_t counted_logged) {
  return lines < max_lines && counted_now != counted_logged && (lines == 0 || now_ms - last_ms >= 10000u);
}

}
