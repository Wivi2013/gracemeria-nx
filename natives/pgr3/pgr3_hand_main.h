#ifndef PGR3_WM_HELPERS
#define PGR3_WM_HELPERS
namespace pgr3wm {

template <class S>
[[gnu::always_inline]] inline bool W32(S& s, uint8_t* base, uint32_t a, uint32_t v) {
  if (!s.Note(a, 4)) [[unlikely]] return false;
  const uint32_t b = __builtin_bswap32(v);
  std::memcpy(::banjo::hot::Raw(base, a), &b, 4);
  return true;
}
template <class S>
[[gnu::always_inline]] inline bool W32C(S& s, uint8_t* base, uint32_t a, uint32_t v) {
  if (!W32(s, base, a, v)) [[unlikely]] return false;
  ::banjo::hot::Card(base, a, 4);
  return true;
}
template <class S>
[[gnu::always_inline]] inline bool W8C(S& s, uint8_t* base, uint32_t a, uint32_t v) {
  if (!s.Note(a, 1)) [[unlikely]] return false;
  *::banjo::hot::Raw(base, a) = uint8_t(v);
  ::banjo::hot::Card(base, a, 1);
  return true;
}
template <class S>
[[gnu::always_inline]] inline bool W64(S& s, uint8_t* base, uint32_t a, uint64_t v) {
  if (!s.Note(a, 8)) [[unlikely]] return false;
  const uint64_t b = __builtin_bswap64(v);
  std::memcpy(::banjo::hot::Raw(base, a), &b, 8);
  return true;
}
template <class S>
[[gnu::always_inline]] inline bool WBytes(S& s, uint8_t* base, uint32_t a, const void* p, uint32_t n) {
  if (!s.Note(a, n)) [[unlikely]] return false;
  std::memcpy(::banjo::hot::Raw(base, a), p, n);
  return true;
}
[[gnu::always_inline]] inline bool Overlap(uint64_t a, uint64_t n, uint64_t b, uint64_t m) {
  return n != 0 && m != 0 && a < b + m && b < a + n;
}
[[gnu::always_inline]] inline void SetV(PPCVRegister& v, uint32_t e0, uint32_t e1, uint32_t e2, uint32_t e3) {
  v.u32[3] = e0;
  v.u32[2] = e1;
  v.u32[1] = e2;
  v.u32[0] = e3;
}
inline constexpr uint32_t kSign = 0x80000000u;

}
#endif

namespace n_82233B40 {

inline constexpr uint32_t kMatrix = 0x82545610u;
inline constexpr uint32_t kView = 0x8254550Cu;
inline constexpr uint32_t kScale1 = 0x825455D0u;
inline constexpr uint32_t kFlag = 0x82784854u;
inline constexpr uint32_t kMode = 0x82784700u;

[[gnu::always_inline]] inline int32_t Div48(uint32_t diff) {
  const int32_t hi = int32_t((int64_t(int32_t(diff)) * int64_t(0x2AAAAAAB)) >> 32);
  const int32_t q = hi >> 3;
  return int32_t(uint32_t(q) + (uint32_t(q) >> 31));
}

struct Planes {
  uint32_t w[6][4];
#if defined(__aarch64__)
  float32x4_t pa, pb, pc, pd, na, nb, nc;
  float32x4_t qa, qb, qc, qd, ma, mb, mc;
#endif
};

#if defined(__aarch64__)
[[gnu::always_inline]] inline float32x4_t Col(const Planes& f, int i0, int i1, int i2, int i3, int k, uint32_t orr) {
  const uint32_t t[4] = {f.w[i0][k] | orr, f.w[i1][k] | orr, f.w[i2][k] | orr, f.w[i3][k] | orr};
  return vreinterpretq_f32_u32(vld1q_u32(t));
}
#endif

[[gnu::always_inline]] inline void LoadPlanes(uint8_t* base, uint32_t sp1, Planes& f) {
  for (uint32_t k = 0; k < 6; ++k) {
    const uint32_t ea = (sp1 + 128u + 16u * k) & ~15u;
    for (uint32_t j = 0; j < 4; ++j) f.w[k][j] = pgr3::LdW(base, ea + 4u * j);
  }
#if defined(__aarch64__)
  using pgr3wm::kSign;
  f.pa = Col(f, 0, 1, 2, 3, 0, 0);
  f.pb = Col(f, 0, 1, 2, 3, 1, 0);
  f.pc = Col(f, 0, 1, 2, 3, 2, 0);
  f.pd = Col(f, 0, 1, 2, 3, 3, 0);
  f.na = Col(f, 0, 1, 2, 3, 0, kSign);
  f.nb = Col(f, 0, 1, 2, 3, 1, kSign);
  f.nc = Col(f, 0, 1, 2, 3, 2, kSign);
  f.qa = Col(f, 4, 5, 4, 4, 0, 0);
  f.qb = Col(f, 4, 5, 4, 4, 1, 0);
  f.qc = Col(f, 4, 5, 4, 4, 2, 0);
  f.qd = Col(f, 4, 5, 4, 4, 3, 0);
  f.ma = Col(f, 4, 5, 4, 4, 0, kSign);
  f.mb = Col(f, 4, 5, 4, 4, 1, kSign);
  f.mc = Col(f, 4, 5, 4, 4, 2, kSign);
#endif
}

[[gnu::always_inline]] inline void PutPlanes(PPCContext& ctx, const Planes& f) {
  using pgr3wm::kSign;
  using pgr3wm::SetV;
  PPCVRegister* const p[6] = {&ctx.v127, &ctx.v126, &ctx.v125, &ctx.v124, &ctx.v123, &ctx.v122};
  PPCVRegister* const n[6] = {&ctx.v120, &ctx.v119, &ctx.v118, &ctx.v117, &ctx.v116, &ctx.v115};
  for (int k = 0; k < 6; ++k) {
    SetV(*p[k], f.w[k][0], f.w[k][1], f.w[k][2], f.w[k][3]);
    SetV(*n[k], f.w[k][0] | kSign, f.w[k][1] | kSign, f.w[k][2] | kSign, f.w[k][3] | kSign);
  }
  SetV(ctx.v121, 0, 0, 0, 0);
}

[[gnu::always_inline]] inline bool Outside(const Planes& f, uint8_t* base, uint32_t ec, uint32_t ee,
                                           const uint32_t* s7) {
#if defined(__aarch64__)
  const float32x4_t c = pgr3::Ld4(::banjo::hot::Raw(base, ec));
  const float32x4_t e = pgr3::Ld4(::banjo::hot::Raw(base, ee));
  const float32x4_t cx = vdupq_laneq_f32(c, 0), cy = vdupq_laneq_f32(c, 1), cz = vdupq_laneq_f32(c, 2),
                    cw = vdupq_laneq_f32(c, 3);
  const float32x4_t ex = vdupq_laneq_f32(e, 0), ey = vdupq_laneq_f32(e, 1), ez = vdupq_laneq_f32(e, 2);
  const float32x4_t zero = vdupq_n_f32(0.0f);
  const float32x4_t d = vaddq_f32(vaddq_f32(vmulq_f32(f.pd, cw), vmulq_f32(f.pc, cz)),
                                  vaddq_f32(vmulq_f32(f.pb, cy), vmulq_f32(f.pa, cx)));
  const float32x4_t r = vaddq_f32(vaddq_f32(zero, vmulq_f32(f.nc, ez)),
                                  vaddq_f32(vmulq_f32(f.nb, ey), vmulq_f32(f.na, ex)));
  float32x4_t d2 = vaddq_f32(vaddq_f32(vmulq_f32(f.qd, cw), vmulq_f32(f.qc, cz)),
                             vaddq_f32(vmulq_f32(f.qb, cy), vmulq_f32(f.qa, cx)));
  float32x4_t r2 = vaddq_f32(vaddq_f32(zero, vmulq_f32(f.mc, ez)),
                             vaddq_f32(vmulq_f32(f.mb, ey), vmulq_f32(f.ma, ex)));
  if (s7) {
    const float32x4_t sv = vreinterpretq_f32_u32(vld1q_u32(s7));
    const float32x4_t pr = vmulq_f32(c, sv);
    const float32x4_t rv = vrev64q_f32(vextq_f32(pr, pr, 2));
    const float32x4_t h = vpaddq_f32(rv, rv);
    const float32x4_t sum = vpaddq_f32(h, h);
    r2 = vcopyq_laneq_f32(r2, 3, sum, 0);
    d2 = vcopyq_laneq_f32(d2, 3, e, 3);
  }
  const uint32x4_t m = vorrq_u32(vcgtq_f32(r, d), vcgtq_f32(r2, d2));
  return vmaxvq_u32(m) != 0;
#else
  float c[4], e[4];
  for (int j = 0; j < 4; ++j) {
    c[j] = pgr3::Bits(pgr3::LdW(base, ec + 4u * j));
    e[j] = pgr3::Bits(pgr3::LdW(base, ee + 4u * j));
  }
  bool out = false;
  for (int i = 0; i < 6; ++i) {
    const float pa = pgr3::Bits(f.w[i][0]), pb = pgr3::Bits(f.w[i][1]), pc = pgr3::Bits(f.w[i][2]),
                pd = pgr3::Bits(f.w[i][3]);
    const float na = pgr3::Bits(f.w[i][0] | pgr3wm::kSign), nb = pgr3::Bits(f.w[i][1] | pgr3wm::kSign),
                nc = pgr3::Bits(f.w[i][2] | pgr3wm::kSign);
    const float m3 = pd * c[3];
    const float m2 = pc * c[2];
    const float m1 = pb * c[1];
    const float m0 = pa * c[0];
    const float d = (m3 + m2) + (m1 + m0);
    const float k2 = nc * e[2];
    const float k1 = nb * e[1];
    const float k0 = na * e[0];
    const float r = (0.0f + k2) + (k1 + k0);
    out |= r > d;
  }
  if (s7) {
    const float m3 = c[3] * pgr3::Bits(s7[3]);
    const float m2 = c[2] * pgr3::Bits(s7[2]);
    const float m1 = c[1] * pgr3::Bits(s7[1]);
    const float m0 = c[0] * pgr3::Bits(s7[0]);
    const float sum = (m3 + m2) + (m1 + m0);
    out |= sum > e[3];
  }
  return out;
#endif
}

template <class C, class S>
inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!On(kN82233B40)) [[unlikely]] return false;
  using pgr3::LdB;
  using pgr3::LdH;
  using pgr3::LdW;
  const uint64_t r25 = ctx.r3.u64;
  const uint32_t sp0 = ctx.r1.u32;
  const uint32_t save = sp0 - 64u;
  const uint32_t sp1 = sp0 - 512u;
  s.Hand(kN82233B40, 1);

  {
    PPCVRegister* const v[14] = {&ctx.v114, &ctx.v115, &ctx.v116, &ctx.v117, &ctx.v118, &ctx.v119, &ctx.v120,
                                 &ctx.v121, &ctx.v122, &ctx.v123, &ctx.v124, &ctx.v125, &ctx.v126, &ctx.v127};
    for (uint32_t k = 0; k < 14; ++k) {
      const uint32_t ea = (save - 224u + 16u * k) & ~15u;
      if (!s.Note(ea, 16)) [[unlikely]] return true;
      ::banjo::hot::Card(base, ea, 16);
      simde_mm_store_si128((simde__m128i*)REX_RAW_ADDR(ea),
                           REX_BSWAP128(simde_mm_load_si128((simde__m128i*)v[k]->u8)));
    }
  }
  bool chained = true;
  REX_CHAIN_STORE(chained = pgr3wm::W32(s, base, sp1, sp0));
  if (!chained) [[unlikely]] return true;
  ctx.r1.u32 = sp1;
  if (!pgr3wm::W32(s, base, sp1 + 532u, uint32_t(r25))) [[unlikely]] return true;

  ctx.r3.s64 = ctx.r1.s64 + 128;
  ctx.r4.s64 = int64_t(-2108424192) + 22032;
  C::sub_82157558(ctx, base, s);
  if (s.Stopped()) return true;

  Planes f;
  LoadPlanes(base, sp1, f);
  bool put = false;

  const uint32_t idx = LdW(base, uint32_t(r25) + 36908u);
  const uint32_t r29 = uint32_t(uint64_t(idx) * 56u + r25 + 36796u);
  {
    const uint32_t b1 = LdW(base, r29 + 4u);
    if (b1 != 0) {
      const int32_t n1 = Div48(LdW(base, r29 + 8u) - b1);
      if (n1 != 0) {
        pgr3::Prefetch(base, b1);
        pgr3::Prefetch(base, b1 + 128u);
        pgr3::Prefetch(base, b1 + 256u);
        pgr3::Prefetch(base, b1 + 384u);
        for (int32_t i = 0; i < n1; ++i) {
          pgr3::Prefetch(base, b1 + 48u * uint32_t(i) + 512u);
          const uint32_t obj = LdW(base, r29 + 4u) + 48u * uint32_t(i);
          ctx.fpscr.enableFlushMode();
          if (Outside(f, base, obj & ~15u, (obj + 16u) & ~15u, nullptr)) continue;
          const uint32_t p = LdW(base, obj + 32u);
          uint64_t r6 = 0;
          const uint32_t h38 = LdH(base, p + 38u);
          if (int32_t(int16_t(h38)) > -1) r6 = uint64_t(p) + 28u;
          const uint32_t q = LdW(base, p + 44u);
          if (!put) {
            PutPlanes(ctx, f);
            put = true;
          }
          ctx.r1.u32 = sp1;
          ctx.r3.u64 = r25;
          ctx.r4.u64 = p;
          ctx.r5.u64 = uint64_t(p) + 12u;
          ctx.r6.u64 = r6;
          ctx.r7.u64 = LdH(base, q);
          ctx.r8.u64 = h38;
          C::sub_822499D0(ctx, base, s);
          if (s.Stopped()) return true;
        }
      }
    }
  }

  const uint32_t view = LdW(base, kView);
  const uint32_t r31 = LdW(base, view + 8u);
  ctx.r3.s64 = int64_t(-2105999360) + -15264;
  const int64_t r10 = int64_t(int32_t(r31));
  ctx.fpscr.disableFlushMode();
  double f0 = double(REX_LOAD_D_F32(ctx.r3.u32, 0));
  const uint32_t b2 = LdW(base, r29 + 20u);
  if (!pgr3wm::W64(s, base, sp1 + 112u, uint64_t(r10))) [[unlikely]] return true;
  PPCRegister f5, f6, f7, f8, f9, f10, f11, f12, f13;
  f13.u64 = uint64_t(r10);
  f12.f64 = double(f13.s64);
  f13.f64 = double(REX_LOAD_D_F32(kMatrix, 60));
  f11.f64 = double(float(f12.f64));
  f10.f64 = REX_FMULS(f11.f64, f0);
  f0 = double(REX_LOAD_D_F32(kScale1, 0));
  f9.f64 = REX_FMULS(f10.f64, f0);
  {
    PPCRegister temp;
    temp.u32 = REX_RO_U32(0x82010F74, 0x44800000);
    f0 = double(temp.f32);
  }
  f0 = REX_FDIVS(f0, f9.f64);
  f8.f64 = REX_FMULS(f0, f13.f64);
  f13.f64 = double(REX_LOAD_D_F32(kMatrix, 44));
  f7.f64 = REX_FMULS(f0, f13.f64);
  f13.f64 = double(REX_LOAD_D_F32(kMatrix, 28));
  f6.f64 = REX_FMULS(f0, f13.f64);
  f13.f64 = double(REX_LOAD_D_F32(kMatrix, 12));
  f5.f64 = REX_FMULS(f0, f13.f64);
  const uint32_t w8 = pgr3::Word(float(f8.f64)), w7 = pgr3::Word(float(f7.f64)), w6 = pgr3::Word(float(f6.f64)),
                 w5 = pgr3::Word(float(f5.f64));
  if (!pgr3wm::W32(s, base, sp1 + 96u, w8)) [[unlikely]] return true;
  if (!pgr3wm::W32(s, base, sp1 + 100u, w7)) [[unlikely]] return true;
  if (!pgr3wm::W32(s, base, sp1 + 104u, w6)) [[unlikely]] return true;
  if (!pgr3wm::W32(s, base, sp1 + 112u, w5)) [[unlikely]] return true;
  ctx.f5 = f5;
  ctx.f6 = f6;
  ctx.f7 = f7;
  ctx.f8 = f8;
  ctx.f9 = f9;
  ctx.f10 = f10;
  ctx.f11 = f11;
  ctx.f12 = f12;
  ctx.f13 = f13;
  const uint32_t s7[4] = {w5, w6, w7, w8};

  if (b2 != 0) {
    const int32_t n2 = Div48(LdW(base, r29 + 24u) - b2);
    if (n2 != 0) {
      const uint32_t flag = LdB(base, kFlag);
      ctx.r3.u64 = flag;
      if (flag != 0 && int32_t(LdW(base, kMode)) != 1) {
        const uint32_t b2p = LdW(base, r29 + 20u);
        pgr3::Prefetch(base, b2p);
        pgr3::Prefetch(base, b2p + 128u);
        pgr3::Prefetch(base, b2p + 256u);
        pgr3::Prefetch(base, b2p + 384u);
        for (int32_t i = 0; i < n2; ++i) {
          pgr3::Prefetch(base, b2p + 48u * uint32_t(i) + 512u);
          const uint32_t obj = LdW(base, r29 + 20u) + 48u * uint32_t(i);
          ctx.fpscr.enableFlushMode();
          if (Outside(f, base, obj & ~15u, (obj + 16u) & ~15u, s7)) continue;
          const uint32_t q = LdW(base, obj + 32u);
          if (!pgr3wm::W32(s, base, sp1 + 116u, q)) [[unlikely]] return true;
          if (!put) {
            PutPlanes(ctx, f);
            put = true;
          }
          pgr3wm::SetV(ctx.v114, w5, w6, w7, w8);
          ctx.r1.u32 = sp1;
          ctx.r3.s64 = int64_t(r25) + 1688;
          ctx.r4.s64 = ctx.r1.s64 + 112;
          C::sub_82233180(ctx, base, s);
          if (s.Stopped()) return true;
        }
      }
    }
  }

  ctx.r1.u32 = sp0;
  {
    PPCVRegister* const v[14] = {&ctx.v114, &ctx.v115, &ctx.v116, &ctx.v117, &ctx.v118, &ctx.v119, &ctx.v120,
                                 &ctx.v121, &ctx.v122, &ctx.v123, &ctx.v124, &ctx.v125, &ctx.v126, &ctx.v127};
    for (uint32_t k = 0; k < 14; ++k) {
      const uint32_t ea = (save - 224u + 16u * k) & ~15u;
      simde_mm_store_si128((simde__m128i*)v[k]->u8,
                           REX_BSWAP128(simde_mm_load_si128((simde__m128i*)REX_RAW_ADDR(ea))));
    }
  }
  return true;
}

}
