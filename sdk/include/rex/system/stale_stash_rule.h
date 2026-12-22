#pragma once

#include <cstdint>

namespace rex::system {

enum class StashKind : uint8_t { kUnchecked = 0, kEvent, kMutant, kSemaphore };

constexpr StashKind StashKindOfHeader(int32_t header_type) {
  switch (header_type) {
    case 0:
    case 1:
      return StashKind::kEvent;
    case 2:
      return StashKind::kMutant;
    case 5:
      return StashKind::kSemaphore;
    default:
      return StashKind::kUnchecked;
  }
}

constexpr bool StashAnswers(bool on, StashKind want, bool live, StashKind have) {
  return !on || want == StashKind::kUnchecked || (live && have == want);
}

}
