#pragma once

#include <cstdint>

namespace renut::gpu {

constexpr bool DrawWritesStencil(uint32_t depth_control, uint32_t stencil_ref_mask) {
  const bool ops = ((depth_control >> 11) & 0x1FFu) != 0 || ((depth_control & 0x80u) && ((depth_control >> 23) & 0x1FFu) != 0);
  return (depth_control & 1u) && ops && ((stencil_ref_mask >> 16) & 0xFFu) != 0;
}

constexpr bool StencilFromColourWanted(bool has_depth, uint32_t depth_control, uint32_t colour_count) {
  return has_depth && (depth_control & 1u) && colour_count == 0;
}

constexpr bool StencilFromColourDue(uint64_t colour_order, uint64_t depth_order) {
  return colour_order != 0 && colour_order > depth_order;
}

struct StencilFromColourShapes {
  bool other_target, same_width, same_scale, same_host_size, colour_single_sample, colour_rgba8, depth_with_stencil;
};
constexpr bool StencilFromColourFits(const StencilFromColourShapes &s) {
  return s.other_target && s.same_width && s.same_scale && s.same_host_size && s.colour_single_sample &&
         s.colour_rgba8 && s.depth_with_stencil;
}

}
