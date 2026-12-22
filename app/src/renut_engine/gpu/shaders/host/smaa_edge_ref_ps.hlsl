#define SMAA_THRESHOLD g_Push.param0
#define SMAA_POINT_FROM_PUSH 1
#include "smaa.hlsli"

float4 main(SmaaPSInput input) : SV_Target0
{
    float4 offset[3];
    SMAAEdgeDetectionVS(input.uv, offset);
    return float4(SMAALumaEdgeDetectionPS(input.uv, offset, SmaaTexture(g_Push.textureIndex)), 0.0, 0.0);
}
