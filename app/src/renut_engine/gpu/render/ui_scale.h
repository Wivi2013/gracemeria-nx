#pragma once

#include <cstdint>

namespace renut::gpu {

struct HostSurface;
}
namespace plume {
struct RenderRect;
struct RenderFramebuffer;
enum class RenderFormat;
}
namespace renut::gpu {

bool UiScaleAfterCompositeLocked(HostSurface *surface, uint32_t source_slot = UINT32_MAX, bool fxaa = false,
                                 uint32_t smaa_weights = UINT32_MAX);
bool UiScaleWillRunLocked(const HostSurface *surface);
bool FxaaToUiLocked(HostSurface *surface);

HostSurface *UiDepthAfterCompositeLocked(HostSurface *depth);
HostSurface *UiDepthPassLocked(HostSurface *depth, bool begin, const plume::RenderRect *rects, uint32_t rect_count);
bool UiDepthCopyLocked(plume::RenderFramebuffer *fb, plume::RenderFormat depth_format, uint32_t source_slot, uint32_t w,
                       uint32_t h, uint32_t source_width = 0, uint32_t source_height = 0);

}
