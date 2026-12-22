#pragma once
#include <cstdint>
#include <deko3d.h>

namespace plume {
struct Deko3DSwapChain;
}

namespace renut::gpu::lsfg_present {
uint32_t Planned(bool unused, uint32_t swap_images);
bool Active();
void Drain();
void SubmitFrame(plume::Deko3DSwapChain *swap, const DkImage &real);
}
