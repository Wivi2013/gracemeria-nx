#include "utility.hlsli"

int SwapHalfTile(int host_x)
{
    const float scale = max(g_Push.scale.x, 1e-3);
    const int guest = int(floor(float(host_x) / scale));
    const int swapped = (guest % 80) < 40 ? guest + 40 : guest - 40;
    return host_x + int(round(float(swapped - guest) * scale));
}

float DecodeFloat20e4(uint value)
{
    const uint exponent = value >> 20;
    const uint mantissa = value & 0xFFFFF;
    if (exponent == 0)
        return float(mantissa) * (1.0 / 17179869184.0);
    return asfloat(((exponent + 112) << 23) | (mantissa << 3));
}

float main(float4 position : SV_Position) : SV_Depth
{
    if (g_Push.param1 > 0.0)
        return g_Push.param1;
    int2 texel = int2(position.xy) + int2(g_Push.translate);
    texel.x = SwapHalfTile(texel.x);
    const float4 c = g_Textures[NonUniformResourceIndex(g_Push.textureIndex)].Load(int3(texel, 0));
    const uint4 b = uint4(round(saturate(c) * 255.0));
    const uint word = b.x | (b.y << 8) | (b.z << 16) | (b.w << 24);
    if (g_Push.param1 < 0.0 && ((word >> uint(-g_Push.param1 - 1.0)) & 1u) == 0u)
        discard;
    const uint depth24 = word >> 8;
    return g_Push.param0 != 0.0 ? DecodeFloat20e4(depth24) : float(depth24) * (1.0 / 16777215.0);
}
