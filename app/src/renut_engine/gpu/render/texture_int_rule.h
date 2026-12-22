#pragma once

#include <cstdint>

namespace renut::gpu {

enum class TextureIntHost : uint8_t {
  Other,
  Unorm,
  Snorm,
};

constexpr uint32_t UniformComponentBits(uint32_t format) {
  switch (format) {
  case 2:
  case 6:
  case 8:
  case 9:
  case 10:
  case 14:
  case 50:
    return 8;
  case 15:
    return 4;
  case 24:
  case 25:
  case 26:
    return 16;
  default:
    return 0;
  }
}

struct TextureIntRange {
  uint32_t mask = 0;
  uint32_t bits = 0;
  const char *why = nullptr;
};

constexpr TextureIntRange TextureIntRangeOf(uint32_t format, uint32_t swizzle, uint32_t signs, TextureIntHost host,
                                            uint32_t data_sources) {
  TextureIntRange r;
  const uint32_t width = UniformComponentBits(format);
  if (width == 0) {
    r.why = "format";
    return r;
  }
  if (host == TextureIntHost::Other) {
    r.why = "host view";
    return r;
  }
  const uint32_t want_sign = host == TextureIntHost::Snorm ? 1u : 0u;
  for (uint32_t c = 0; c < 4; ++c) {
    const uint32_t source = (swizzle >> (c * 3)) & 7u;
    if (source >= 4 || !((data_sources >> source) & 1u))
      continue;
    if (((signs >> (source * 2)) & 3u) != want_sign)
      continue;
    r.mask |= 1u << c;
  }
  if (r.mask == 0) {
    r.why = "no channel";
    return r;
  }
  r.bits = host == TextureIntHost::Snorm ? width - 1 : width;
  return r;
}

constexpr uint32_t TextureIntField(const TextureIntRange &r) {
  return r.mask ? (r.mask | ((r.bits - 1u) & 15u) << 4) : 0u;
}

constexpr bool TextureIntExponent(int32_t exp_adjust, const TextureIntRange &r, int32_t &exponent) {
  const int32_t e = exp_adjust + int32_t(r.bits);
  if (!r.mask || e < -32 || e > 31)
    return false;
  exponent = e;
  return true;
}

}
