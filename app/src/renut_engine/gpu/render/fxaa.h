#pragma once

#include <cstdint>

#include <plume_render_interface.h>

namespace renut::gpu {

struct HostSurface;

bool FxaaAfterPs(uint64_t ps_hash);

bool FxaaRunLocked(HostSurface *surface, bool into_texture, uint32_t *slot);

int FxaaCopyMode();
bool FxaaMaskedLocked(HostSurface *ui, uint32_t source_slot);
plume::RenderPipeline *FxaaFullPipelineLocked(plume::RenderFormat format);

}
