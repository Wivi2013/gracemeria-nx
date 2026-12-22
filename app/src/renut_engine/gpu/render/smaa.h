#pragma once

#include <cstdint>

namespace renut::gpu {

struct HostSurface;

bool SmaaAfterPs(uint64_t ps_hash);
bool CompositePs(uint64_t ps_hash);
bool SmaaOnlyCompositePs(uint64_t ps_hash);

bool SmaaRunLocked(HostSurface *surface, bool fused = false, uint32_t *weights_slot = nullptr);

}
