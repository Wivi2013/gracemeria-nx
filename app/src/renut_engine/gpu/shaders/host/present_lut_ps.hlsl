#include "utility.hlsli"

struct PSInput
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

float4 main(PSInput input) : SV_Target0
{
    const float4 color = g_Textures[NonUniformResourceIndex(g_Push.textureIndex)].Load(int3(int2(input.position.xy), 0));
    const int3 n = int3(round(saturate(color.rgb) * 255.0));
    const uint lut = asuint(g_Push.param1);
    const float2 rg = g_Textures[NonUniformResourceIndex(lut)].Load(int3(n.r, n.g, 0)).rg;
    const float b = g_Textures[NonUniformResourceIndex(lut)].Load(int3(n.b, 0, 0)).b;
    return float4(rg, b, 1.0);
}
