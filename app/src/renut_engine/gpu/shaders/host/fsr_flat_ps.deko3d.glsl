#version 460
// banjo-dk ubo=0x20 ssbo=0x0 tex=1

layout(std140, binding = 5) uniform type_ConstantBuffer_UtilityPush
{
    vec2 scale;
    vec2 translate;
    uint textureIndex;
    uint samplerIndex;
    float param0;
    float param1;
} g_Push;

layout(binding = 0) uniform sampler2D dk_src;

layout(location = 0) in vec2 in_var_TEXCOORD0;
layout(location = 0) out vec4 out_var_SV_Target0;
layout(location = 1) out vec4 out_var_SV_Target1;

#define H2_ADD 0u
#define H2_YY 3u
#define H2_SWA(s) ((s) << 2)
#define H2_OUTF 16384u
#define H2_PACK 32768u
#define FU(x) floatBitsToUint(x)
#define UF(x) uintBitsToFloat(x)
float h2x(uint p) { return UF(dk_h2op(H2_ADD | H2_OUTF, p, 0u, 0u)); }
float h2y(uint p) { return UF(dk_h2op(H2_ADD | H2_OUTF | H2_SWA(H2_YY), p, 0u, 0u)); }

void main()
{
    vec4 bilinear = textureLod(dk_src, in_var_TEXCOORD0, 0.0);
    vec2 rcpIn = g_Push.scale;
    vec2 pp = gl_FragCoord.xy * g_Push.translate - 0.5;
    vec2 fp = floor(pp);
    vec2 p0 = (fp + vec2(1.0, -1.0)) * rcpIn;
    vec2 p1 = (fp + vec2(0.0, 1.0)) * rcpIn;
    vec2 p2 = (fp + vec2(2.0, 1.0)) * rcpIn;
    vec2 p3 = (fp + vec2(1.0, 2.0)) * rcpIn;
#define GH(P, C, LO, HI) uint LO = 0u, HI = 0u; { vec4 q = textureGather(dk_src, P, C); \
    LO = dk_h2op(H2_PACK, FU(q.x), FU(q.y), 0u); HI = dk_h2op(H2_PACK, FU(q.z), FU(q.w), 0u); }
#define GH1(P, C, LO) uint LO = 0u; { vec4 q = textureGather(dk_src, P, C); LO = dk_h2op(H2_PACK, FU(q.x), FU(q.y), 0u); }
    GH(p1, 1, ijG, feG)
    GH(p2, 1, klG, hgG)
    GH(p1, 0, ijR, feR)
    GH(p1, 2, ijB, feB)
    GH(p2, 0, klR, hgR)
    GH(p2, 2, klB, hgB)
    GH1(p0, 1, bcG)
    GH1(p3, 1, noG)
    vec3 f3 = vec3(h2x(feR), h2x(feG), h2x(feB)), g3 = vec3(h2y(hgR), h2y(hgG), h2y(hgB));
    vec3 j3 = vec3(h2y(ijR), h2y(ijG), h2y(ijB)), k3 = vec3(h2x(klR), h2x(klG), h2x(klB));
    vec3 min4 = min(min(f3, g3), min(j3, k3));
    vec3 max4 = max(max(f3, g3), max(j3, k3));
    vec3 range4 = max4 - min4;
    bool easu = !(max(max(range4.r, range4.g), range4.b) < g_Push.param0);
    float gMax = max(max(max(h2x(bcG), h2y(bcG)), max(h2x(noG), h2y(noG))),
                     max(max(h2y(feG), h2x(ijG)), max(h2x(hgG), h2y(klG))));
    float gMin = min(min(min(h2x(bcG), h2y(bcG)), min(h2x(noG), h2y(noG))),
                     min(min(h2y(feG), h2x(ijG)), min(h2x(hgG), h2y(klG))));
    gMax = max(gMax, max4.g);
    gMin = min(gMin, min4.g);
    vec2 outSize = 1.0 / (rcpIn * g_Push.translate);
    bool edge = gl_FragCoord.x < 1.0 || gl_FragCoord.y < 1.0 || gl_FragCoord.x > outSize.x - 1.0 ||
                gl_FragCoord.y > outSize.y - 1.0;
    bool rcas = edge || !(gMax - gMin < g_Push.param0 - (1.0 / 512.0));
    out_var_SV_Target0 = bilinear;
    out_var_SV_Target1 = bilinear;
    gl_FragDepth = easu ? 1.0 : (rcas ? 0.5 : 0.0);
}
