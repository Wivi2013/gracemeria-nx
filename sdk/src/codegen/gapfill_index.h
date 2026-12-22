#pragma once
#include <rex/codegen/function_graph.h>

#include <cstdlib>
#include <vector>

#include "gapfill_scan.h"

namespace rex::codegen::detail {

inline bool CodegenPlainScans() {
  static const bool plain = [] {
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#endif
    const char *v = std::getenv("REXGLUE_CODEGEN_PLAIN_SCANS");
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
    return v && *v && *v != '0';
  }();
  return plain;
}

inline std::vector<uint32_t> FindAbsorbedGapFillsPlain(const FunctionGraph& graph) {
  return FindAbsorbedGapFillsPlainOf(graph, FunctionAuthority::GAP_FILL);
}
inline std::vector<uint32_t> FindAbsorbedGapFills(const FunctionGraph& graph) {
  return FindAbsorbedGapFillsOf(graph, FunctionAuthority::GAP_FILL);
}

}
