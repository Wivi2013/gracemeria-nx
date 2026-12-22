#include "utility.hlsli"

float3 SmaaBlendTexel(Texture2D<float4> tex, SamplerState smp, float2 uv, float2 rcp, float4 a)
{
    if (dot(a, float4(1.0, 1.0, 1.0, 1.0)) < 1e-5)
        return tex.SampleLevel(smp, uv, 0).rgb;
    const bool h = max(a.x, a.z) > max(a.y, a.w);
    const float4 offset = h ? float4(a.x, 0.0, a.z, 0.0) : float4(0.0, a.y, 0.0, a.w);
    float2 weight = h ? a.xz : a.yw;
    weight /= dot(weight, float2(1.0, 1.0));
    const float4 coord = mad(offset, float4(rcp, -rcp), uv.xyxy);
    return weight.x * tex.SampleLevel(smp, coord.xy, 0).rgb + weight.y * tex.SampleLevel(smp, coord.zw, 0).rgb;
}

float4 main(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    Texture2D<float4> tex = g_Textures[g_Push.textureIndex];
    Texture2D<float4> wtex = g_Textures[asuint(g_Push.param0)];
    SamplerState smp = g_Samplers[g_Push.samplerIndex];
    const float2 rcp = g_Push.scale;
    const float4 bilinear = tex.SampleLevel(smp, uv, 0);
    const float2 p = uv * g_Push.translate - 0.5;
    const float2 fp = floor(p);
    const float2 fr = p - fp;
    const float4 wA = wtex.GatherAlpha(smp, (fp + float2(2.0, 1.0)) * rcp);
    const float4 wG = wtex.GatherGreen(smp, (fp + float2(1.0, 2.0)) * rcp);
    const float4 wR = wtex.GatherRed(smp, (fp + 1.0) * rcp);
    const float4 wB = wtex.GatherBlue(smp, (fp + 1.0) * rcp);
    const float4 aF = float4(wA.w, wG.w, wB.w, wR.w);
    const float4 aG = float4(wA.z, wG.z, wB.z, wR.z);
    const float4 aJ = float4(wA.x, wG.x, wB.x, wR.x);
    const float4 aK = float4(wA.y, wG.y, wB.y, wR.y);
    [branch] if (dot(aF + aG + aJ + aK, float4(1.0, 1.0, 1.0, 1.0)) < 1e-5)
        return bilinear;
    const float2 uvF = (fp + 0.5) * rcp;
    const float3 cF = SmaaBlendTexel(tex, smp, uvF, rcp, aF);
    const float3 cG = SmaaBlendTexel(tex, smp, uvF + float2(rcp.x, 0.0), rcp, aG);
    const float3 cJ = SmaaBlendTexel(tex, smp, uvF + float2(0.0, rcp.y), rcp, aJ);
    const float3 cK = SmaaBlendTexel(tex, smp, uvF + rcp, rcp, aK);
    return float4(lerp(lerp(cF, cG, fr.x), lerp(cJ, cK, fr.x), fr.y), bilinear.a);
}
