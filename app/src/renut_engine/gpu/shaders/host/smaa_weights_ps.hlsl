#ifndef SMAA_PRESET_HIGH
#define SMAA_PRESET_MEDIUM
#endif
#include "smaa.hlsli"

[earlydepthstencil]
float4 main(SmaaPSInput input) : SV_Target0
{
    float2 pixcoord;
    float4 offset[3];
    SMAABlendingWeightCalculationVS(input.uv, pixcoord, offset);
    return SMAABlendingWeightCalculationPS(input.uv, pixcoord, offset, SmaaTexture(g_Push.textureIndex),
                                           SmaaTexture(asuint(g_Push.param0)), SmaaTexture(asuint(g_Push.param1)),
                                           float4(0.0, 0.0, 0.0, 0.0));
}
