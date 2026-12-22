#pragma once

#include <cstdint>

#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/render/format.h"
#include "renut_engine/gpu/render/render_scale.h"

namespace renut::gpu {

bool LatchGraphicsOptionsLocked();

RenderScale SurfaceRenderScale(const d3d::SurfaceDesc &desc, RenderScale resolution);

plume::RenderFormat SurfaceColorFormat(const d3d::SurfaceDesc &desc);

uint32_t MinAnisotropy();
uint32_t AnisotropyCap();
bool DynamicResolutionOn();
bool DynamicModeOn(bool docked);
int32_t DynamicHeight(bool docked, bool high);
double DynamicGpuMs();
double DynamicUpSeconds();
int32_t DynamicTestSeconds();
int32_t DynamicSteps();
int32_t DynamicStepLines(bool docked);

}
