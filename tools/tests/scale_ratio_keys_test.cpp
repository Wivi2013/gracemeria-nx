#include "renut_engine/gpu/render/render_scale.h"

#include <cmath>
#include <cstdio>
#include <map>
#include <numeric>
#include <set>
#include <utility>

using renut::gpu::RenderScale;

namespace {

int failures = 0;

void Check(bool ok, const char *what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++failures;
  }
}

float MaxLod(RenderScale s) { return s.Factor() > 1.0f ? std::log2(s.Factor()) : 0.0f; }

}

int main() {
  for (uint32_t c = 0; c < RenderScale::kCount; ++c) {
    const RenderScale s{c};
    Check(uint32_t(s.Ratio() >> 32) == RenderScale::kNumerators[c], "Ratio's high word is the numerator");
    Check(uint32_t(s.Ratio()) == RenderScale::kDenominators[c], "Ratio's low word is the denominator");
  }

#if defined(PLUME_DEKO3D)
  std::set<std::pair<uint32_t, uint32_t>> ratios;
  std::set<uint64_t> words;
  for (uint32_t h = 360; h <= 1080; h += 36) {
    const uint32_t g = std::gcd(h, 720u);
    RenderScale::SetRatio(RenderScale::kHandheldCode, h / g, 720u / g);
    ratios.insert({h / g, 720u / g});
    words.insert(RenderScale{RenderScale::kHandheldCode}.Ratio());
  }
  Check(ratios.size() == words.size(), "every dynamic-resolution ratio has its own word");

  std::map<uint32_t, float> by_code;
  std::map<std::pair<uint32_t, uint64_t>, float> by_ratio;
  const RenderScale docked{RenderScale::kDockedCode};
  int stale_by_code = 0, stale_by_ratio = 0;
  const uint32_t heights[] = {900, 1080, 900, 792, 1080};
  for (uint32_t h : heights) {
    const uint32_t g = std::gcd(h, 720u);
    RenderScale::SetRatio(docked.code, h / g, 720u / g);
    const float want = MaxLod(docked);
    const float a = by_code.emplace(docked.code, want).first->second;
    const float b = by_ratio.emplace(std::make_pair(docked.code, docked.Ratio()), want).first->second;
    stale_by_code += a != want;
    stale_by_ratio += b != want;
  }
  Check(stale_by_code > 0, "the code alone gives a stale answer (the bug this port fixes)");
  Check(stale_by_ratio == 0, "the code and the ratio never give a stale answer");
  std::printf("dynamic steps: %zu ratios, %zu words; stale answers: by code %d, by code and ratio %d\n",
              ratios.size(), words.size(), stale_by_code, stale_by_ratio);
#else
  std::printf("PC table: ratios are constant, Ratio() checked against the table\n");
#endif

  if (failures == 0)
    std::printf("scale_ratio_keys_test: all pass\n");
  return failures == 0 ? 0 : 1;
}
