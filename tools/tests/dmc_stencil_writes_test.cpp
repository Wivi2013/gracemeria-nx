#include <cstdint>
#include <cstdio>
#include <random>
using u32 = uint32_t;
static bool g_exact = true;
inline bool DmcStencilWrites(u32 depth_control, u32 stencil_ref_mask) {
  const bool exact = g_exact;
  const bool enabled_with_mask = (depth_control & 1) && ((stencil_ref_mask >> 16) & 0xFF) != 0;
  if (!exact || !enabled_with_mask)
    return enabled_with_mask;
  return ((depth_control >> 11) & 0x1FFu) != 0u || ((depth_control & 0x80u) && ((depth_control >> 23) & 0x1FFu) != 0u);
}
static bool Model(u32 dc, u32 rm, bool exact) {
  if (!(dc & 1) || ((rm >> 16) & 0xFF) == 0)
    return false;
  if (!exact)
    return true;
  bool changes = false;
  for (int f = 0; f < 3; ++f)
    changes |= ((dc >> (11 + 3 * f)) & 7u) != 0;
  if (dc & 0x80u)
    for (int f = 0; f < 3; ++f)
      changes |= ((dc >> (23 + 3 * f)) & 7u) != 0;
  return changes;
}
int main() {
  std::mt19937 rng(41);
  int bad = 0;
  for (int t = 0; t < 2000000; ++t) {
    u32 dc = u32(rng()), rm = u32(rng());
    if (t & 1) dc &= ~(0x1FFu << 11);
    if (t & 2) dc &= ~(0x1FFu << 23);
    if (t & 4) rm &= ~(0xFFu << 16);
    for (int k = 0; k < 2; ++k) {
      g_exact = k != 0;
      bad += DmcStencilWrites(dc, rm) != Model(dc, rm, g_exact);
    }
  }
  std::printf("DmcStencilWrites vs the field model: %d mismatches in 4000000 cases\n", bad);
  return bad != 0;
}
