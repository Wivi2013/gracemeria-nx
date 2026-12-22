#include "../../../../../thirdparty/reblue-XenosRecomp/XenosRecomp/renut_interpolators.h"

struct Vertex
{
    float4 position : SV_Position;
    float4 texcoord[16] : TEXCOORD0;
    float4 color[2] : COLOR0;
    float4 normal[3] : NORMAL0;
    float4 tangent : TANGENT0;
    float4 binormal : BINORMAL0;
    float4 fog : FOG0;
    float4 position2 : POSITION2;
#if RENUT_INTERPOLATOR_POSITION1
    float4 position1 : POSITION1;
#endif
#if RENUT_INTERPOLATOR_TANGENT1
    float4 tangent1 : TANGENT1;
#endif
#if RENUT_INTERPOLATOR_COLOR2_4
    float4 color2_4[3] : COLOR2;
#endif
    float2 pointCoord : POINTCOORD;
    float pointSize : POINTSIZE;
    float clipDistance : SV_ClipDistance0;
};

#if defined(RENUT_GS_LEAN)
struct OutVertex
{
    float4 position : SV_Position;
    [[vk::location(23)]] float4 fog : FOG0;
    [[vk::location(26)]] float2 pointCoord : POINTCOORD;
#if !defined(RENUT_GS_NO_CLIP)
    float clipDistance : SV_ClipDistance0;
#endif
};

OutVertex Out(Vertex v)
{
    OutVertex o;
    o.position = v.position;
    o.fog = v.fog;
    o.pointCoord = v.pointCoord;
#if !defined(RENUT_GS_NO_CLIP)
    o.clipDistance = v.clipDistance;
#endif
    return o;
}
#elif defined(RENUT_GS_NO_CLIP)
struct OutVertex
{
    float4 position : SV_Position;
    float4 texcoord[16] : TEXCOORD0;
    float4 color[2] : COLOR0;
    float4 normal[3] : NORMAL0;
    float4 tangent : TANGENT0;
    float4 binormal : BINORMAL0;
    float4 fog : FOG0;
    float4 position2 : POSITION2;
#if RENUT_INTERPOLATOR_POSITION1
    float4 position1 : POSITION1;
#endif
#if RENUT_INTERPOLATOR_TANGENT1
    float4 tangent1 : TANGENT1;
#endif
#if RENUT_INTERPOLATOR_COLOR2_4
    float4 color2_4[3] : COLOR2;
#endif
    float2 pointCoord : POINTCOORD;
    float pointSize : POINTSIZE;
};

OutVertex Out(Vertex v)
{
    OutVertex o;
    o.position = v.position;
    o.texcoord = v.texcoord;
    o.color = v.color;
    o.normal = v.normal;
    o.tangent = v.tangent;
    o.binormal = v.binormal;
    o.fog = v.fog;
    o.position2 = v.position2;
#if RENUT_INTERPOLATOR_POSITION1
    o.position1 = v.position1;
#endif
#if RENUT_INTERPOLATOR_TANGENT1
    o.tangent1 = v.tangent1;
#endif
#if RENUT_INTERPOLATOR_COLOR2_4
    o.color2_4 = v.color2_4;
#endif
    o.pointCoord = v.pointCoord;
    o.pointSize = v.pointSize;
    return o;
}
#else
typedef Vertex OutVertex;
Vertex Out(Vertex v) { return v; }
#endif

#if defined(__spirv__) && defined(BANJO_DEKO3D)
struct BanjoSharedConstants { float4 v[84]; };
[[vk::binding(0, 7)]] ConstantBuffer<BanjoSharedConstants> g_BanjoShared;

float4 PointState() { return g_BanjoShared.v[82]; }
float4 ViewportState() { return g_BanjoShared.v[83]; }

static const float kUp = 1.0;
#elif defined(__spirv__)
struct PushConstants
{
    uint64_t VertexShaderConstants;
    uint64_t PixelShaderConstants;
    uint64_t SharedConstants;
};
[[vk::push_constant]] ConstantBuffer<PushConstants> g_PushConstants;

float4 PointState() { return vk::RawBufferLoad<float4>(g_PushConstants.SharedConstants + 1312, 16); }
float4 ViewportState() { return vk::RawBufferLoad<float4>(g_PushConstants.SharedConstants + 1328, 16); }

static const float kUp = -1.0;
#else
cbuffer SharedConstants : register(b2, space4)
{
    float4 g_PointState : packoffset(c82);
    float4 g_ViewportState : packoffset(c83);
};

float4 PointState() { return g_PointState; }
float4 ViewportState() { return g_ViewportState; }

static const float kUp = 1.0;
#endif

[maxvertexcount(4)]
void main(point Vertex input[1], inout TriangleStream<OutVertex> output)
{
    const Vertex v = input[0];
    if (v.pointSize < 0.0)
        return;

    const float4 state = PointState();
    float2 size = v.pointSize > 0.0 ? v.pointSize.xx : state.xy;
    if (state.w > 0.0)
        size = min(size, state.w);
    size = max(size, state.z);

    const float2 half_size = size / ViewportState().xy * v.position.w;
    const float2 corners[4] = { float2(-1.0, 1.0), float2(1.0, 1.0), float2(-1.0, -1.0), float2(1.0, -1.0) };
    const float2 coords[4] = { float2(0.0, 0.0), float2(1.0, 0.0), float2(0.0, 1.0), float2(1.0, 1.0) };
    [unroll] for (uint i = 0; i < 4; ++i)
    {
        OutVertex corner = Out(v);
        corner.position.xy += corners[i] * float2(1.0, kUp) * half_size;
        corner.pointCoord = coords[i];
        output.Append(corner);
    }
}
