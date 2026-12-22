#pragma once

#include <cstdint>

#include <plume_render_interface.h>

namespace renut::gpu {

bool GetNativeRenderWindow(plume::RenderWindow &out);

bool GetRenderWindowPixelSize(uint32_t &width, uint32_t &height);

}
