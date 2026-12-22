namespace pgr3_fx {

using ::banjo::hot::Raw;

[[gnu::always_inline]] inline float GetF(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return std::bit_cast<float>(__builtin_bswap32(v));
}
[[gnu::always_inline]] inline void PutF(uint8_t* p, float f) {
  const uint32_t v = __builtin_bswap32(std::bit_cast<uint32_t>(f));
  std::memcpy(p, &v, 4);
}
[[gnu::always_inline]] inline void Get4(const uint8_t* p, float v[4]) {
  for (uint32_t k = 0; k < 4; ++k) v[k] = GetF(p + 4 * k);
}
[[gnu::always_inline]] inline void Put4(uint8_t* p, const float v[4]) {
  for (uint32_t k = 0; k < 4; ++k) PutF(p + 4 * k, v[k]);
}
[[gnu::always_inline]] inline float F(uint8_t* base, uint32_t a) { return GetF(Raw(base, a)); }
[[gnu::always_inline]] inline void SetF(uint8_t* base, uint32_t a, float f) {
  pgr3::StW(base, a, std::bit_cast<uint32_t>(f));
}
[[gnu::always_inline]] inline void StackW(uint8_t* base, uint32_t a, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(Raw(base, a), &v, 4);
}
[[gnu::always_inline]] inline float Fmadds(float a, float b, float c) {
  return float(REX_FMADDS(double(a), double(b), double(c)));
}
[[gnu::always_inline]] inline bool Apart(uint32_t a, uint32_t an, uint32_t b, uint32_t bn) {
  return !(uint32_t(a - b) < bn || uint32_t(b - a) < an);
}
[[gnu::always_inline]] inline bool Off(uint8_t* base, uint32_t flag) {
  return pgr3::LdB(base, 0x829490B0u) != 0 || pgr3::LdB(base, flag) != 0;
}
struct Frame {
  uint32_t w1 = 0, samples = 0, nch = 0;
};
[[gnu::always_inline]] inline bool GetFrame(uint8_t* base, uint32_t fb, Frame& f) {
  if (fb == 0 || !detail::Straight(fb + 12u, 12u)) return false;
  f.nch = (pgr3::LdW(base, fb + 12u) >> 16) & 0xFFu;
  f.w1 = pgr3::LdW(base, fb + 16u);
  f.samples = pgr3::LdW(base, fb + 20u);
  return true;
}

#if defined(__aarch64__)
[[gnu::always_inline]] inline float32x4_t V4(float a, float b, float c, float d) {
  const float t[4] = {a, b, c, d};
  return vld1q_f32(t);
}
[[gnu::always_inline]] inline float32x2_t V2(float a, float b) {
  const float t[2] = {a, b};
  return vld1_f32(t);
}
[[gnu::always_inline]] inline uint32x4_t U4(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
  const uint32_t t[4] = {a, b, c, d};
  return vld1q_u32(t);
}
[[gnu::always_inline]] inline void Pcm8(uint16x8_t raw, float32x4_t& lo, float32x4_t& hi) {
  const int16x8_t v = vreinterpretq_s16_u8(vrev16q_u8(vreinterpretq_u8_u16(raw)));
  lo = vcvtq_n_f32_s32(vmovl_s16(vget_low_s16(v)), 15);
  hi = vcvtq_n_f32_s32(vmovl_s16(vget_high_s16(v)), 15);
}
#endif

template <bool kStereo>
inline bool Src(PPCContext& __restrict ctx, uint8_t* base) {
  const uint32_t st = ctx.r3.u32;
  if (!detail::Straight(st, 52u)) [[unlikely]] return false;
  const uint32_t pcm = pgr3::LdW(base, st), frames = pgr3::LdW(base, st + 4u), fpos = pgr3::LdW(base, st + 8u);
  const uint32_t nch = pgr3::LdB(base, st + 13u);
  const uint32_t out0 = pgr3::LdW(base, st + 20u), outn = pgr3::LdW(base, st + 24u), opos = pgr3::LdW(base, st + 28u);
  const float step = F(base, st + 44u), frac = F(base, st + 48u);
  const uint32_t count32 = outn - opos;
  const uint32_t in = pcm + ((nch * fpos) << 1);
  const uint32_t out = out0 + (opos << 2);
  if (((count32 & 7u) | (out & 15u)) != 0) return false;
  if (std::fpclassify(step) == FP_SUBNORMAL || std::fpclassify(frac) == FP_SUBNORMAL) [[unlikely]] return false;
  const float fcount = float(double(int32_t(count32)));
  const float frem = float(double(int32_t(frames - fpos - 1u)));
  if (frem <= Fmadds(step, fcount, frac) || frac < 0.0f) return false;
  const int32_t count = int32_t(count32);
  if (count <= 0 || count > 4096 || nch == 0 || (in & 1u) || !(step >= 0.0f && step < 64.0f) ||
      !(frac < 1048576.0f)) [[unlikely]]
    return false;
  const uint64_t pos = uint64_t(double(frac) * 4294967296.0), stp = uint64_t(double(step) * 4294967296.0);
  constexpr uint32_t kStride = kStereo ? 4u : 2u;
  const uint64_t last = pos + uint64_t(count - 1) * stp;
  const uint32_t span = kStride * (uint32_t(last >> 32) + 2u);
  const uint32_t obytes = 4u * uint32_t(count);
  if (!detail::Straight(in, span) || !detail::Straight(out, obytes) || !Apart(out, obytes, st, 52u)) [[unlikely]]
    return false;
  if (kStereo && (!detail::Straight(out + 1024u, obytes) || !Apart(out + 1024u, obytes, st, 52u))) [[unlikely]]
    return false;
  const float g0 = F(base, st + 36u);
  const uint32_t tgtw = pgr3::LdW(base, st + 40u);
  pgr3::StW(base, st + 36u, tgtw);
  const float delta = (pgr3::Bits(tgtw) - g0) / fcount;
  const float d8 = delta * 8.0f;
  ::banjo::hot::Card(base, out, obytes);
  if (kStereo) ::banjo::hot::Card(base, out + 1024u, obytes);
  const uint8_t* const src = Raw(base, in);
  uint8_t* const dst = Raw(base, out);
  const uint32_t blocks = uint32_t(count) >> 3;
  const uint32_t lo = uint32_t(pos), sl = uint32_t(stp);
  uint64_t P = pos;
#if defined(__aarch64__)
  float32x4_t gl0 = vaddq_f32(vdupq_n_f32(g0), vmulq_f32(vdupq_n_f32(delta), V4(0.0f, 1.0f, 2.0f, 3.0f)));
  float32x4_t gl1 = vaddq_f32(vdupq_n_f32(g0), vmulq_f32(vdupq_n_f32(delta), V4(4.0f, 5.0f, 6.0f, 7.0f)));
  const float32x4_t vd8 = vdupq_n_f32(d8);
  uint32x4_t fl0 = vaddq_u32(vdupq_n_u32(lo), U4(0u, sl, 2u * sl, 3u * sl));
  uint32x4_t fl1 = vaddq_u32(vdupq_n_u32(lo), U4(4u * sl, 5u * sl, 6u * sl, 7u * sl));
  const uint32x4_t s8 = vdupq_n_u32(8u * sl);
  const bool unit = stp == (uint64_t(1) << 32);
  for (uint32_t b = 0; b < blocks; ++b, P += 8u * stp) {
    uint16x8_t r0 = vdupq_n_u16(0), r1 = r0;
    [[maybe_unused]] uint16x8_t r2 = r0, r3 = r0;
    if (unit) {
      const uint8_t* const q = src + kStride * uint32_t(P >> 32);
      if constexpr (kStereo) {
        const uint16x8x2_t t0 = vld2q_u16(reinterpret_cast<const uint16_t*>(q));
        const uint16x8x2_t t1 = vld2q_u16(reinterpret_cast<const uint16_t*>(q + 4));
        r0 = t0.val[0];
        r1 = t0.val[1];
        r2 = t1.val[0];
        r3 = t1.val[1];
      } else {
        r0 = vld1q_u16(reinterpret_cast<const uint16_t*>(q));
        r1 = vld1q_u16(reinterpret_cast<const uint16_t*>(q + 2));
      }
    } else {
#define PGR3_FX_LANE(k)                                                                                    \
  {                                                                                                        \
    const uint16_t* const q =                                                                              \
        reinterpret_cast<const uint16_t*>(src + kStride * uint32_t((P + uint64_t(k) * stp) >> 32));        \
    r0 = vld1q_lane_u16(q, r0, k);                                                                         \
    r1 = vld1q_lane_u16(q + 1, r1, k);                                                                     \
    if constexpr (kStereo) {                                                                               \
      r2 = vld1q_lane_u16(q + 2, r2, k);                                                                   \
      r3 = vld1q_lane_u16(q + 3, r3, k);                                                                   \
    }                                                                                                      \
  }
      PGR3_FX_LANE(0)
      PGR3_FX_LANE(1)
      PGR3_FX_LANE(2)
      PGR3_FX_LANE(3)
      PGR3_FX_LANE(4)
      PGR3_FX_LANE(5)
      PGR3_FX_LANE(6)
      PGR3_FX_LANE(7)
#undef PGR3_FX_LANE
    }
    const float32x4_t gf0 = vmulq_f32(vcvtq_n_f32_u32(vshrq_n_u32(fl0, 1), 31), gl0);
    const float32x4_t gf1 = vmulq_f32(vcvtq_n_f32_u32(vshrq_n_u32(fl1, 1), 31), gl1);
    float32x4_t a0, a1, b0, b1;
    if constexpr (kStereo) {
      Pcm8(r0, a0, a1);
      Pcm8(r2, b0, b1);
      pgr3::St4(dst + 32u * b, vfmaq_f32(vmulq_f32(a0, gl0), vsubq_f32(b0, a0), gf0));
      pgr3::St4(dst + 32u * b + 16u, vfmaq_f32(vmulq_f32(a1, gl1), vsubq_f32(b1, a1), gf1));
      Pcm8(r1, a0, a1);
      Pcm8(r3, b0, b1);
      pgr3::St4(dst + 1024u + 32u * b, vfmaq_f32(vmulq_f32(a0, gl0), vsubq_f32(b0, a0), gf0));
      pgr3::St4(dst + 1040u + 32u * b, vfmaq_f32(vmulq_f32(a1, gl1), vsubq_f32(b1, a1), gf1));
    } else {
      Pcm8(r0, a0, a1);
      Pcm8(r1, b0, b1);
      pgr3::St4(dst + 32u * b, vfmaq_f32(vmulq_f32(a0, gl0), vsubq_f32(b0, a0), gf0));
      pgr3::St4(dst + 32u * b + 16u, vfmaq_f32(vmulq_f32(a1, gl1), vsubq_f32(b1, a1), gf1));
    }
    gl0 = vaddq_f32(gl0, vd8);
    gl1 = vaddq_f32(gl1, vd8);
    fl0 = vaddq_u32(fl0, s8);
    fl1 = vaddq_u32(fl1, s8);
  }
#else
  float gl[8];
  for (uint32_t k = 0; k < 8; ++k) {
    const float m = delta * float(k);
    gl[k] = g0 + m;
  }
  auto pcm16 = [](const uint8_t* q) { return float(int16_t(uint16_t(q[0] << 8 | q[1]))) * (1.0f / 32768.0f); };
  for (uint32_t b = 0; b < blocks; ++b, P += 8u * stp) {
    for (uint32_t k = 0; k < 8; ++k) {
      const uint64_t Pk = P + uint64_t(k) * stp;
      const uint8_t* const q = src + kStride * uint32_t(Pk >> 32);
      const float fr = float(uint32_t(lo + (8u * b + k) * sl) >> 1) * 0x1p-31f;
      const float gf = fr * gl[k];
      for (uint32_t c = 0; c < (kStereo ? 2u : 1u); ++c) {
        const float a = pcm16(q + 2u * c), bb = pcm16(q + kStride + 2u * c);
        const float ag = a * gl[k];
        PutF(dst + 1024u * c + 32u * b + 4u * k, ag + (bb - a) * gf);
      }
    }
    for (uint32_t k = 0; k < 8; ++k) gl[k] = gl[k] + d8;
  }
#endif
  const uint64_t pend = pos + uint64_t(count) * stp;
  const uint32_t in_end = in + kStride * uint32_t(pend >> 32);
  const uint32_t q = (in_end - pcm) / (2u * nch);
  pgr3::StW(base, st + 8u, q < frames ? q : frames);
  const uint32_t on = (out + obytes - out0) >> 2;
  pgr3::StW(base, st + 28u, on < outn ? on : outn);
  const double fd = double(uint32_t(pend));
  const float fr = float(fd * 0x1p-32);
  pgr3::StW(base, st + 48u, std::bit_cast<uint32_t>(fr));
  ctx.r3.u64 = std::bit_cast<uint64_t>(fd);
  ctx.f1.f64 = double(fr);
  return true;
}

}

namespace n_8239D0E0 {
template <class S>
inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kN8239D0E0) || !pgr3::Runs<S>()) [[unlikely]] return false;
  using namespace pgr3_fx;
  const uint32_t self = ctx.r3.u32, sp = ctx.r1.u32;
  if (!detail::Straight(self, 340u) || !detail::Straight(sp + 20u, 4u)) [[unlikely]] return false;
  const uint8_t* const obj = Raw(base, self);
  Frame f;
  if (!Off(base, 0x829489D3u) && obj[12] != 0) {
    if (!GetFrame(base, ctx.r4.u32, f) || obj[13] != 0 || f.nch > 6u) [[unlikely]] return false;
    if (f.nch && ((f.samples & 15u) || !detail::Straight(f.samples, 1024u * f.nch) ||
                  !Apart(f.samples, 1024u * f.nch, self, 340u))) [[unlikely]]
      return false;
  }
  StackW(base, sp + 20u, self);
  ctx.r3.u64 = 0;
  const uint32_t nch = f.nch;
  if (nch == 0) return true;
  const float a1n = -F(base, self + 36u), a2n = -F(base, self + 40u);
  const float b0 = F(base, self + 44u), b1 = F(base, self + 48u), g = F(base, self + 28u);
  ::banjo::hot::Card(base, f.samples, 1024u * nch);
  ::banjo::hot::Card(base, self + 52u, 16u * nch);
  ::banjo::hot::Card(base, self + 148u, 16u * nch);
  ::banjo::hot::Card(base, self + 244u, 16u * nch);
#if defined(__aarch64__)
  const double p = a1n, q = a2n;
  const double h1 = p, h2 = p * h1 + q, h3 = p * h2 + q * h1, h4 = p * h3 + q * h2;
  const float32x4_t c0 = V4(1.0f, float(h1), float(h2), float(h3)), c1 = V4(0.0f, 1.0f, float(h1), float(h2));
  const float32x4_t c2 = V4(0.0f, 0.0f, 1.0f, float(h1)), c3 = V4(0.0f, 0.0f, 0.0f, 1.0f);
  const float32x4_t ca = V4(float(h1), float(h2), float(h3), float(h4));
  const float32x4_t cb = V4(float(q), float(q * h1), float(q * h2), float(q * h3));
  const float32x4_t vb1 = vdupq_n_f32(b1), vb0 = vdupq_n_f32(b0);
  for (uint32_t c = 0; c < nch; ++c) {
    uint8_t* const xw = Raw(base, self + 52u + 16u * c);
    uint8_t* const y1w = Raw(base, self + 148u + 16u * c);
    uint8_t* const y2w = Raw(base, self + 244u + 16u * c);
    float32x4_t xp = pgr3::Ld4(xw);
    float32x4_t yp = V4(0.0f, 0.0f, GetF(y2w + 12), GetF(y1w + 12));
    uint8_t* p4 = Raw(base, f.samples + 1024u * c);
    for (uint32_t blk = 0; blk < 64; ++blk, p4 += 16) {
      const float32x4_t x = pgr3::Ld4(p4);
      float32x4_t fir = vmulq_f32(x, vb0);
      fir = vfmaq_f32(fir, vextq_f32(xp, x, 3), vb1);
      fir = vfmaq_f32(fir, vextq_f32(xp, x, 2), vb0);
      float32x4_t y = vmulq_laneq_f32(c0, fir, 0);
      y = vfmaq_laneq_f32(y, c1, fir, 1);
      y = vfmaq_laneq_f32(y, c2, fir, 2);
      y = vfmaq_laneq_f32(y, c3, fir, 3);
      y = vfmaq_laneq_f32(y, cb, yp, 2);
      y = vfmaq_laneq_f32(y, ca, yp, 3);
      pgr3::St4(p4, vmulq_n_f32(y, g));
      xp = x;
      yp = y;
    }
    pgr3::St4(xw, xp);
    pgr3::St4(y1w, vdupq_laneq_f32(yp, 3));
    pgr3::St4(y2w, vdupq_laneq_f32(yp, 2));
  }
#else
  for (uint32_t c = 0; c < nch; ++c) {
    uint8_t* const xw = Raw(base, self + 52u + 16u * c);
    uint8_t* const y1w = Raw(base, self + 148u + 16u * c);
    uint8_t* const y2w = Raw(base, self + 244u + 16u * c);
    float win[4];
    Get4(xw, win);
    float x1 = win[3], x2 = win[2], y1 = GetF(y1w + 12), y2 = GetF(y2w + 12);
    uint8_t* const p4 = Raw(base, f.samples + 1024u * c);
    for (uint32_t i = 0; i < 256; ++i) {
      const float x = GetF(p4 + 4 * i);
      const float y = b0 * x + b1 * x1 + b0 * x2 + a1n * y1 + a2n * y2;
      PutF(p4 + 4 * i, g * y);
      if (i >= 252) win[i - 252] = x;
      x2 = x1;
      x1 = x;
      y2 = y1;
      y1 = y;
    }
    const float v1[4] = {y1, y1, y1, y1}, v2[4] = {y2, y2, y2, y2};
    Put4(xw, win);
    Put4(y1w, v1);
    Put4(y2w, v2);
  }
#endif
  return true;
}
}

namespace n_823974B0 {
template <class S>
inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kN823974B0) || !pgr3::Runs<S>()) [[unlikely]] return false;
  using namespace pgr3_fx;
  const uint32_t self = ctx.r3.u32;
  if (!detail::Straight(self, 1324u)) [[unlikely]] return false;
  uint8_t* const ob = Raw(base, self);
  if (Off(base, 0x82948990u) || pgr3::LdB(base, 0x82948998u) != 0 || ob[1320] == 0) {
    ctx.r3.u64 = 0;
    return true;
  }
  Frame f;
  if (!GetFrame(base, ctx.r4.u32, f)) [[unlikely]] return false;
  const uint32_t nch = f.nch, smp = f.samples, idx = pgr3::LdW(base, self + 1316u);
  if (nch == 0 || nch > 6u || idx >= 12u || (smp & 15u) || !detail::Straight(smp, 1024u * nch) ||
      !Apart(smp, 1024u * nch, self, 1324u)) [[unlikely]]
    return false;
  auto cf = [&](uint32_t off) { return GetF(ob + off); };
  static constexpr uint32_t kBandFlag[4] = {0x829489A0u, 0x829489A8u, 0x829489B0u, 0x829489B8u};
  float gain[4], gstep[4];
  for (uint32_t b = 0; b < 4; ++b) {
    const float lv = cf(76u + 4u * b), gnow = cf(296u + 4u * b), gold = cf(312u + 4u * b);
    gain[b] = pgr3::LdB(base, kBandFlag[b]) != 0 ? lv * gold : 0.0f;
    const float d = gnow - gold;
    const float dl = d * lv;
    gstep[b] = dl * 0x1p-8f;
  }
  const float gin = cf(1312u);
  const float s1b0[4] = {cf(424), cf(428), cf(364), cf(432)}, s1b1[4] = {cf(436), cf(440), cf(376), cf(444)};
  const float s1p[4] = {-cf(400), -cf(404), -cf(340), -cf(408)}, s1q[4] = {-cf(412), -cf(416), -cf(352), -cf(420)};
  const float s2b0[2] = {cf(368), cf(372)}, s2b1[2] = {cf(380), cf(384)};
  const float s2p[2] = {-cf(344), -cf(348)}, s2q[2] = {-cf(356), -cf(360)};
  static constexpr uint32_t kWin[9] = {28, 34, 40, 46, 52, 58, 64, 70, 76};
  ::banjo::hot::Card(base, smp, 1024u * nch);
  for (uint32_t k = 0; k < 9; ++k) ::banjo::hot::Card(base, self + 16u * kWin[k], 16u * nch);
  float energy[4];
#if defined(__aarch64__)
  const float32x4_t B0 = vld1q_f32(s1b0), B1 = vld1q_f32(s1b1), P = vld1q_f32(s1p), Q = vld1q_f32(s1q);
  const float32x2_t C0 = vld1_f32(s2b0), C1 = vld1_f32(s2b1), P2 = vld1_f32(s2p), Q2 = vld1_f32(s2q);
  float32x4_t e = vdupq_n_f32(0.0f);
#else
  float e[4] = {0.0f, 0.0f, 0.0f, 0.0f};
#endif
  for (uint32_t ch = 0; ch < nch; ++ch) {
    auto win = [&](uint32_t k) { return ob + 16u * (k + ch); };
    float wx[4], wa2[4], wb2[4], wc[4], wa[4], wza[4], wb[4], wzb[4], wd[4];
    Get4(win(28), wx);
    Get4(win(34), wa2);
    Get4(win(40), wb2);
    Get4(win(46), wc);
    Get4(win(52), wa);
    Get4(win(58), wza);
    Get4(win(64), wb);
    Get4(win(70), wzb);
    Get4(win(76), wd);
    float gv[4] = {gain[1], gain[2], gain[0], gain[3]};
    if (nch >= 6u) {
      if (ch == 3) gv[0] = gv[1] = gv[3] = 0.0f;
      else gv[2] = 0.0f;
    }
    uint8_t* p4 = Raw(base, smp + 1024u * ch);
#if defined(__aarch64__)
    float xm1 = wx[3], xm2 = wx[2];
    float32x4_t s1m1 = V4(wa[3], wb[3], wc[3], wd[3]), s1m2 = V4(wa[2], wb[2], wc[2], wd[2]);
    float32x2_t gm1 = V2(wa2[3], wb2[3]), gm2 = V2(wa2[2], wb2[2]);
    float32x2_t s2m1 = V2(wza[3], wzb[3]), s2m2 = V2(wza[2], wzb[2]);
    const float32x4_t G = vld1q_f32(gv);
    float32x4_t l0 = s1m1, l1 = s1m1, l2 = s1m1, l3 = s1m1, X = vdupq_n_f32(0.0f);
    float32x2_t z0 = s2m1, z1 = s2m1, z2 = s2m1, z3 = s2m1;
    auto step = [&](float x0, float32x4_t& ao, float32x2_t& zo) {
      float32x4_t a = vmulq_n_f32(B0, x0);
      a = vfmaq_f32(a, B1, vdupq_n_f32(xm1));
      a = vfmaq_f32(a, B0, vdupq_n_f32(xm2));
      a = vfmaq_f32(a, Q, s1m2);
      a = vfmaq_f32(a, P, s1m1);
      const float32x2_t ab = vget_low_f32(a);
      float32x2_t z = vmul_f32(Q2, s2m2);
      z = vfma_f32(z, C1, gm1);
      z = vfma_f32(z, C0, gm2);
      z = vfma_f32(z, C0, ab);
      z = vfma_f32(z, P2, s2m1);
      xm2 = xm1;
      xm1 = x0;
      s1m2 = s1m1;
      s1m1 = a;
      gm2 = gm1;
      gm1 = ab;
      s2m2 = s2m1;
      s2m1 = z;
      ao = a;
      zo = z;
      const float32x4_t o = vcombine_f32(z, vget_high_f32(a));
      e = vfmaq_f32(e, o, o);
      return vmulq_f32(o, G);
    };
    for (uint32_t blk = 0; blk < 64; ++blk, p4 += 16) {
      X = vmulq_n_f32(pgr3::Ld4(p4), gin);
      const float32x4_t m0 = step(vgetq_lane_f32(X, 0), l0, z0);
      const float32x4_t m1 = step(vgetq_lane_f32(X, 1), l1, z1);
      const float32x4_t m2 = step(vgetq_lane_f32(X, 2), l2, z2);
      const float32x4_t m3 = step(vgetq_lane_f32(X, 3), l3, z3);
      pgr3::St4(p4, vpaddq_f32(vpaddq_f32(m0, m1), vpaddq_f32(m2, m3)));
    }
    const float32x4_t t0 = vtrn1q_f32(l0, l1), t1 = vtrn2q_f32(l0, l1), t2 = vtrn1q_f32(l2, l3), t3 = vtrn2q_f32(l2, l3);
    const float32x4_t ya = vcombine_f32(vget_low_f32(t0), vget_low_f32(t2));
    const float32x4_t yb = vcombine_f32(vget_low_f32(t1), vget_low_f32(t3));
    const float32x4_t yc = vcombine_f32(vget_high_f32(t0), vget_high_f32(t2));
    const float32x4_t yd = vcombine_f32(vget_high_f32(t1), vget_high_f32(t3));
    const float32x4_t za = vcombine_f32(vzip1_f32(z0, z1), vzip1_f32(z2, z3));
    const float32x4_t zb = vcombine_f32(vzip2_f32(z0, z1), vzip2_f32(z2, z3));
    pgr3::St4(win(28), X);
    pgr3::St4(win(34), ya);
    pgr3::St4(win(40), yb);
    pgr3::St4(win(46), yc);
    pgr3::St4(win(52), ya);
    pgr3::St4(win(58), za);
    pgr3::St4(win(64), yb);
    pgr3::St4(win(70), zb);
    pgr3::St4(win(76), yd);
#else
    float xm1 = wx[3], xm2 = wx[2];
    float s1m1[4] = {wa[3], wb[3], wc[3], wd[3]}, s1m2[4] = {wa[2], wb[2], wc[2], wd[2]};
    float gm1[2] = {wa2[3], wb2[3]}, gm2[2] = {wa2[2], wb2[2]};
    float s2m1[2] = {wza[3], wzb[3]}, s2m2[2] = {wza[2], wzb[2]};
    float lastx[4] = {}, lasta[4][4] = {}, lastz[4][2] = {};
    for (uint32_t i = 0; i < 256; ++i) {
      const float x0 = GetF(p4 + 4 * i) * gin;
      float a[4], z[2];
      for (uint32_t l = 0; l < 4; ++l)
        a[l] = s1b0[l] * x0 + s1b1[l] * xm1 + s1b0[l] * xm2 + s1q[l] * s1m2[l] + s1p[l] * s1m1[l];
      for (uint32_t l = 0; l < 2; ++l)
        z[l] = s2q[l] * s2m2[l] + s2b1[l] * gm1[l] + s2b0[l] * gm2[l] + s2b0[l] * a[l] + s2p[l] * s2m1[l];
      const float o[4] = {z[0], z[1], a[2], a[3]};
      float out = 0.0f;
      for (uint32_t l = 0; l < 4; ++l) {
        e[l] += o[l] * o[l];
        out += o[l] * gv[l];
      }
      PutF(p4 + 4 * i, out);
      xm2 = xm1;
      xm1 = x0;
      for (uint32_t l = 0; l < 4; ++l) {
        s1m2[l] = s1m1[l];
        s1m1[l] = a[l];
      }
      for (uint32_t l = 0; l < 2; ++l) {
        gm2[l] = gm1[l];
        gm1[l] = a[l];
        s2m2[l] = s2m1[l];
        s2m1[l] = z[l];
      }
      if (i >= 252) {
        lastx[i - 252] = x0;
        for (uint32_t l = 0; l < 4; ++l) lasta[i - 252][l] = a[l];
        for (uint32_t l = 0; l < 2; ++l) lastz[i - 252][l] = z[l];
      }
    }
    float ya[4], yb[4], yc[4], yd[4], za[4], zb[4];
    for (uint32_t k = 0; k < 4; ++k) {
      ya[k] = lasta[k][0];
      yb[k] = lasta[k][1];
      yc[k] = lasta[k][2];
      yd[k] = lasta[k][3];
      za[k] = lastz[k][0];
      zb[k] = lastz[k][1];
    }
    Put4(win(28), lastx);
    Put4(win(34), ya);
    Put4(win(40), yb);
    Put4(win(46), yc);
    Put4(win(52), ya);
    Put4(win(58), za);
    Put4(win(64), yb);
    Put4(win(70), zb);
    Put4(win(76), yd);
#endif
    for (uint32_t b = 0; b < 4; ++b) gain[b] = gain[b] + gstep[b];
  }
#if defined(__aarch64__)
  vst1q_f32(energy, e);
#else
  for (uint32_t l = 0; l < 4; ++l) energy[l] = e[l];
#endif
  const uint32_t slot = self + 104u + (idx << 4);
  const float eq[4] = {energy[2], energy[0], energy[1], energy[3]};
  Put4(Raw(base, slot), eq);
  ::banjo::hot::Card(base, slot, 16u);
  pgr3::StW(base, self + 1316u, idx + 1u == 12u ? 0u : idx + 1u);
  const float sc = float(double(f.w1)) * 0x1p-8f;
  const float inv = 1.0f / (float(nch) * 3072.0f);
  const float flt_min = std::bit_cast<float>(0x00800000u);
  float gnew[4], gold[4];
  for (uint32_t b = 0; b < 4; ++b) {
    float sum = 0.0f;
    for (uint32_t k = 0; k < 12; ++k) sum = sum + cf(104u + 16u * k + 4u * b);
    const float rms = std::sqrt(sum * inv) + flt_min;
    const float thr = cf(12u + 4u * b), rat = cf(28u + 4u * b);
    const float att = cf(44u + 4u * b), rel = cf(60u + 4u * b), now = cf(296u + 4u * b);
    const float knee = thr - thr * rat;
    const float target = rms > thr ? knee * (1.0f / rms) + rat : 1.0f;
    const float d = target - now;
    float gg = target > now ? (1.0f / (rel * sc)) * d + now : (1.0f / (att * sc)) * d + now;
    if (gg > 1.0f) gg = 1.0f;
    if (gg < 0.0f) gg = 0.0f;
    gold[b] = now;
    gnew[b] = gg;
  }
  Put4(ob + 312u, gold);
  Put4(ob + 296u, gnew);
  ::banjo::hot::Card(base, self + 296u, 32u);
  ctx.r3.u64 = 0;
  return true;
}
}

namespace n_8242A3A8 {
template <class S>
inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kN8242A3A8) || !pgr3::Runs<S>()) [[unlikely]] return false;
  return pgr3_fx::Src<false>(ctx, base);
}
}

namespace n_8242A488 {
template <class S>
inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kN8242A488) || !pgr3::Runs<S>()) [[unlikely]] return false;
  return pgr3_fx::Src<true>(ctx, base);
}
}

namespace n_8239BCF8 {
template <class S>
inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kN8239BCF8) || !pgr3::Runs<S>()) [[unlikely]] return false;
  using namespace pgr3_fx;
  const uint32_t self = ctx.r3.u32;
  if (!detail::Straight(self, 556u)) [[unlikely]] return false;
  if (Off(base, 0x829489D1u)) {
    ctx.r3.u64 = 0;
    return true;
  }
  Frame f;
  if (!GetFrame(base, ctx.r4.u32, f)) [[unlikely]] return false;
  const uint32_t smp = f.samples;
  if (!detail::Straight(smp, 4096u) || !Apart(smp, 4096u, self, 556u)) [[unlikely]] return false;
  const bool mix = pgr3::LdB(base, 0x8252680Cu) != 0;
  const bool copy = !mix && pgr3::LdB(base, 0x8252680Du) != 0;
  const uint32_t idx = mix ? pgr3::LdW(base, self + 28u) : 0u;
  if (idx >= 64u) [[unlikely]] return false;
  ctx.fpscr.disableFlushMode();
  ::banjo::hot::Card(base, smp, (mix || copy) ? 4096u : 2048u);
  uint8_t* const c0 = Raw(base, smp);
  uint8_t* const c1 = c0 + 1024;
  uint8_t* const c2 = c0 + 2048;
  uint8_t* const c3 = c0 + 3072;
  const float k12 = F(base, self + 12u);
  const float k16 = F(base, self + 16u);
#if defined(__aarch64__)
  for (uint32_t i = 0; i < 1024; i += 16) {
    const float32x4_t a = vmulq_n_f32(pgr3::Ld4(c0 + i), k12), b = vmulq_n_f32(pgr3::Ld4(c1 + i), k12);
    pgr3::St4(c0 + i, a);
    pgr3::St4(c1 + i, b);
    if (mix) {
      pgr3::St4(c2 + i, vsubq_f32(a, b));
      pgr3::St4(c3 + i, vsubq_f32(b, a));
    } else if (copy) {
      pgr3::St4(c2 + i, vmulq_n_f32(a, k16));
      pgr3::St4(c3 + i, vmulq_n_f32(b, k16));
    }
  }
#else
  for (uint32_t i = 0; i < 1024; i += 4) {
    const float a = GetF(c0 + i) * k12, b = GetF(c1 + i) * k12;
    PutF(c0 + i, a);
    PutF(c1 + i, b);
    if (mix) {
      PutF(c2 + i, a - b);
      PutF(c3 + i, b - a);
    } else if (copy) {
      PutF(c2 + i, a * k16);
      PutF(c3 + i, b * k16);
    }
  }
#endif
  ctx.r3.u64 = 0;
  if (!mix) return true;
  float acc1 = 0.0f, acc2 = 0.0f;
  for (uint32_t i = 0; i < 2048; i += 4) {
    const float u = GetF(c0 + i), v = GetF(c2 + i);
    acc1 = Fmadds(u, u, acc1);
    acc2 = Fmadds(v, v, acc2);
  }
  SetF(base, self + 32u + 4u * idx, acc1);
  SetF(base, self + 288u + 4u * idx, acc2);
  pgr3::StW(base, self + 28u, idx + 1u == 64u ? 0u : idx + 1u);
  float sum1 = 0.0f, sum2 = 0.0f;
  for (uint32_t k = 0; k < 64; ++k) {
    sum1 = sum1 + F(base, self + 32u + 4u * k);
    sum2 = sum2 + F(base, self + 288u + 4u * k);
  }
  const float kScale = std::bit_cast<float>(0x38000000u);
  const float m1 = sum1 * kScale, m2 = sum2 * kScale;
  const float r1 = float(std::sqrt(double(m1))), r2 = float(std::sqrt(double(m2)));
  SetF(base, self + 544u, r1);
  SetF(base, self + 548u, r2);
  if (r2 == 0.0f) return true;
  const float one = 1.0f;
  const float inv = one / r2;
  float ratio = Fmadds(inv, r1, -8.0f);
  if (ratio < one) ratio = one;
  const float t8 = F(base, self + 16u) * r1;
  const float c24 = F(base, self + 24u), c20 = F(base, self + 20u);
  const float m24 = one - c24, m20 = one - c20;
  const float f7 = t8 * inv;
  const float f6 = f7 / ratio;
  const float prev = F(base, self + 552u);
  const float f5 = Fmadds(f6, 0.5f, one);
  const float f4 = one / f5;
  const float f3 = one - f4;
  const float target = f3 * 2.0f;
  const float start = Fmadds(c24, prev, m24);
  const float f12 = c20 * target;
  const float f11 = Fmadds(m20, prev, f12);
  const float f10 = f11 - prev;
  const float slope = f10 * std::bit_cast<float>(0x3B800000u);
#if defined(__aarch64__)
  float32x4_t iv = V4(0.0f, 1.0f, 2.0f, 3.0f);
  const float32x4_t four = vdupq_n_f32(4.0f), vs = vdupq_n_f32(slope), v0 = vdupq_n_f32(start);
  for (uint32_t i = 0; i < 1024; i += 16) {
    const float32x4_t gr = vaddq_f32(vmulq_f32(iv, vs), v0);
    pgr3::St4(c2 + i, vmulq_f32(gr, pgr3::Ld4(c2 + i)));
    pgr3::St4(c3 + i, vmulq_f32(gr, pgr3::Ld4(c3 + i)));
    iv = vaddq_f32(iv, four);
  }
#else
  for (uint32_t i = 0; i < 256; ++i) {
    const float m = float(i) * slope;
    const float gr = m + start;
    PutF(c2 + 4 * i, gr * GetF(c2 + 4 * i));
    PutF(c3 + 4 * i, gr * GetF(c3 + 4 * i));
  }
#endif
  SetF(base, self + 552u, target);
  return true;
}
}

namespace n_8239A5D0 {
template <class S>
inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kN8239A5D0) || !pgr3::Runs<S>()) [[unlikely]] return false;
  using namespace pgr3_fx;
  const uint32_t self = ctx.r3.u32;
  if (!detail::Straight(self, 84u)) [[unlikely]] return false;
  Frame f;
  if (!Off(base, 0x829489C6u) && Raw(base, self)[12] != 0) {
    if (!GetFrame(base, ctx.r4.u32, f) || f.nch > 6u) [[unlikely]] return false;
    if (f.nch && (!detail::Straight(f.samples, 1024u * f.nch) || !Apart(f.samples, 1024u * f.nch, self, 84u)))
      [[unlikely]] return false;
  }
  ctx.r3.u64 = 0;
  const uint32_t nch = f.nch;
  if (nch == 0) return true;
  const float g = F(base, self + 16u), o = F(base, self + 24u), b = F(base, self + 28u), a = F(base, self + 32u);
  const float bg = b * g;
  ::banjo::hot::Card(base, f.samples, 1024u * nch);
  ::banjo::hot::Card(base, self + 36u, 4u * nch);
  ::banjo::hot::Card(base, self + 60u, 4u * nch);
#if defined(__aarch64__)
  const double a1 = a, a2 = a1 * a1, a3 = a2 * a1, a4 = a3 * a1;
  const float32x4_t c0 = V4(1.0f, float(a1), float(a2), float(a3)), c1 = V4(0.0f, 1.0f, float(a1), float(a2));
  const float32x4_t c2 = V4(0.0f, 0.0f, 1.0f, float(a1)), c3 = V4(0.0f, 0.0f, 0.0f, 1.0f);
  const float32x4_t ca = V4(float(a1), float(a2), float(a3), float(a4));
  for (uint32_t c = 0; c < nch; ++c) {
    const float px = F(base, self + 36u + 4u * c);
    float32x4_t yv = vdupq_n_f32(F(base, self + 60u + 4u * c));
    uint8_t* p4 = Raw(base, f.samples + 1024u * c);
    float32x4_t xp = vdupq_n_f32(0.0f);
    for (uint32_t blk = 0; blk < 64; ++blk, p4 += 16) {
      const float32x4_t x = pgr3::Ld4(p4);
      float32x4_t v = vmulq_n_f32(vaddq_f32(x, vextq_f32(xp, x, 3)), bg);
      if (blk == 0) v = vsetq_lane_f32(std::fma(g, vgetq_lane_f32(x, 0), px) * b, v, 0);
      float32x4_t y = vmulq_laneq_f32(c0, v, 0);
      y = vfmaq_laneq_f32(y, c1, v, 1);
      y = vfmaq_laneq_f32(y, c2, v, 2);
      y = vfmaq_laneq_f32(y, c3, v, 3);
      y = vfmaq_laneq_f32(y, ca, yv, 3);
      pgr3::St4(p4, vmulq_n_f32(y, o));
      xp = x;
      yv = y;
    }
    SetF(base, self + 60u + 4u * c, vgetq_lane_f32(yv, 3));
    SetF(base, self + 36u + 4u * c, g * vgetq_lane_f32(xp, 3));
  }
#else
  for (uint32_t c = 0; c < nch; ++c) {
    uint8_t* const p4 = Raw(base, f.samples + 1024u * c);
    float y = F(base, self + 60u + 4u * c);
    float xl = GetF(p4);
    y = std::fma(std::fma(g, xl, F(base, self + 36u + 4u * c)), b, a * y);
    PutF(p4, o * y);
    for (uint32_t i = 1; i < 256; ++i) {
      const float x = GetF(p4 + 4 * i);
      y = std::fma(x + xl, bg, a * y);
      PutF(p4 + 4 * i, o * y);
      xl = x;
    }
    SetF(base, self + 60u + 4u * c, y);
    SetF(base, self + 36u + 4u * c, g * xl);
  }
#endif
  return true;
}
}

namespace n_8239AA98 {
template <class S>
inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kN8239AA98) || !pgr3::Runs<S>()) [[unlikely]] return false;
  using namespace pgr3_fx;
  const uint32_t self = ctx.r3.u32;
  if (!detail::Straight(self, 72u)) [[unlikely]] return false;
  if (Off(base, 0x829489C8u) || Raw(base, self)[12] == 0) {
    ctx.r3.u64 = 0;
    return true;
  }
  Frame f;
  if (!GetFrame(base, ctx.r4.u32, f)) [[unlikely]] return false;
  const uint32_t nch = f.nch, idx = pgr3::LdW(base, self + 16u);
  if (nch == 0 || idx >= 12u) [[unlikely]] return false;
  const uint32_t x0 = f.samples + 4u * nch, span = 1024u * (nch - 1u) + 4u;
  if (!detail::Straight(x0, span) || !Apart(x0, span, self + 16u, 56u)) [[unlikely]] return false;
  ctx.fpscr.disableFlushMode();
  float acc = 0.0f;
  for (uint32_t c = 0; c < nch; ++c) {
    const float x = F(base, x0 + 1024u * c);
    if (x == 0.0f) continue;
    for (uint32_t k = 0; k < 256; ++k) acc = Fmadds(x, x, acc);
  }
  SetF(base, self + 20u + 4u * idx, acc);
  pgr3::StW(base, self + 16u, idx + 1u == 12u ? 0u : idx + 1u);
  float sum = 0.0f;
  for (uint32_t k = 0; k < 12; ++k) sum = sum + F(base, self + 20u + 4u * k);
  const float q = sum / float(3072u * nch);
  SetF(base, self + 68u, float(std::sqrt(double(q))));
  ctx.r3.u64 = 0;
  return true;
}
}
