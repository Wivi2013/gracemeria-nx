#include "utility.hlsli"

struct MarkOutput
{
    float4 color : SV_Target0;
    float depth : SV_Depth;
};

MarkOutput main(float4 position : SV_Position, float2 uv : TEXCOORD0)
{
    Texture2D<float4> tex = g_Textures[g_Push.textureIndex];
    SamplerState smp = g_Samplers[g_Push.samplerIndex];
    const float2 rcp = g_Push.scale;
    const float4 ul = tex.GatherGreen(smp, uv - 0.5 * rcp);
    const float4 lr = tex.GatherGreen(smp, uv + 0.5 * rcp);
    const float lumaM = ul.y;
    const float lumaMax5 = max(max(max(ul.z, lr.x), max(ul.x, lr.z)), lumaM);
    const float lumaMin5 = min(min(min(ul.z, lr.x), min(ul.x, lr.z)), lumaM);
    MarkOutput output;
    output.color = tex.SampleLevel(smp, uv, 0);
    output.depth = lumaMax5 - lumaMin5 < max(g_Push.param1, lumaMax5 * g_Push.param0) ? 0.0 : 1.0;
    return output;
}
