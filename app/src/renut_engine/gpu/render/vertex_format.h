#pragma once

#include <cstdint>
#include <vector>

#include <plume_render_interface.h>

#include <rex/types.h>

namespace renut::gpu {

struct GuestVertexElement {
  be_u16 Stream;
  be_u16 Offset;
  be_u32 Type;
  u8 Method;
  u8 Usage;
  u8 UsageIndex;
  u8 pad;
};
static_assert(sizeof(GuestVertexElement) == 12);

constexpr u32 kDeclTypeUnused = 0xFFFFFFFFu;
constexpr u32 kMaxVertexStreams = 16;
constexpr u32 kZeroStreamSlot = kMaxVertexStreams;
constexpr u32 kZeroStreamSize = 16;

struct DeclType {
  u32 format = 0;
  bool is_signed = false;
  bool is_integer = false;
  u8 swizzle[4] = {0, 1, 2, 3};

  static DeclType Decode(u32 type);
};

u32 BoundDeclType(u32 type);

enum class ElementConversion : u8 {
  Copy32,
  Copy32Masked,
  Copy32Finite,
  ExpandFloat,
};

struct HostVertexElement {
  u32 guest_offset = 0;
  u32 host_offset = 0;
  u32 host_size = 0;
  plume::RenderFormat host_format = plume::RenderFormat::UNKNOWN;
  ElementConversion conversion = ElementConversion::Copy32;
  bool swap_halves = false;
  u32 word_and = ~0u, word_or = 0;
  DeclType type;
  u32 components = 0;
  u8 usage = 0;
  u8 usage_index = 0;
  u32 location = 0;
};

struct HostVertexStream {
  bool used = false;
  u32 host_stride = 0;
  u32 location_mask = 0;
  u32 guest_vertex_bytes = 0;
  std::vector<HostVertexElement> elements;
};

struct HostVertexLayout {
  u32 used_mask = 0;
  HostVertexStream streams[kMaxVertexStreams];
  std::vector<plume::RenderInputElement> input_elements;
};

HostVertexLayout BuildHostVertexLayout(const GuestVertexElement *elements, u32 count);

u32 FetchDeclType(u32 format, bool is_signed, bool is_integer);

void ConvertVertices(const HostVertexStream &stream, const u8 *guest, u32 guest_stride,
                     u32 vertex_count, u32 endian, u8 *host);
void ConvertVertices(const HostVertexElement *elements, u32 element_count, u32 host_stride, const u8 *guest,
                     u32 guest_stride, u32 vertex_count, u32 endian, u8 *host);

const char *UsageSemantic(u8 usage);
bool VertexInputLocation(u8 usage, u8 usage_index, u32 &location);

}
