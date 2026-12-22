#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace renut::gpu {

struct RenderScale {
  static constexpr uint32_t kCount = 8;
#if defined(PLUME_DEKO3D)
  static inline uint32_t kNumerators[kCount] = {1, 2, 3, 2, 9, 4, 5, 4};
  static inline uint32_t kDenominators[kCount] = {1, 3, 2, 1, 10, 1, 4, 3};
  static inline float kFactors[kCount] = {float(1) / float(1), float(2) / float(3), float(3) / float(2),
                                          float(2) / float(1), float(9) / float(10), float(4) / float(1),
                                          float(5) / float(4), float(4) / float(3)};
  static void SetRatio(uint32_t code, uint32_t numerator, uint32_t denominator) {
    kNumerators[code] = numerator;
    kDenominators[code] = denominator;
    kFactors[code] = float(numerator) / float(denominator);
  }
#else
  static constexpr uint32_t kNumerators[kCount] = {1, 2, 3, 2, 3, 4, 6, 4};
  static constexpr uint32_t kDenominators[kCount] = {1, 3, 2, 1, 1, 1, 1, 3};
#endif
  static constexpr uint32_t kHandheldCode = 4, kDockedCode = 6;

  uint32_t code = 0;

#if defined(PLUME_DEKO3D)
  float Factor() const { return kFactors[code]; }
#else
  float Factor() const { return float(kNumerators[code]) / float(kDenominators[code]); }
#endif
  uint64_t Ratio() const { return uint64_t(kNumerators[code]) << 32 | kDenominators[code]; }
  bool operator==(const RenderScale &) const = default;

  int32_t Coord(int32_t guest) const {
    const int64_t n = kNumerators[code], d = kDenominators[code];
    const int64_t a = (guest < 0 ? -int64_t(guest) : int64_t(guest)) * n;
    const int64_t q = (2 * a + d) / (2 * d);
    return int32_t(guest < 0 ? -q : q);
  }

  uint32_t Size(uint32_t guest) const {
    return std::max<uint32_t>(uint32_t(Coord(int32_t(guest))), 1u);
  }

  static bool FromRatio(uint32_t numerator, uint32_t denominator, RenderScale &out) {
    for (uint32_t c = 0; c < kCount; ++c) {
      if (uint64_t(numerator) * kDenominators[c] == uint64_t(kNumerators[c]) * denominator) {
        out.code = c;
        return true;
      }
    }
    return false;
  }

  RenderScale Times(uint32_t multiplier) const {
    RenderScale out = *this;
    FromRatio(kNumerators[code] * multiplier, kDenominators[code], out);
    return out;
  }
};

}
