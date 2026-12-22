#pragma once

#include <cstdint>

namespace renut::gpu {

constexpr bool SplitModeKeys(bool single_set, bool handheld_set, bool docked_set) {
  return !single_set || handheld_set || docked_set;
}

template <class T>
constexpr T PickByMode(bool split, bool docked, T single, T handheld, T docked_value) {
  return !split ? single : docked ? docked_value : handheld;
}

constexpr uint32_t MsaaSamples(int32_t level) {
  return level >= 4 ? 4u : level >= 2 ? 2u : 1u;
}

}
