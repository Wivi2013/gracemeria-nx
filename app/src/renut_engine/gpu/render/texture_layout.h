#pragma once

#include <cstdint>
#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif

#include <rex/types.h>

#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/render/format.h"

namespace renut::gpu {

enum class TextureDimension : u32 {
  Tex1D = 0,
  Tex2D = 1,
  Tex3D = 2,
  Cube = 3,
};

enum class TextureAddress : u32 {
  Wrap = 0,
  Mirror = 1,
  Clamp = 2,
  MirrorOnce = 3,
  BorderHalf = 4,
  MirrorOnceBorderHalf = 5,
  Border = 6,
  MirrorOnceBorder = 7,
};

enum class TextureFilter : u32 {
  Point = 0,
  Linear = 1,
  BaseMap = 2,
};

enum class TextureSign : u32 {
  Unsigned = 0,
  Signed = 1,
  Biased = 2,
  Gamma = 3,
};

struct TextureFetch {
  u32 dword[6] = {};

  static TextureFetch FromGuest(const d3d::TextureFetchConstant &guest) {
    TextureFetch fetch;
#if defined(__aarch64__) && defined(__ARM_NEON)
    const uint8_t *g = reinterpret_cast<const uint8_t *>(&guest);
    vst1q_u32(fetch.dword, vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(g))));
    vst1_u32(fetch.dword + 4, vreinterpret_u32_u8(vrev32_u8(vld1_u8(g + 16))));
#else
    for (u32 i = 0; i < 6; ++i)
      fetch.dword[i] = guest.dword[i];
#endif
    return fetch;
  }
  static TextureFetch FromHeader(const d3d::TextureFetchConstant &header);

  u32 Type() const { return dword[0] & 3; }
  bool IsTexture() const { return Type() == 2; }
  TextureSign Sign(u32 component) const {
    return TextureSign((dword[0] >> (2 + 2 * component)) & 3);
  }
  TextureAddress Address(u32 axis) const {
    return TextureAddress((dword[0] >> (10 + 3 * axis)) & 7);
  }
  u32 PitchTexels() const { return ((dword[0] >> 22) & 0x1FF) << 5; }
  bool Tiled() const { return (dword[0] >> 31) != 0; }

  GpuTextureFormat Format() const { return GpuTextureFormat(dword[1] & 0x3F); }
  u32 Endian() const { return (dword[1] >> 6) & 3; }
  bool Stacked() const { return (dword[1] >> 10) & 1; }
  u32 BasePage() const { return dword[1] >> 12; }

  u32 Swizzle() const { return (dword[3] >> 1) & 0xFFF; }
  int ExpAdjust() const { return int32_t(dword[3] << 13) >> 26; }
  TextureFilter MagFilter() const { return TextureFilter((dword[3] >> 19) & 3); }
  TextureFilter MinFilter() const { return TextureFilter((dword[3] >> 21) & 3); }
  TextureFilter MipFilter() const { return TextureFilter((dword[3] >> 23) & 3); }
  u32 Anisotropy() const { return (dword[3] >> 25) & 7; }
  bool Border() const { return (dword[3] >> 31) != 0; }

  TextureFilter VolumeMagFilter() const { return TextureFilter(dword[4] & 1); }
  TextureFilter VolumeMinFilter() const { return TextureFilter((dword[4] >> 1) & 1); }
  u32 MinMipLevel() const { return (dword[4] >> 2) & 0xF; }
  u32 MaxMipLevel() const { return (dword[4] >> 6) & 0xF; }
  int32_t LodBias() const { return int32_t(dword[4] << 10) >> 22; }

  u32 BorderColor() const { return dword[5] & 3; }
  TextureDimension Dimension() const { return TextureDimension((dword[5] >> 9) & 3); }
  bool PackedMips() const { return (dword[5] >> 11) & 1; }
  u32 MipPage() const { return dword[5] >> 12; }

  void Size(u32 &width, u32 &height, u32 &depth) const;
};

u32 FormatBitsPerPixel(GpuTextureFormat format);
void FormatBlockSize(GpuTextureFormat format, u32 &block_width, u32 &block_height);

struct TextureLevelLayout {
  u32 page = 0;
  u32 offset = 0;
  u32 pitch_texels = 0;
  u32 height = 0;
  u32 depth = 1;
  u32 slice_bytes = 0;
  bool in_tail = false;
  u32 tail_x_blocks = 0, tail_y_blocks = 0, tail_z = 0;
};

TextureLevelLayout GetTextureLevelLayout(const TextureFetch &fetch, u32 level);

void GetTextureDataSizes(const TextureFetch &fetch, u32 &base_bytes, u32 &mip_bytes);

u32 TiledOffset2D(u32 x, u32 y, u32 pitch_blocks, u32 log2_block_bytes);
u32 TiledOffset3D(u32 x, u32 y, u32 z, u32 width_blocks, u32 height_blocks,
                  u32 log2_block_bytes);

constexpr u32 TiledRunBlocks(u32 log2_block_bytes) {
  return log2_block_bytes <= 1 ? 8u : 16u >> log2_block_bytes;
}

}
