#include "utility.hlsli"

uint Encode7e3U(float value)
{
    const float v = clamp(value, 0.0, 31.875);
    if (!(v >= 0.25))
        return uint(floor(v * 512.0 + 0.5)) & 0x3FFu;
    const uint u = asuint(v);
    return min(((u + 0x8000u) - (124u << 23u)) >> 16u, 1023u);
}

float4 main(float4 position : SV_Position) : SV_Target0
{
    const int2 texel = int2(position.xy) + int2(g_Push.translate);
    const float4 c = g_Textures[NonUniformResourceIndex(g_Push.textureIndex)].Load(int3(texel, 0));
    const int mode = int(round(g_Push.param0));
    if (mode == 4)
    {
        const uint3 f10 = uint3(Encode7e3U(c.r * g_Push.param1), Encode7e3U(c.g * g_Push.param1),
                                Encode7e3U(c.b * g_Push.param1));
        const uint a2 = uint(round(clamp(c.a, 0.0, 1.0) * 3.0)) & 3u;
        const uint w = f10.r | (f10.g << 10u) | (f10.b << 20u) | (a2 << 30u);
        return float4(asfloat(w), 0.0, 0.0, 1.0);
    }
    const uint w = g_Push.param1 == 1.0 ? asuint(c.r) : asuint(c.r * g_Push.param1);
    return float4(float(w & 0xFFu), float((w >> 8u) & 0xFFu), float((w >> 16u) & 0xFFu), float((w >> 24u) & 0xFFu)) /
           255.0;
}
