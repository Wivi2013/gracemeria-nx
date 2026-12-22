#version 450

layout(set = 0, binding = 0) uniform usampler2D source;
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
} c;
layout(location = 0) out uvec4 output_value;

void main() {
  uvec2 pixel = uvec2(gl_FragCoord.xy);
  if (any(greaterThanEqual(pixel, c.target_size))) discard;
  uvec2 physical = pixel << uvec2(c.target_msaa_x, c.target_msaa_y);
  uint tile_target = (physical.y / 16u) * c.pitch_tiles_target + physical.x / 40u;
  if (tile_target < c.tile_target_start || tile_target - c.tile_target_start >= c.tiles_count) discard;
  uint tile_source = c.tile_source_start + (tile_target - c.tile_target_start);
  uvec2 p = uvec2((tile_source % c.pitch_tiles_source) * 40u + physical.x % 40u,
                  (tile_source / c.pitch_tiles_source) * 16u + physical.y % 16u) >>
            uvec2(c.source_msaa_x, c.source_msaa_y);
  output_value = any(greaterThanEqual(p, c.source_size)) ? uvec4(0u) : texelFetch(source, ivec2(p), 0);
}
