#include "smaa.hlsli"

[earlydepthstencil]
float4 main(SmaaPSInput input) : SV_Target0
{
    float4 offset;
    SMAANeighborhoodBlendingVS(input.uv, offset);
    return SMAANeighborhoodBlendingPS(input.uv, offset, SmaaTexture(g_Push.textureIndex),
                                      SmaaTexture(asuint(g_Push.param0)));
}
