#include "renut_engine/gpu/render/texture_int_rule.h"

#include <cmath>
#include <cstdio>

using namespace renut::gpu;

namespace {

int failures = 0;

void Check(bool ok, const char *what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++failures;
  }
}

constexpr uint32_t Swz(uint32_t x, uint32_t y, uint32_t z, uint32_t w) { return x | y << 3 | z << 6 | w << 9; }
constexpr uint32_t kXYZW = Swz(0, 1, 2, 3);
constexpr uint32_t kAllData = 0xF;

bool ShaderExact(uint32_t n, bool is_signed) {
  const int32_t top = int32_t((1u << n) - 1u);
  const float corr = float(1.0 - std::ldexp(1.0, -int(n)));
  for (int32_t v = is_signed ? -top : 0; v <= top; ++v) {
    const float norm = float(double(v) / double(top));
    const float out = (norm * std::ldexp(1.0f, int(n))) * corr;
    if (out != float(v))
      return false;
  }
  return true;
}

}

int main() {
  auto r = TextureIntRangeOf(6, kXYZW, 0, TextureIntHost::Unorm, kAllData);
  Check(r.mask == 0xF && r.bits == 8, "k_8_8_8_8 unsigned: XYZW, 8 bits");
  Check(TextureIntField(r) == (0xFu | 7u << 4), "its field: mask 15, n - 1 = 7");

  r = TextureIntRangeOf(6, kXYZW, 0x55, TextureIntHost::Snorm, kAllData);
  Check(r.mask == 0xF && r.bits == 7, "k_8_8_8_8 signed: 7 bits (127)");

  r = TextureIntRangeOf(26, kXYZW, 0, TextureIntHost::Unorm, kAllData);
  Check(r.mask == 0xF && r.bits == 16, "k_16_16_16_16 unsigned: 16 bits");
  r = TextureIntRangeOf(24, Swz(0, 0, 0, 0), 0x55, TextureIntHost::Snorm, kAllData);
  Check(r.mask == 0xF && r.bits == 15, "k_16 signed, XXXX: 15 bits");

  r = TextureIntRangeOf(15, kXYZW, 0, TextureIntHost::Unorm, kAllData);
  Check(r.mask == 0xF && r.bits == 4, "k_4_4_4_4: 4 bits");

  r = TextureIntRangeOf(10, Swz(0, 1, 4, 5), 0, TextureIntHost::Unorm, kAllData);
  Check(r.mask == 0x3, "constants 0 and 1 are not scaled");

  r = TextureIntRangeOf(10, kXYZW, 0, TextureIntHost::Unorm, 0x3);
  Check(r.mask == 0x3, "components the view does not hold are not scaled");

  r = TextureIntRangeOf(6, kXYZW, 3u | 2u << 2, TextureIntHost::Unorm, kAllData);
  Check(r.mask == 0xC, "gamma X and biased Y are not scaled");

  r = TextureIntRangeOf(6, kXYZW, 1u, TextureIntHost::Unorm, kAllData);
  Check(r.mask == 0xE, "a signed X on a UNORM view is not scaled");

  Check(TextureIntRangeOf(4, kXYZW, 0, TextureIntHost::Unorm, kAllData).mask == 0, "k_5_6_5: normalized");
  Check(TextureIntRangeOf(7, kXYZW, 0, TextureIntHost::Unorm, kAllData).mask == 0, "k_2_10_10_10: normalized");
  Check(TextureIntRangeOf(18, kXYZW, 0, TextureIntHost::Unorm, kAllData).mask == 0, "DXT1: normalized");
  Check(TextureIntRangeOf(32, kXYZW, 0, TextureIntHost::Unorm, kAllData).mask == 0, "16_16_16_16_FLOAT: normalized");
  Check(TextureIntRangeOf(29, kXYZW, 0, TextureIntHost::Unorm, kAllData).mask == 0, "16_16_16_16_EXPAND: normalized");
  Check(TextureIntRangeOf(21, kXYZW, 0, TextureIntHost::Unorm, kAllData).mask == 0, "16_16_16_16_EDRAM: normalized");
  r = TextureIntRangeOf(6, kXYZW, 0, TextureIntHost::Other, kAllData);
  Check(r.mask == 0 && r.why && r.why[0] == 'h', "a float or unknown view: normalized");
  r = TextureIntRangeOf(6, Swz(4, 4, 4, 5), 0, TextureIntHost::Unorm, kAllData);
  Check(r.mask == 0 && TextureIntField(r) == 0, "only constants: nothing, field 0");

  int32_t e = 99;
  r = TextureIntRangeOf(26, kXYZW, 0, TextureIntHost::Unorm, kAllData);
  Check(TextureIntExponent(-10, r, e) && e == 6, "SASRT's volume: adjust -10 with 16 bits is 6");
  Check(!TextureIntExponent(20, r, e), "adjust 20 with 16 bits (36) does not fit");
  Check(TextureIntExponent(-32 + 0, TextureIntRangeOf(6, kXYZW, 0, TextureIntHost::Unorm, kAllData), e) && e == -24,
        "adjust -32 with 8 bits is -24");
  Check(!TextureIntExponent(0, TextureIntRange{}, e), "no range: no exponent");

  Check(ShaderExact(8, false) && ShaderExact(8, true), "8-bit values exact");
  Check(ShaderExact(16, false) && ShaderExact(16, true), "16-bit values exact");
  Check(ShaderExact(4, false), "4-bit values exact");

  std::printf("texture_int_rule_test: %s\n", failures ? "FAILED" : "all pass");
  return failures ? 1 : 0;
}
