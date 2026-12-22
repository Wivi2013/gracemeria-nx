#include "renut_engine/gpu/backend/marked_compare_rule.h"

#include <cstdio>
#include <string>
#include <vector>

namespace mc = renut::gpu::marked_compare;

static int g_failed = 0;
#define CHECK(c)                                                  \
  do {                                                            \
    if (!(c)) {                                                   \
      std::printf("FAIL line %d: %s\n", __LINE__, #c);            \
      ++g_failed;                                                 \
    }                                                             \
  } while (0)

int main() {
  uint16_t at[64];
  for (int b = 0; b < 64; ++b)
    at[b] = uint16_t(0x3000 + 0x40 * b);
  const uint64_t read = ~((uint64_t(1) << 5) | (uint64_t(1) << 40));
  std::vector<std::string> bad;
  auto on_bad = [&](const std::string &s) { bad.push_back(s); };

  CHECK(mc::ParseBits("0x3100,0x3140,0x3180", at, read, on_bad) == ((uint64_t(1) << 4) | (uint64_t(1) << 6)));
  CHECK(bad.size() == 1 && bad[0] == "0x3140");
  bad.clear();
  CHECK(mc::ParseBits(" 12672 ; 0x3180,,0x3000 ", at, read, on_bad) == ((uint64_t(1) << 6) | 1));
  CHECK(bad.empty());
  CHECK(mc::ParseBits("abc,0x3001,0x3100x,99999999999", at, read, on_bad) == 0);
  CHECK(bad.size() == 4);
  bad.clear();
  CHECK(mc::ParseBits("", at, read, on_bad) == 0 && bad.empty());

  CHECK(!mc::LearnFits(0, 1, 0));
  CHECK(mc::LearnFits(0, 1, 2));
  CHECK(mc::LearnFits(1, 2, 2));
  CHECK(!mc::LearnFits(3, 4, 2));
  CHECK(mc::LearnFits(3, 2, 2));
  CHECK(mc::ListText(0, at).empty());
  CHECK(mc::ListText((uint64_t(1) << 4) | (uint64_t(1) << 6), at) == "0x3100,0x3180");
  for (uint64_t bits : {read, uint64_t(1), uint64_t(0x8000000000000000u), uint64_t(0x123456789ABCDEF0u) & read})
    CHECK(mc::ParseBits(mc::ListText(bits, at), at, read, on_bad) == bits && bad.empty());
  uint16_t low[64] = {0, 0x40, 0x400, 0xFFC0};
  CHECK(mc::ListText(15, low) == "0x0,0x40,0x400,0xFFC0");

  if (g_failed == 0)
    std::printf("marked_compare_rule_test: PASS\n");
  return g_failed ? 1 : 0;
}
