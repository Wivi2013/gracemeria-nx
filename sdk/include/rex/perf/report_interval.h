#pragma once

#include <cstdint>

namespace rex::perf {

struct ReportInterval {
  uint64_t measured_at = 0;

  uint64_t Take(uint64_t given, uint64_t now, bool exact) {
    uint64_t r = given;
    if (exact && measured_at != 0 && now > measured_at) r = now - measured_at;
    measured_at = now;
    return r ? r : 1;
  }
};

}
