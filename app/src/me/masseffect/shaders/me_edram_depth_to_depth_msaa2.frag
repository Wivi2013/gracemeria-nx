#version 450

layout(set = 0, binding = 0) uniform sampler2DMS source_depth;
layout(set = 0, binding = 1) uniform usampler2DMS source_stencil;
layout(push_constant) uniform Constants {
  uvec2 source_size;
  uvec2 target_size;
  uint pitch_tiles_source;
  uint pitch_tiles_target;
  uint tile_source_start;
  uint tile_target_start;
  uint tiles_count;
  uint source_format;
  uint target_format;
  uint source_64bpp;
  uint target_64bpp;
  uint source_msaa_x, source_msaa_y;
  uint target_msaa_x, target_msaa_y;
  uint stencil_mask;
} c;
layout(constant_id = 0) const bool kCheckImages = true;

void main() {
  if ((c.source_format != 0u && c.source_format != 1u && c.source_format != 257u) ||
      c.source_format != c.target_format || c.source_64bpp != 0u || c.target_64bpp != 0u ||
      c.source_msaa_x != 0u || c.target_msaa_x != 0u ||
      c.source_msaa_y != 1u || c.target_msaa_y != 1u ||
      c.pitch_tiles_source == 0u || c.pitch_tiles_target == 0u ||
      c.pitch_tiles_source > 2048u || c.pitch_tiles_target > 2048u ||
      c.tiles_count == 0u || c.tiles_count > 2048u ||
      c.tile_source_start >= 2048u || c.tile_target_start >= 2048u ||
      c.tiles_count > 2048u - c.tile_source_start ||
      c.tiles_count > 2048u - c.tile_target_start ||
      (c.stencil_mask != 0u &&
       (c.stencil_mask > 128u || (c.stencil_mask & (c.stencil_mask - 1u)) != 0u))) discard;
  if (kCheckImages && (textureSamples(source_depth) != 2 || textureSamples(source_stencil) != 2 ||
      any(notEqual(uvec2(textureSize(source_depth)), c.source_size)) ||
      any(notEqual(uvec2(textureSize(source_stencil)), c.source_size)))) discard;
  uvec2 pixel = uvec2(gl_FragCoord.xy);
  if (any(greaterThanEqual(pixel, c.target_size))) discard;
  uint sample_host = uint(gl_SampleID);
  if (sample_host > 1u) discard;
  uvec2 physical = uvec2(pixel.x, pixel.y * 2u + (sample_host ^ 1u));
  uint tile = (physical.y / 16u) * c.pitch_tiles_target + physical.x / 80u;
  if (tile < c.tile_target_start || tile - c.tile_target_start >= c.tiles_count) discard;
  uint source_tile = c.tile_source_start + tile - c.tile_target_start;
  uvec2 source_physical = uvec2((source_tile % c.pitch_tiles_source) * 80u + physical.x % 80u,
                               (source_tile / c.pitch_tiles_source) * 16u + physical.y % 16u);
  ivec2 source_pixel = ivec2(source_physical.x, source_physical.y / 2u);
  if (any(greaterThanEqual(uvec2(source_pixel), c.source_size))) discard;
  int source_sample = int((source_physical.y & 1u) ^ 1u);
  uint stencil = texelFetch(source_stencil, source_pixel, source_sample).r & 255u;
  if (c.stencil_mask != 0u && (stencil & c.stencil_mask) == 0u) discard;
  gl_FragDepth = texelFetch(source_depth, source_pixel, source_sample).r;
}
