#pragma once

#include <cstdint>

namespace renut::gpu::oob {

enum class Verdict {
  kWhole,
  kCut,
  kKept,
};

template <class IndexFn>
uint32_t CutTriangles(uint32_t triangles, int64_t base, uint32_t limit, IndexFn index, Verdict *verdict) {
  *verdict = Verdict::kWhole;
  if (triangles == 0)
    return 0;
  auto past = [&](uint32_t t) {
    for (uint32_t k = 0; k < 3; ++k) {
      const int64_t vertex = base + int64_t(index(t * 3 + k));
      if (vertex < 0 || vertex >= int64_t(limit))
        return true;
    }
    return false;
  };
  if (!past(triangles - 1))
    return triangles;
  uint32_t first = triangles - 1;
  for (uint32_t t = 0; t < triangles - 1; ++t)
    if (past(t)) {
      first = t;
      break;
    }
  for (uint32_t t = first + 1; t < triangles - 1; ++t)
    if (!past(t)) {
      *verdict = Verdict::kKept;
      return triangles;
    }
  *verdict = Verdict::kCut;
  return first;
}

}
