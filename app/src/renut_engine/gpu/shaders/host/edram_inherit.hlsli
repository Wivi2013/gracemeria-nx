#if EDRAM_INHERIT_SRC_MS
#define UTILITY_OWN_TEXTURE_TABLE
#endif
#include "utility.hlsli"
#if EDRAM_INHERIT_SRC_MS
Texture2DMS<float4> g_SourceMS[] : register(t0, space0);
#endif

struct EdramSpanFields
{
    uint base;
    uint columns;
    uint samples_x;
    uint samples_y;
    uint tile_width;
};

uint DivideExact(uint value, uint divisor)
{
    return uint(floor((float(value) + 0.5) / float(divisor)));
}

EdramSpanFields UnpackSpan(uint bits)
{
    EdramSpanFields s;
    s.base = bits & 0xFFFu;
    s.columns = (bits >> 12) & 0xFFFu;
    s.samples_x = ((bits >> 24) & 1u) + 1u;
    s.samples_y = ((bits >> 25) & 1u) + 1u;
    s.tile_width = ((bits >> 26) & 1u) != 0u ? 40u : 80u;
    return s;
}

#if EDRAM_INHERIT_DST_MS
float4 main(float4 position : SV_Position, uint sample_index : SV_SampleIndex) : SV_Target0
#else
float4 main(float4 position : SV_Position) : SV_Target0
#endif
{
#if !EDRAM_INHERIT_DST_MS
    const uint sample_index = 0u;
#endif
    const EdramSpanFields dst = UnpackSpan(asuint(g_Push.scale.x));
    const EdramSpanFields src = UnpackSpan(asuint(g_Push.scale.y));
    const uint host_samples = asuint(g_Push.param1);
    const uint dst_host = host_samples & 0xFu;
    const uint src_host = (host_samples >> 4) & 0xFu;
    const uint2 pixel = uint2(position.xy);
    const uint2 dst_shift = uint2(dst.samples_x - 1u, dst.samples_y - 1u);
    uint2 sample_xy = pixel << dst_shift;
    if (dst.samples_x == 2u && dst_host == 2u)
        sample_xy += uint2(sample_index & 1u, sample_index & 1u);
    else if (dst.samples_x == 2u)
        sample_xy += uint2(sample_index & 1u, sample_index >> 1);
    else if (dst.samples_y == 2u)
        sample_xy.y += sample_index & 1u;
    const uint w = dst.tile_width;
    uint tile_x, in_tile_x;
    if (w == 40u)
    {
        tile_x = sample_xy.x / 40u;
        in_tile_x = sample_xy.x - tile_x * 40u;
    }
    else
    {
        tile_x = sample_xy.x / 80u;
        in_tile_x = sample_xy.x - tile_x * 80u;
    }
    const uint tile = (dst.base + (sample_xy.y >> 4) * dst.columns + tile_x) & 2047u;
    const uint2 in_tile = uint2(in_tile_x, sample_xy.y & 15u);
    const uint rel = (tile - src.base) & 2047u;
    const uint src_rows = asuint(g_Push.param0);
    if (src.columns == 0u || rel >= src.columns * src_rows)
        discard;
    const uint src_row = DivideExact(rel, src.columns);
    const uint src_column = rel - src_row * src.columns;
    const uint2 src_sample = uint2(src_column * w + in_tile.x, (src_row << 4) + in_tile.y);
    const uint2 src_pixel = src_sample >> uint2(src.samples_x - 1u, src.samples_y - 1u);
    const uint2 src_size = uint2(asuint(g_Push.translate.x), asuint(g_Push.translate.y));
    if (src_pixel.x >= src_size.x || src_pixel.y >= src_size.y)
        discard;
#if EDRAM_INHERIT_SRC_MS
    uint s = 0u;
    if (src.samples_x == 2u && src_host == 2u)
        s = src_sample.y & 1u;
    else if (src.samples_x == 2u)
        s = (src_sample.x & 1u) | ((src_sample.y & 1u) << 1);
    else if (src.samples_y == 2u)
        s = src_sample.y & 1u;
    return g_SourceMS[NonUniformResourceIndex(g_Push.textureIndex)].Load(int2(src_pixel), int(s));
#else
    return g_Textures[NonUniformResourceIndex(g_Push.textureIndex)].Load(int3(int2(src_pixel), 0));
#endif
}
