#pragma once

#include <cstdint>
#include <cstring>

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/video.h"
#if defined(PLUME_DEKO3D)
#include "renut_engine/gpu/banjo_renut_record.h"
#endif

namespace renut::gpu {

inline void BindUtilityTextures(plume::RenderCommandList *cmd, const UtilityPush &push, uint32_t count) {
#if defined(PLUME_DEKO3D)
  if (count == 0 || count > 3 || !IsDeko3D())
    return;
  const uint32_t sampler = push.sampler_index << 20;
  uint32_t slots[3] = {push.texture_index, 0, 0};
  std::memcpy(&slots[1], &push.param0, 4);
  std::memcpy(&slots[2], &push.param1, 4);
  for (uint32_t k = 0; k < count; ++k)
    slots[k] |= sampler;
  ::banjo::renut_gpu::record::BindFragmentTextures(cmd, 0, slots, count);
#else
  (void)cmd;
  (void)push;
  (void)count;
#endif
}

}
