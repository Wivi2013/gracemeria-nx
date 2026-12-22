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

#if defined(RENUT_GS_NO_CLIP)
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
#if defined(BANJO_DEKO3D) && defined(RENUT_DEKO3D_RECT_CLIP_ONE)
Vertex Out(Vertex v) { v.clipDistance = 1.0; return v; }
#else
Vertex Out(Vertex v) { return v; }
#endif
#endif

Vertex Opposite(Vertex a, Vertex b, Vertex c)
{
    Vertex d;
    d.position = a.position + b.position - c.position;
    [unroll] for (uint i = 0; i < 16; ++i)
        d.texcoord[i] = a.texcoord[i] + b.texcoord[i] - c.texcoord[i];
    [unroll] for (uint j = 0; j < 2; ++j)
        d.color[j] = a.color[j] + b.color[j] - c.color[j];
    [unroll] for (uint k = 0; k < 3; ++k)
        d.normal[k] = a.normal[k] + b.normal[k] - c.normal[k];
    d.tangent = a.tangent + b.tangent - c.tangent;
    d.binormal = a.binormal + b.binormal - c.binormal;
    d.fog = a.fog + b.fog - c.fog;
    d.position2 = a.position2 + b.position2 - c.position2;
#if RENUT_INTERPOLATOR_POSITION1
    d.position1 = a.position1 + b.position1 - c.position1;
#endif
#if RENUT_INTERPOLATOR_TANGENT1
    d.tangent1 = a.tangent1 + b.tangent1 - c.tangent1;
#endif
#if RENUT_INTERPOLATOR_COLOR2_4
    [unroll] for (uint m = 0; m < 3; ++m)
        d.color2_4[m] = a.color2_4[m] + b.color2_4[m] - c.color2_4[m];
#endif
    d.pointCoord = a.pointCoord + b.pointCoord - c.pointCoord;
    d.pointSize = a.pointSize + b.pointSize - c.pointSize;
    d.clipDistance = a.clipDistance + b.clipDistance - c.clipDistance;
    return d;
}

float2 ScreenPosition(float4 pos)
{
    return pos.xy / pos.w;
}

float Skew(float2 p, float2 a, float2 b)
{
    return abs(dot(a - p, b - p));
}

void EmitRectangle(Vertex c, Vertex a, Vertex b, inout TriangleStream<OutVertex> output)
{
    output.Append(Out(c));
    output.Append(Out(a));
    output.Append(Out(b));
    output.Append(Out(Opposite(a, b, c)));
}

[maxvertexcount(4)]
void main(triangle Vertex input[3], inout TriangleStream<OutVertex> output)
{
    const float2 p0 = ScreenPosition(input[0].position);
    const float2 p1 = ScreenPosition(input[1].position);
    const float2 p2 = ScreenPosition(input[2].position);
    const float s0 = Skew(p0, p1, p2);
    const float s1 = Skew(p1, p2, p0);
    const float s2 = Skew(p2, p0, p1);
    uint corner = 0;
    if (s1 < s0 && s1 <= s2)
        corner = 1;
    else if (s2 < s0 && s2 < s1)
        corner = 2;

    if (corner == 0)
        EmitRectangle(input[0], input[1], input[2], output);
    else if (corner == 1)
        EmitRectangle(input[1], input[2], input[0], output);
    else
        EmitRectangle(input[2], input[0], input[1], output);
}
