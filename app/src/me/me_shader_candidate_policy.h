#pragma once

namespace me::native {
constexpr bool ShouldReplaceVertexCandidate(bool has_current, bool current_proven,
                                            bool has_candidate, bool candidate_proven,
                                            bool legacy_allowed) {
  if (!has_candidate) return false;
  if (candidate_proven) return true;
  if (has_current && current_proven) return false;
  return legacy_allowed;
}
}
