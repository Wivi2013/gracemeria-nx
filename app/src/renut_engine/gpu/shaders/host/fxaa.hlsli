#include "utility.hlsli"

static const float kFxaaEdgeSharpness = 8.0;

float4 main(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    Texture2D<float4> tex = g_Textures[g_Push.textureIndex];
    SamplerState smp = g_Samplers[g_Push.samplerIndex];
    const float2 rcp = g_Push.scale;

    const float4 ul = tex.GatherGreen(smp, uv - 0.5 * rcp);
    const float4 lr = tex.GatherGreen(smp, uv + 0.5 * rcp);
    const float lumaM = ul.y;
    const float lumaMax5 = max(max(max(ul.z, lr.x), max(ul.x, lr.z)), lumaM);
    const float lumaMin5 = min(min(min(ul.z, lr.x), min(ul.x, lr.z)), lumaM);
    [branch] if (lumaMax5 - lumaMin5 < max(g_Push.param1, lumaMax5 * g_Push.param0))
    {
#if defined(FXAA_IN_PLACE)
        discard;
        return 0.0;
#else
        return tex.SampleLevel(smp, uv, 0);
#endif
    }

    const float lumaNw = dot(ul, 0.25);
    const float lumaSe = dot(lr, 0.25);
    const float lumaNe = tex.SampleLevel(smp, uv + 0.5 * float2(rcp.x, -rcp.y), 0).g + (1.0 / 384.0);
    const float lumaSw = tex.SampleLevel(smp, uv + 0.5 * float2(-rcp.x, rcp.y), 0).g;
    const float lumaMax = max(max(lumaNw, lumaSw), max(lumaNe, lumaSe));
    const float lumaMin = min(min(lumaNw, lumaSw), min(lumaNe, lumaSe));
    const float dirSwMinusNe = lumaSw - lumaNe;
    const float dirSeMinusNw = lumaSe - lumaNw;
    float2 dir = float2(dirSwMinusNe + dirSeMinusNw, dirSwMinusNe - dirSeMinusNw);
    const float dirLen2 = dot(dir, dir);
    [branch] if (dirLen2 < 1e-12)
    {
#if defined(FXAA_IN_PLACE)
        discard;
        return 0.0;
#else
        return tex.SampleLevel(smp, uv, 0);
#endif
    }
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
#if defined(FXAA_IN_PLACE)
    return float4(rgbyB.rgb, 1.0);
#else
    return float4(rgbyB.rgb, tex.SampleLevel(smp, uv, 0).a);
#endif
}
