#include "utility.hlsli"

void main(float4 position : SV_Position)
{
    const float4 colour = g_Textures[NonUniformResourceIndex(g_Push.textureIndex)].Load(int3(int2(position.xy), 0));
    const uint red = uint(saturate(colour.x) * 255.0 + 0.5);
    if ((red & (1u << (uint(g_Push.param0) & 7u))) == 0u)
        discard;
}
