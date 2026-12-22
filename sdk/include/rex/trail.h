#pragma once

#include <atomic>
#include <cstdint>

struct PPCContext;

namespace rex::trail {

constexpr uint32_t kBits = 17, kSize = 1u << kBits, kMask = kSize - 1;
constexpr uint32_t kKeep = kSize - 8192;
constexpr uint32_t kLine = 0x3FFFFFF;
constexpr uint32_t kFoundBits = 13, kRecentBits = 13;

struct Fan {
  static constexpr uint32_t kLines = 15, kMost = 15;
  uint8_t count = 0;
  int8_t line[kLines]{};
};
constexpr uint32_t FanEntry(uint32_t object, uint32_t fan) { return object >> 6 | (1 + 4 * fan + (object >> 4 & 3)) << 26; }
constexpr bool FanRows(const int* offsets, uint32_t n, Fan rows[4]) {
  for (int place = 0; place < 4; ++place) {
    Fan& f = rows[place] = {};
    for (uint32_t k = 0; k < n; ++k) {
      const int at = offsets[k] + 16 * place, line = at >= 0 ? at / 64 : -((63 - at) / 64);
      if (line < -128 || line > 127) return false;
      bool has = false;
      for (uint32_t i = 0; i < f.count; ++i) has |= f.line[i] == line;
      if (has) continue;
      if (f.count == Fan::kLines) return false;
      f.line[f.count++] = int8_t(line);
    }
  }
  return true;
}

class Follower {
 public:
  uint32_t ahead = 1500, near = 32, lines = 2000;
  struct Counts {
    uint64_t entries = 0, same = 0, found = 0, lost = 0, asked = 0;
  } counts;

  const Fan* fans = nullptr;
  uint32_t rows = 0;

  void Start(const uint32_t* ring, uint32_t first = kSize) { ring_ = ring, n_ = first; }

  template <class Ask>
  uint32_t Step(uint32_t end, uint32_t most, uint32_t asks, Ask&& ask, bool* left = nullptr) {
    const uint32_t* const ring = ring_;
    uint32_t n = n_;
    const uint32_t there = (end - n) & kMask, took = there < most ? there : most;
    if (on_ && n - r_ >= kKeep) on_ = false;
    for (uint32_t k = 0; k < took;) {
      if (on_) {
        uint32_t r = r_;
        const uint32_t from = k;
        while (k < took) {
          const uint32_t e = ring[n & kMask];
          if (r == n || ring[r & kMask] != e) break;
          if (!(n & 7)) Found(e, n);
          ++r, ++n, ++k;
        }
        counts.same += k - from;
        r_ = r;
        if (k == took) break;
      }
      Place(ring[n & kMask], n);
      ++n, ++k;
    }
    n_ = n;
    counts.entries += took;
    bool more = took < there;
    if (on_) {
      uint32_t to = r_ + ahead, at = asked_;
      if (int32_t(to - n) > 0) to = n;
      if (int32_t(at - (r_ + near)) < 0 || int32_t(at - r_) > int32_t(4 * ahead)) at = r_ + near;
      const uint32_t age = n >> kAgeBits & 63;
      if (!rows) {
        for (; int32_t(to - at) > 0; ++at) {
          if (!asks) {
            more = true;
            break;
          }
          __builtin_prefetch(&recent_[Hash(ring[(at + kEarly) & kMask], kRecentBits)], 1, 3);
          const uint32_t line = ring[at & kMask];
          if (line > kLine) continue;
          if (Recent(line, age)) continue;
          ++counts.asked;
          --asks;
          ask(line);
        }
        asked_ = at;
        if (left) *left = more;
        return took;
      }
      const bool known = int32_t(at - r_) > 0 && at - r_ < kPlaces && asked_ == at;
      const uint32_t arrived = known ? upto_[r_ & (kPlaces - 1)] : sum_;
      while (int32_t(to - at) > 0 && sum_ - arrived < lines) {
        if (!asks) {
          more = true;
          break;
        }
        upto_[at & (kPlaces - 1)] = sum_;
        const uint32_t e = ring[at++ & kMask], c = e >> 26;
        const auto want = [&](uint32_t line) {
          if (Recent(line, age)) return;
          ++counts.asked;
          ++sum_;
          if (asks) --asks;
          ask(line);
        };
        if (!c) {
          want(e & kLine);
        } else if (c <= rows) {
          const Fan& f = fans[c - 1];
          for (uint32_t k = 0; k < f.count; ++k) want((e + uint32_t(int32_t(f.line[k]))) & kLine);
        }
      }
      asked_ = at;
    }
    if (left) *left = more;
    return took;
  }

 private:
  static constexpr uint32_t kAgeBits = 10, kRecentAges = 8, kEarly = 12;
  const uint32_t* ring_ = nullptr;
  uint32_t n_ = kSize, r_ = 0, asked_ = 0;
  static constexpr uint32_t kPlaces = 8192;
  uint32_t sum_ = 0, upto_[kPlaces]{};
  bool on_ = false;
  uint32_t found_[1u << kFoundBits]{};
  uint16_t recent_[1u << kRecentBits]{};

  static uint32_t Hash(uint32_t e, uint32_t bits) { return (e * 0x9E3779B1u) >> (32 - bits); }
  static uint32_t Tag(uint32_t e) { return (e * 0x9E3779B1u) << kFoundBits & ~kMask; }
  void Found(uint32_t e, uint32_t n) { found_[Hash(e, kFoundBits)] = Tag(e) | (n & kMask); }
  bool Recent(uint32_t line, uint32_t age) {
    const uint32_t h = line * 0x9E3779B1u, tag = h >> (32 - kRecentBits - 10) & 0x3FF;
    uint16_t& q = recent_[h >> (32 - kRecentBits)];
    if ((q & 0x3FFu) == tag && ((age - (q >> 10)) & 63) < kRecentAges) return true;
    q = uint16_t(tag | age << 10);
    return false;
  }

  [[gnu::noinline]] void Place(uint32_t e, uint32_t n) {
    bool same = false;
    if (on_) {
      for (uint32_t d = 1; d < 16 && r_ + d - n > kSize; ++d) {
        if (ring_[(r_ + d) & kMask] == e) {
          r_ += d + 1;
          same = true;
          break;
        }
      }
    }
    if (same) {
      ++counts.same;
    } else if (const uint32_t f = found_[Hash(e, kFoundBits)], age = (n - f) & kMask; (f & ~kMask) == Tag(e) && age > 64 && age < kKeep && ring_[f & kMask] == e) {
      r_ = n - age + 1;
      on_ = true;
      ++counts.found;
    } else {
      ++counts.lost;
    }
    if (!same || !(n & 7)) Found(e, n);
  }
};

struct Judge {
  static constexpr uint32_t kMostPairs = 64;
  static constexpr bool Asking(uint32_t phase) { return ((phase & 1) == 0) != ((phase >> 1 & 1) != 0); }
  static float Median(const float* ratios, uint32_t n) {
    float s[kMostPairs];
    n = n < kMostPairs ? n : kMostPairs;
    for (uint32_t i = 0; i < n; ++i) {
      uint32_t j = i;
      for (; j > 0 && s[j - 1] > ratios[i]; --j) s[j] = s[j - 1];
      s[j] = ratios[i];
    }
    return !n ? 1.0f : n & 1 ? s[n / 2] : 0.5f * (s[n / 2 - 1] + s[n / 2]);
  }
  static int Keep(const float* ratios, uint32_t n, uint32_t need, double gain) {
    if (n < need || !n) return -1;
    return Median(ratios, n) <= 1.0 - gain ? 1 : 0;
  }
};

void ThreadStarts(PPCContext* ctx, const char* name, const uint8_t* base);
void ThreadEnds(PPCContext* ctx);
void GameWrites(const Fan* fans = nullptr, uint32_t rows = 0);

}
