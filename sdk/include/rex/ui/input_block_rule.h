#pragma once

#include <cstdint>

namespace rex::ui {

inline bool GameInputBlockHolds(bool blocked, bool draws_reported, int64_t now_ms, int64_t drawn_ms,
                                int64_t limit_ms) {
  if (!blocked)
    return false;
  if (limit_ms <= 0 || !draws_reported || now_ms <= drawn_ms)
    return true;
  return now_ms - drawn_ms <= limit_ms;
}

}
