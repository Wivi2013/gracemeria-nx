#include "utility.hlsli"

static const float kFxaaEdgeSharpness = 8.0;

float3 FxaaEdgeTexel(Texture2D<float4> tex, SamplerState smp, float2 uv, float2 rcp)
{
    const float4 ul = tex.GatherGreen(smp, uv - 0.5 * rcp);
    const float4 lr = tex.GatherGreen(smp, uv + 0.5 * rcp);
    const float lumaNw = dot(ul, 0.25);
    const float lumaSe = dot(lr, 0.25);
    const float lumaNe = tex.SampleLevel(smp, uv + 0.5 * float2(rcp.x, -rcp.y), 0).g + (1.0 / 384.0);
    const float lumaSw = tex.SampleLevel(smp, uv + 0.5 * float2(-rcp.x, rcp.y), 0).g;
    const float lumaMax = max(max(lumaNw, lumaSw), max(lumaNe, lumaSe));
    const float lumaMin = min(min(lumaNw, lumaSw), min(lumaNe, lumaSe));
    const float dirSwMinusNe = lumaSw - lumaNe;
    const float dirSeMinusNw = lumaSe - lumaNw;
    const float2 dir = float2(dirSwMinusNe + dirSeMinusNw, dirSwMinusNe - dirSeMinusNw);
    const float dirLen2 = dot(dir, dir);
    [branch] if (dirLen2 < 1e-12)
        return tex.SampleLevel(smp, uv, 0).rgb;
    const float2 dir1 = dir * rsqrt(dirLen2);
    const float4 rgbyN1 = tex.SampleLevel(smp, uv - dir1 * (0.5 * rcp), 0);
    const float4 rgbyP1 = tex.SampleLevel(smp, uv + dir1 * (0.5 * rcp), 0);
    const float dirAbsMinTimesC = max(min(abs(dir1.x), abs(dir1.y)) * kFxaaEdgeSharpness, 1e-6);
    const float2 dir2 = clamp(dir1 / dirAbsMinTimesC, -2.0, 2.0);
    const float4 rgbyN2 = tex.SampleLevel(smp, uv - dir2 * (2.0 * rcp), 0);
    const float4 rgbyP2 = tex.SampleLevel(smp, uv + dir2 * (2.0 * rcp), 0);
    const float4 rgbyA = rgbyN1 + rgbyP1;
    float4 rgbyB = (rgbyN2 + rgbyP2) * 0.25 + rgbyA * 0.25;
    if (rgbyB.g < lumaMin || rgbyB.g > lumaMax)
        rgbyB = rgbyA * 0.5;
    return rgbyB.rgb;
}

bool FxaaFlat(float m, float n, float w, float e, float s)
{
    const float lumaMax5 = max(max(max(n, s), max(w, e)), m);
    const float lumaMin5 = min(min(min(n, s), min(w, e)), m);
    return lumaMax5 - lumaMin5 < max(g_Push.param1, lumaMax5 * g_Push.param0);
}

float4 main(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    Texture2D<float4> tex = g_Textures[g_Push.textureIndex];
    SamplerState smp = g_Samplers[g_Push.samplerIndex];
    const float2 rcp = g_Push.scale;
    const float4 bilinear = tex.SampleLevel(smp, uv, 0);
    const float2 p = uv * g_Push.translate - 0.5;
    const float2 fp = floor(p);
    const float2 fr = p - fp;
    const float4 bc = tex.GatherGreen(smp, (fp + float2(1.0, -1.0)) * rcp);
    const float4 ijfe = tex.GatherGreen(smp, (fp + float2(0.0, 1.0)) * rcp);
    const float4 klhg = tex.GatherGreen(smp, (fp + float2(2.0, 1.0)) * rcp);
    const float4 no = tex.GatherGreen(smp, (fp + float2(1.0, 2.0)) * rcp);
    const float b = bc.x, c = bc.y, i = ijfe.x, j = ijfe.y, f = ijfe.z, e = ijfe.w;
    const float k = klhg.x, l = klhg.y, h = klhg.z, g = klhg.w, n = no.x, o = no.y;
    const bool flatF = FxaaFlat(f, b, e, g, j);
    const bool flatG = FxaaFlat(g, c, f, h, k);
    const bool flatJ = FxaaFlat(j, f, i, k, n);
    const bool flatK = FxaaFlat(k, g, j, l, o);
    [branch] if (flatF && flatG && flatJ && flatK)
        return bilinear;
    const float2 uvF = (fp + 0.5) * rcp;
    const float3 cF = flatF ? tex.SampleLevel(smp, uvF, 0).rgb : FxaaEdgeTexel(tex, smp, uvF, rcp);
    const float3 cG = flatG ? tex.SampleLevel(smp, uvF + float2(rcp.x, 0.0), 0).rgb
                            : FxaaEdgeTexel(tex, smp, uvF + float2(rcp.x, 0.0), rcp);
    const float3 cJ = flatJ ? tex.SampleLevel(smp, uvF + float2(0.0, rcp.y), 0).rgb
                            : FxaaEdgeTexel(tex, smp, uvF + float2(0.0, rcp.y), rcp);
    const float3 cK = flatK ? tex.SampleLevel(smp, uvF + rcp, 0).rgb : FxaaEdgeTexel(tex, smp, uvF + rcp, rcp);
    const float3 top = lerp(cF, cG, fr.x);
    const float3 bottom = lerp(cJ, cK, fr.x);
    return float4(lerp(top, bottom, fr.y), bilinear.a);
}
