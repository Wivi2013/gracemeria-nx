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

#define H2_ADD 0u
#define H2_MUL 1u
#define H2_FMA 2u
#define H2_F32 1u
#define H2_YY 3u
#define H2_SWA(s) ((s) << 2)
#define H2_SWB(s) ((s) << 4)
#define H2_SWC(s) ((s) << 10)
#define H2_NEGB 128u
#define H2_OUTF 16384u
#define H2_SAT 65536u
#define FU(x) floatBitsToUint(x)
#define UF(x) uintBitsToFloat(x)

#define H2_PACK 32768u
float h2x(uint p) { return UF(dk_h2op(H2_ADD | H2_OUTF, p, 0u, 0u)); }
float h2y(uint p) { return UF(dk_h2op(H2_ADD | H2_OUTF | H2_SWA(H2_YY), p, 0u, 0u)); }
float h2sum(uint p) { return UF(dk_h2op(H2_ADD | H2_OUTF | H2_SWB(H2_YY), p, p, 0u)); }
float rcpLo(float x) { return uintBitsToFloat(0x7ef07ebbu - floatBitsToUint(x)); }
float rsqLo(float x) { return uintBitsToFloat(0x5f347d74u - (floatBitsToUint(x) >> 1u)); }

void main()
{
    vec4 bilinear = textureLod(dk_src, in_var_TEXCOORD0, 0.0);
    vec2 rcpIn = g_Push.scale;
    vec2 pp = gl_FragCoord.xy * g_Push.translate - 0.5;
    vec2 fp = floor(pp);
    pp -= fp;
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
    vec3 f3 = vec3(h2x(feR), h2x(feG), h2x(feB)), g3 = vec3(h2y(hgR), h2y(hgG), h2y(hgB));
    vec3 j3 = vec3(h2y(ijR), h2y(ijG), h2y(ijB)), k3 = vec3(h2x(klR), h2x(klG), h2x(klB));
    vec3 min4 = min(min(f3, g3), min(j3, k3));
    vec3 max4 = max(max(f3, g3), max(j3, k3));
    vec3 range4 = max4 - min4;
    if (max(max(range4.r, range4.g), range4.b) < g_Push.param0) {
        out_var_SV_Target0 = bilinear;
        return;
    }
    GH1(p0, 1, bcG)
    GH1(p3, 1, noG)
    GH1(p0, 0, bcR)
    GH1(p0, 2, bcB)
    GH1(p3, 0, noR)
    GH1(p3, 2, noB)
#define LUMA(R, G, B) dk_h2op(H2_FMA | H2_SWB(H2_F32), dk_h2op(H2_ADD, R, B, 0u), FU(0.5), G)
    uint bcL = LUMA(bcR, bcG, bcB), ijL = LUMA(ijR, ijG, ijB), feL = LUMA(feR, feG, feB);
    uint klL = LUMA(klR, klG, klB), hgL = LUMA(hgR, hgG, hgB), noL = LUMA(noR, noG, noB);
    float bL = h2x(bcL), cL = h2y(bcL), iL = h2x(ijL), jL = h2y(ijL), fL = h2x(feL), eL = h2y(feL);
    float kL = h2x(klL), lL = h2y(klL), hL = h2x(hgL), gL = h2y(hgL), nL = h2x(noL), oL = h2y(noL);
    float gf = gL - fL, fe = fL - eL, jf = jL - fL, fb = fL - bL;
    float hg = hL - gL, kg = kL - gL, gc = gL - cL;
    float kj = kL - jL, ji = jL - iL, nj = nL - jL;
    float lk = lL - kL, ok = oL - kL;
    float ix = 1.0 - pp.x, iy = 1.0 - pp.y;
    float wS = ix * iy, wT = pp.x * iy, wU = ix * pp.y, wV = pp.x * pp.y;
    float dXS = gL - eL, dYS = jL - bL;
    float lXS = clamp(abs(dXS) * rcpLo(max(abs(gf), abs(fe))), 0.0, 1.0);
    float lYS = clamp(abs(dYS) * rcpLo(max(abs(jf), abs(fb))), 0.0, 1.0);
    float dXT = hL - fL, dYT = kL - cL;
    float lXT = clamp(abs(dXT) * rcpLo(max(abs(hg), abs(gf))), 0.0, 1.0);
    float lYT = clamp(abs(dYT) * rcpLo(max(abs(kg), abs(gc))), 0.0, 1.0);
    float dXU = kL - iL, dYU = nL - fL;
    float lXU = clamp(abs(dXU) * rcpLo(max(abs(kj), abs(ji))), 0.0, 1.0);
    float lYU = clamp(abs(dYU) * rcpLo(max(abs(nj), abs(jf))), 0.0, 1.0);
    float dXV = lL - jL, dYV = oL - gL;
    float lXV = clamp(abs(dXV) * rcpLo(max(abs(lk), abs(kj))), 0.0, 1.0);
    float lYV = clamp(abs(dYV) * rcpLo(max(abs(ok), abs(kg))), 0.0, 1.0);
    vec2 dir = vec2(dXS * wS + dXT * wT + dXU * wU + dXV * wV, dYS * wS + dYT * wT + dYU * wU + dYV * wV);
    float len = (lXS * lXS + lYS * lYS) * wS + (lXT * lXT + lYT * lYT) * wT + (lXU * lXU + lYU * lYU) * wU +
                (lXV * lXV + lYV * lYV) * wV;
    vec2 dir2 = dir * dir;
    float dirR = dir2.x + dir2.y;
    bool zro = dirR < (1.0 / 32768.0);
    dirR = zro ? 1.0 : rsqLo(dirR);
    dir.x = zro ? 1.0 : dir.x;
    dir *= dirR;
    len = len * 0.5;
    len *= len;
    float stretch = (dir.x * dir.x + dir.y * dir.y) * rcpLo(max(abs(dir.x), abs(dir.y)));
    vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
    float q = lob * inversesqrt(lob);
    float lx = len2.x * q, ly = len2.y * q;
    float dxX = dir.x * lx, dyX = dir.y * lx, dxY = -dir.y * ly, dyY = dir.x * ly;
    float K = 0.5 / lob;
    float X0 = -(pp.x * dxX + pp.y * dyX), Y0 = -(pp.x * dxY + pp.y * dyY);
    float Xm = X0 - dyX, Ym = Y0 - dyY, Xp = X0 + dyX, Yp = Y0 + dyY, Xpp = Xp + dyX, Ypp = Yp + dyY;
    uint aR = 0u, aG = 0u, aB = 0u, aW = 0u;
#define PAIR(CX, XB, YB, R, G, B) { \
    uint vX = dk_h2op(H2_FMA | H2_SWB(H2_F32) | H2_SWC(H2_F32), CX, FU(dxX), FU(XB)); \
    uint vY = dk_h2op(H2_FMA | H2_SWB(H2_F32) | H2_SWC(H2_F32), CX, FU(dxY), FU(YB)); \
    uint s = dk_h2op(H2_FMA | H2_SAT, vX, vX, dk_h2op(H2_MUL, vY, vY, 0u)); \
    uint t = dk_h2op(H2_ADD | H2_SWB(H2_F32) | H2_NEGB, s, FU(1.0), 0u); \
    uint u = dk_h2op(H2_FMA | H2_SWB(H2_F32) | H2_SWC(H2_F32), s, FU(K), FU(-1.25)); \
    uint wb = dk_h2op(H2_FMA | H2_SWC(H2_F32), u, u, FU(-0.5625)); \
    uint w = dk_h2op(H2_MUL, dk_h2op(H2_MUL, wb, t, 0u), t, 0u); \
    aR = dk_h2op(H2_FMA, R, w, aR); aG = dk_h2op(H2_FMA, G, w, aG); aB = dk_h2op(H2_FMA, B, w, aB); \
    aW = dk_h2op(H2_ADD, w, aW, 0u); }
    PAIR(0x3C000000u, Xm, Ym, bcR, bcG, bcB)
    PAIR(0x0000BC00u, Xp, Yp, ijR, ijG, ijB)
    PAIR(0xBC000000u, X0, Y0, feR, feG, feB)
    PAIR(0x40003C00u, Xp, Yp, klR, klG, klB)
    PAIR(0x3C004000u, X0, Y0, hgR, hgG, hgB)
    PAIR(0x3C000000u, Xpp, Ypp, noR, noG, noB)
    vec3 aC = vec3(h2sum(aR), h2sum(aG), h2sum(aB));
    out_var_SV_Target0 = vec4(min(max4, max(min4, aC * (1.0 / h2sum(aW)))), bilinear.a);
}
