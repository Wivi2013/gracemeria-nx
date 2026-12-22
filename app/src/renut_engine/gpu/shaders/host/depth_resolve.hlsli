#define UTILITY_OWN_TEXTURE_TABLE
#include "utility.hlsli"

#if DEPTH_RESOLVE_MS
Texture2DMS<float> g_Depth[] : register(t0, space0);
Texture2DMS<uint> g_Stencil[] : register(t0, space2);
#else
Texture2D<float> g_Depth[] : register(t0, space0);
Texture2D<uint> g_Stencil[] : register(t0, space2);
#endif

struct PSInput
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

#ifndef DEPTH_RESOLVE_FLOAT_ONLY
#define DEPTH_RESOLVE_FLOAT_ONLY 0
#endif

struct PSOutput
{
    float depth : SV_Target0;
#if !DEPTH_RESOLVE_FLOAT_ONLY
    float4 words : SV_Target1;
#endif
};

uint EncodeUnorm24(float depth)
{
    return uint(saturate(depth) * 16777215.0 + 0.5);
}

uint EncodeFloat20e4(float depth)
{
    const float d = clamp(depth, 0.0, 1.99999988);
    if (d < 6.103515625e-5)
        return uint(d * 17179869184.0);
    const uint bits = asuint(d);
    return (((bits >> 23) - 112) << 20) | ((bits >> 3) & 0xFFFFF);
}

PSOutput main(PSInput input)
{
    const int2 texel = int2(input.position.xy) + int2(g_Push.translate);
    const uint index = NonUniformResourceIndex(g_Push.textureIndex);
#if DEPTH_RESOLVE_FLOAT_ONLY
    PSOutput floatOnly;
#if DEPTH_RESOLVE_MS
    floatOnly.depth = g_Depth[index].Load(texel, 0);
#else
    floatOnly.depth = g_Depth[index].Load(int3(texel, 0));
#endif
    return floatOnly;
#else
    uint stencil = 0;
#if DEPTH_RESOLVE_MS
    const float depth = g_Depth[index].Load(texel, 0);
    if (g_Push.param1 != 0.0)
        stencil = g_Stencil[NonUniformResourceIndex(g_Push.samplerIndex)].Load(texel, 0) & 0xFF;
#else
    const float depth = g_Depth[index].Load(int3(texel, 0));
    if (g_Push.param1 != 0.0)
        stencil = g_Stencil[NonUniformResourceIndex(g_Push.samplerIndex)].Load(int3(texel, 0)) & 0xFF;
#endif
    const uint word = ((g_Push.param0 != 0.0 ? EncodeFloat20e4(depth) : EncodeUnorm24(depth)) << 8) | stencil;

    PSOutput output;
    output.depth = depth;
    output.words = float4(word & 0xFF, (word >> 8) & 0xFF, (word >> 16) & 0xFF, word >> 24) / 255.0;
    return output;
#endif
}
