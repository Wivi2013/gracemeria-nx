#include "utility.hlsli"

float4 main(float4 position : SV_Position) : SV_Target0
{
    const int2 texel = int2(position.xy) + int2(g_Push.translate);
    const float4 c = g_Textures[NonUniformResourceIndex(g_Push.textureIndex)].Load(int3(texel, 0));
    const float3 rgb = select(isnan(c.rgb), float3(0.0, 0.0, 0.0), c.rgb * g_Push.param0);
    return float4(clamp(rgb, 0.0, 31.875), select(isnan(c.a), 0.0, saturate(c.a)));
}
