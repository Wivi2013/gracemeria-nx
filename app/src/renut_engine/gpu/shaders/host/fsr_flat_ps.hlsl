#include "utility.hlsli"

struct FlatOutput
{
    float4 easu : SV_Target0;
    float4 ui : SV_Target1;
    float depth : SV_Depth;
};

FlatOutput main(float4 position : SV_Position, float2 uv : TEXCOORD0)
{
    Texture2D<float4> tex = g_Textures[g_Push.textureIndex];
    SamplerState smp = g_Samplers[g_Push.samplerIndex];
    const float2 rcpIn = g_Push.scale;
    const float flat = g_Push.param0;
    const uint4 con0 = asuint(float4(g_Push.translate, 0.5 * g_Push.translate - 0.5));
    const uint4 con1 = asuint(float4(rcpIn, rcpIn.x, -rcpIn.y));
    const uint4 con2 = asuint(float4(-rcpIn.x, 2.0 * rcpIn.y, rcpIn.x, 2.0 * rcpIn.y));
    const uint4 con3 = asuint(float4(0.0, 4.0 * rcpIn.y, 0.0, 0.0));
    const float2 pp = float2(uint2(position.xy)) * asfloat(con0.xy) + asfloat(con0.zw);
    const float2 fp = floor(pp);
    const float2 p0 = fp * asfloat(con1.xy) + asfloat(con1.zw);
    const float2 p1 = p0 + asfloat(con2.xy);
    const float2 p2 = p0 + asfloat(con2.zw);
    const float2 p3 = p0 + asfloat(con3.xy);
    const float4 bczzG = tex.GatherGreen(smp, p0);
    const float4 ijfeG = tex.GatherGreen(smp, p1);
    const float4 klhgG = tex.GatherGreen(smp, p2);
    const float4 zzonG = tex.GatherGreen(smp, p3);
    const float gMax = max(max(max(max(bczzG.x, bczzG.y), max(zzonG.z, zzonG.w)), max(ijfeG.x, ijfeG.y)),
                           max(max(ijfeG.z, ijfeG.w), max(max(klhgG.x, klhgG.y), max(klhgG.z, klhgG.w))));
    const float gMin = min(min(min(min(bczzG.x, bczzG.y), min(zzonG.z, zzonG.w)), min(ijfeG.x, ijfeG.y)),
                           min(min(ijfeG.z, ijfeG.w), min(min(klhgG.x, klhgG.y), min(klhgG.z, klhgG.w))));
    const bool easu = !(gMax - gMin < flat);
    const float2 outSize = 1.0 / (rcpIn * g_Push.translate);
    const bool edge = position.x < 1.0 || position.y < 1.0 || position.x > outSize.x - 1.0 || position.y > outSize.y - 1.0;
    const bool rcas = edge || !(gMax - gMin < flat - (1.0 / 512.0));
    FlatOutput output;
    output.easu = tex.SampleLevel(smp, uv, 0);
    output.ui = output.easu;
    output.depth = easu ? 1.0 : (rcas ? 0.5 : 0.0);
    return output;
}
