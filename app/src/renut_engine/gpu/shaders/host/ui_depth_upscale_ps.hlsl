#define UTILITY_OWN_TEXTURE_TABLE
#include "utility.hlsli"

Texture2D<float> g_Depth[] : register(t0, space0);

float main(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Depth
{
    const int2 size = int2(g_Push.translate);
    const int2 texel = min(int2(uv * g_Push.translate), size - 1);
    return g_Depth[g_Push.textureIndex].Load(int3(texel, 0));
}
