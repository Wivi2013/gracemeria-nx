#include "renut_engine/gpu/render/oob_triangles.h"

#include <cstdio>
#include <vector>

namespace oob = renut::gpu::oob;

namespace {
int g_fail = 0;
void Check(bool ok, const char *what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++g_fail;
  }
}
uint32_t Run(const std::vector<uint32_t> &ib, int64_t base, uint32_t limit, oob::Verdict *v) {
  return oob::CutTriangles(uint32_t(ib.size() / 3), base, limit, [&](uint32_t i) { return ib[i]; }, v);
}
std::vector<uint32_t> Quads(uint32_t quads) {
  std::vector<uint32_t> ib;
  for (uint32_t q = 0; q < quads; ++q) {
    const uint32_t v = q * 4;
    ib.insert(ib.end(), {v, v + 1, v + 2, v, v + 2, v + 3});
  }
  return ib;
}
}

int main() {
  oob::Verdict v;
  {
    const auto ib = Quads(6840);
    const uint32_t keep = Run(ib, 0, 943, &v);
    Check(v == oob::Verdict::kCut && keep == 235 * 2 + 1, "the batch: cut at quad 235's second triangle");
  }
  {
    const auto ib = Quads(100);
    Check(Run(ib, 0, 400, &v) == 200 && v == oob::Verdict::kWhole, "all in range: whole");
  }
  {
    const auto ib = Quads(10);
    Check(Run(ib, 1000, 400, &v) == 0 && v == oob::Verdict::kCut, "all past: none drawn");
  }
  {
    const auto ib = Quads(10);
    Check(Run(ib, -8, 400, &v) == 20 && v == oob::Verdict::kWhole, "below 0 at the start, the last in range: whole");
    Check(Run(ib, -8, 20, &v) == 20 && v == oob::Verdict::kKept, "below 0 at the start and past at the end: kept");
  }
  {
    std::vector<uint32_t> ib = {0, 1, 2, 500, 501, 502, 3, 4, 5, 600, 601, 602};
    Check(Run(ib, 0, 100, &v) == 4 && v == oob::Verdict::kKept, "interleaved: kept whole");
  }
  {
    std::vector<uint32_t> ib = {0, 1, 2, 3, 4, 5, 6, 7, 999};
    Check(Run(ib, 0, 100, &v) == 2 && v == oob::Verdict::kCut, "only the last past: cut before it");
  }
  {
    std::vector<uint32_t> ib = {999, 1, 2, 3, 4, 5};
    Check(Run(ib, 0, 100, &v) == 2 && v == oob::Verdict::kWhole, "the last in range: whole");
  }
  {
    std::vector<uint32_t> one = {0, 1, 200};
    Check(Run(one, 0, 100, &v) == 0 && v == oob::Verdict::kCut, "one triangle past: none");
    std::vector<uint32_t> none;
    Check(Run(none, 0, 100, &v) == 0 && v == oob::Verdict::kWhole, "no triangle: whole (nothing)");
  }
  std::printf(g_fail ? "%d failed\n" : "all passed\n", g_fail);
  return g_fail ? 1 : 0;
}
