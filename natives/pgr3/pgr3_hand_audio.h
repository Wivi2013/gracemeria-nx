namespace pgr3_audio_mix {

constexpr uint32_t kMaxChannels = 8;

[[gnu::always_inline]] inline bool Overlap(uint32_t a, uint32_t n, uint32_t b, uint32_t m) {
  return n != 0 && m != 0 && uint64_t(a) < uint64_t(b) + m && uint64_t(b) < uint64_t(a) + n;
}

[[gnu::always_inline]] inline bool FrameSamples(uint32_t rate, uint32_t& out) {
  if (rate == 48000u) {
    out = 256u;
    return true;
  }
  if (rate == 0) return false;
  const uint32_t q = 48000u / rate;
  if (q == 0) return false;
  out = (256u / q) & 0xFFFFu;
  return true;
}

struct FormatPlan {
  uint32_t code;
  uint32_t clear_at;
  uint32_t clear_bytes;
};
inline bool PlanFormat(uint8_t* base, uint32_t buf, uint32_t rate, uint32_t channels, uint32_t flags, FormatPlan& p) {
  uint32_t spf_new = 0, spf_cap = 0, spf_cur = 0;
  if (!FrameSamples(rate, spf_new) || !FrameSamples(pgr3::LdW(base, buf + 16u), spf_cap) ||
      !FrameSamples(pgr3::LdW(base, buf + 24u), spf_cur))
    return false;
  const uint32_t need = spf_new * channels;
  const uint32_t cap = pgr3::LdB(base, buf + 13u) * spf_cap;
  const uint32_t cur = spf_cur * pgr3::LdB(base, buf + 21u);
  p.clear_at = p.clear_bytes = 0;
  if (need > cap) {
    p.code = 0x8007000Eu;
    return true;
  }
  const bool all = (flags & 1u) != 0;
  if (!all && cur > need) {
    p.code = 0x8000FFFFu;
    return true;
  }
  p.code = 0;
  if (flags & 2u) {
    const uint32_t from = all ? 0u : cur;
    p.clear_at = pgr3::LdW(base, buf + 28u) + (from << 2);
    p.clear_bytes = (need - from) << 2;
  }
  return true;
}

struct Ramp {
  float g[4];
  float step4;
};

#if defined(__aarch64__)
inline void RampAdd(uint8_t* d, const uint8_t* p, const Ramp& r) {
  const float32x4_t s4 = vdupq_n_f32(r.step4), s16 = vdupq_n_f32(r.step4 * 4.0f);
  float32x4_t g0 = vld1q_f32(r.g);
  float32x4_t g1 = vaddq_f32(g0, s4);
  float32x4_t g2 = vaddq_f32(g1, s4);
  float32x4_t g3 = vaddq_f32(g2, s4);
  for (uint32_t b = 0; b < 16; ++b, d += 64, p += 64) {
    const float32x4_t a0 = pgr3::Ld4(p), a1 = pgr3::Ld4(p + 16), a2 = pgr3::Ld4(p + 32), a3 = pgr3::Ld4(p + 48);
    const float32x4_t b0 = pgr3::Ld4(d), b1 = pgr3::Ld4(d + 16), b2 = pgr3::Ld4(d + 32), b3 = pgr3::Ld4(d + 48);
    pgr3::St4(d, vfmaq_f32(b0, a0, g0));
    pgr3::St4(d + 16, vfmaq_f32(b1, a1, g1));
    pgr3::St4(d + 32, vfmaq_f32(b2, a2, g2));
    pgr3::St4(d + 48, vfmaq_f32(b3, a3, g3));
    g0 = vaddq_f32(g0, s16);
    g1 = vaddq_f32(g1, s16);
    g2 = vaddq_f32(g2, s16);
    g3 = vaddq_f32(g3, s16);
  }
}
inline void RampScale(uint8_t* d, const uint8_t* p, const Ramp& r) {
  const float32x4_t s4 = vdupq_n_f32(r.step4), s16 = vdupq_n_f32(r.step4 * 4.0f);
  float32x4_t g0 = vld1q_f32(r.g);
  float32x4_t g1 = vaddq_f32(g0, s4);
  float32x4_t g2 = vaddq_f32(g1, s4);
  float32x4_t g3 = vaddq_f32(g2, s4);
  for (uint32_t b = 0; b < 16; ++b, d += 64, p += 64) {
    const float32x4_t a0 = pgr3::Ld4(p), a1 = pgr3::Ld4(p + 16), a2 = pgr3::Ld4(p + 32), a3 = pgr3::Ld4(p + 48);
    pgr3::St4(d, vmulq_f32(a0, g0));
    pgr3::St4(d + 16, vmulq_f32(a1, g1));
    pgr3::St4(d + 32, vmulq_f32(a2, g2));
    pgr3::St4(d + 48, vmulq_f32(a3, g3));
    g0 = vaddq_f32(g0, s16);
    g1 = vaddq_f32(g1, s16);
    g2 = vaddq_f32(g2, s16);
    g3 = vaddq_f32(g3, s16);
  }
}
inline void AddChannel(uint8_t* d, const uint8_t* p) {
  for (uint32_t b = 0; b < 16; ++b, d += 64, p += 64) {
    const float32x4_t a0 = pgr3::Ld4(p), a1 = pgr3::Ld4(p + 16), a2 = pgr3::Ld4(p + 32), a3 = pgr3::Ld4(p + 48);
    const float32x4_t b0 = pgr3::Ld4(d), b1 = pgr3::Ld4(d + 16), b2 = pgr3::Ld4(d + 32), b3 = pgr3::Ld4(d + 48);
    pgr3::St4(d, vaddq_f32(a0, b0));
    pgr3::St4(d + 16, vaddq_f32(a1, b1));
    pgr3::St4(d + 32, vaddq_f32(a2, b2));
    pgr3::St4(d + 48, vaddq_f32(a3, b3));
  }
}
#else
[[gnu::always_inline]] inline float LdF(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return std::bit_cast<float>(__builtin_bswap32(v));
}
[[gnu::always_inline]] inline void StF(uint8_t* p, float f) {
  const uint32_t v = __builtin_bswap32(std::bit_cast<uint32_t>(f));
  std::memcpy(p, &v, 4);
}
inline void RampAdd(uint8_t* d, const uint8_t* p, const Ramp& r) {
  float g[4] = {r.g[0], r.g[1], r.g[2], r.g[3]};
  for (uint32_t v = 0; v < 64; ++v, d += 16, p += 16) {
    float a[4], b[4];
    for (uint32_t k = 0; k < 4; ++k) {
      a[k] = LdF(p + 4 * k);
      b[k] = LdF(d + 4 * k);
    }
    for (uint32_t k = 0; k < 4; ++k) {
      const float product = a[k] * g[k];
      StF(d + 4 * k, product + b[k]);
      g[k] = g[k] + r.step4;
    }
  }
}
inline void RampScale(uint8_t* d, const uint8_t* p, const Ramp& r) {
  float g[4] = {r.g[0], r.g[1], r.g[2], r.g[3]};
  for (uint32_t v = 0; v < 64; ++v, d += 16, p += 16) {
    float a[4];
    for (uint32_t k = 0; k < 4; ++k) a[k] = LdF(p + 4 * k);
    for (uint32_t k = 0; k < 4; ++k) {
      StF(d + 4 * k, a[k] * g[k]);
      g[k] = g[k] + r.step4;
    }
  }
}
inline void AddChannel(uint8_t* d, const uint8_t* p) {
  for (uint32_t v = 0; v < 64; ++v, d += 16, p += 16) {
    float a[4], b[4];
    for (uint32_t k = 0; k < 4; ++k) {
      a[k] = LdF(p + 4 * k);
      b[k] = LdF(d + 4 * k);
    }
    for (uint32_t k = 0; k < 4; ++k) StF(d + 4 * k, a[k] + b[k]);
  }
}
#endif

}

namespace n_82414798 {
template <class S>
inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kN82414798) || !pgr3::Runs<S>()) [[unlikely]] return false;
  const uint32_t buf = ctx.r3.u32;
  const uint32_t fmt = ctx.r4.u32 != 0 ? ctx.r4.u32 : buf + 12u;
  const uint32_t flags = ctx.r5.u32 & 0xFFu;
  pgr3_audio_mix::FormatPlan plan;
  if (!pgr3_audio_mix::PlanFormat(base, buf, pgr3::LdW(base, fmt + 4u), pgr3::LdB(base, fmt + 1u), flags, plan))
    [[unlikely]] return false;
  if (plan.code != 0) {
    ctx.r3.s64 = int64_t(int32_t(plan.code));
    ctx.r4.u64 = pgr3::LdB(base, buf + 21u);
    return true;
  }
  if (plan.clear_bytes != 0) {
    if (plan.clear_bytes > (1u << 20) || !detail::Straight(plan.clear_at, plan.clear_bytes)) [[unlikely]]
      return false;
    std::memset(::banjo::hot::Raw(base, plan.clear_at), 0, plan.clear_bytes);
    ::banjo::hot::Card(base, plan.clear_at, plan.clear_bytes);
  }
  const uint32_t channels = pgr3::LdB(base, fmt + 1u);
  pgr3::StB(base, buf + 21u, channels);
  ctx.r3.u64 = 0;
  ctx.r4.u64 = channels;
  return true;
}
}

namespace n_82412BF8 {
template <class C, class S>
inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!On(kN82412BF8) || !pgr3::Runs<S>()) [[unlikely]] return false;
  constexpr uint32_t kLock = 0x82949C80u;
  const uint32_t router = ctx.r3.u32, src_if = ctx.r4.u32, dst_if = ctx.r5.u32;
  if (src_if == 0 || dst_if == 0) [[unlikely]] return false;
  const uint32_t src_buf = src_if - 8u, dst_buf = dst_if - 8u;
  const uint32_t src_ch = pgr3::LdB(base, src_buf + 21u), src_smp = pgr3::LdW(base, src_buf + 28u);
  uint32_t dst_ch = pgr3::LdB(base, dst_buf + 21u);
  const uint32_t dst_smp = pgr3::LdW(base, dst_buf + 28u);
  const uint32_t mode = pgr3::LdB(base, router + 32u);
  if (mode == 1) {
    const uint32_t channels = pgr3::LdB(base, router + 29u);
    pgr3_audio_mix::FormatPlan plan;
    if (!pgr3_audio_mix::PlanFormat(base, dst_buf, pgr3::LdW(base, dst_buf + 24u), channels, 1u, plan)) [[unlikely]]
      return false;
    if (plan.code != 0) {
      ctx.r3.s64 = int64_t(int32_t(plan.code));
      return true;
    }
    dst_ch = channels;
  }
  if (src_ch > pgr3_audio_mix::kMaxChannels || dst_ch > pgr3_audio_mix::kMaxChannels || ((src_smp | dst_smp) & 15u))
    [[unlikely]] return false;
  const uint32_t src_bytes = src_ch << 10, dst_bytes = dst_ch << 10;
  if ((src_bytes && !detail::Straight(src_smp, src_bytes)) || (dst_bytes && !detail::Straight(dst_smp, dst_bytes)))
    [[unlikely]] return false;
  if (src_smp != dst_smp && pgr3_audio_mix::Overlap(src_smp, src_bytes, dst_smp, dst_bytes)) [[unlikely]] return false;
  if (pgr3_audio_mix::Overlap(dst_smp, dst_bytes, router, 36u)) [[unlikely]] return false;
  if (mode == 1) pgr3::StB(base, dst_buf + 21u, dst_ch);
  const uint64_t sp = ctx.r1.u64;
  ctx.r1.u64 = sp - 272u;
  C::__imp__KeRaiseIrqlToDpcLevel(ctx, base, s);
  const uint32_t irql = ctx.r3.u32, me = ctx.r13.u32;
  uint32_t depth = pgr3::LdW(base, kLock + 4u);
  if (depth == 0 || pgr3::LdW(base, kLock + 8u) != me) {
    ctx.r3.u64 = kLock;
    C::__imp__KeAcquireSpinLockAtRaisedIrql(ctx, base, s);
    pgr3::StW(base, kLock + 8u, me);
    pgr3::StB(base, kLock + 12u, irql);
    depth = pgr3::LdW(base, kLock + 4u);
  }
  pgr3::StW(base, kLock + 4u, depth + 1u);

  ctx.fpscr.enableFlushMode();
  uint8_t* const dp = ::banjo::hot::Raw(base, dst_smp);
  const uint8_t* const sp_ = ::banjo::hot::Raw(base, src_smp);
  if (pgr3::LdB(base, router + 20u) != 0) {
    const float per_sample = pgr3::Bits(pgr3::LdW(base, 0x820AD4E0u));
    const float per_vector = pgr3::Bits(pgr3::LdW(base, 0x82001190u));
    const float lane[4] = {pgr3::Bits(pgr3::LdW(base, 0x82000850u)), pgr3::Bits(pgr3::LdW(base, 0x8200084Cu)),
                           pgr3::Bits(pgr3::LdW(base, 0x82000F64u)), pgr3::Bits(pgr3::LdW(base, 0x8200124Cu))};
    for (uint32_t i = 0; i < pgr3::LdB(base, router + 20u); ++i) {
      const uint32_t e = pgr3::LdW(base, router + 24u) + 12u * i;
      const uint32_t sc = pgr3::LdB(base, e), dc = pgr3::LdB(base, e + 1u);
      if (dc >= dst_ch) continue;
      const uint32_t dst = dst_smp + (dc << 10);
      uint8_t* const d = dp + (dc << 10);
      if (sc >= src_ch) {
        if (pgr3::LdB(base, router + 32u) != 0) {
          std::memset(d, 0, 1024);
          ::banjo::hot::Card(base, dst, 1024u);
        }
        continue;
      }
      const uint32_t end_bits = pgr3::LdW(base, e + 8u);
      const float start = pgr3::Bits(pgr3::LdW(base, e + 4u)), end = pgr3::Bits(end_bits);
      const bool scale = pgr3::LdB(base, router + 32u) != 0;
      const uint8_t* const p = sp_ + (sc << 10);
      if (start == 0.0f && end == 0.0f) {
        if (scale) {
          std::memset(d, 0, 1024);
          ::banjo::hot::Card(base, dst, 1024u);
        }
      } else {
        const float step = (end - start) * per_sample;
        pgr3_audio_mix::Ramp r;
        r.step4 = step * per_vector;
        for (uint32_t k = 0; k < 4; ++k) r.g[k] = std::fma(step, lane[k], start);
        if (scale)
          pgr3_audio_mix::RampScale(d, p, r);
        else
          pgr3_audio_mix::RampAdd(d, p, r);
        ::banjo::hot::Card(base, dst, 1024u);
      }
      pgr3::StW(base, e + 4u, end_bits);
    }
  } else if (src_if != dst_if) {
    for (uint32_t ch = 0; ch < dst_ch; ++ch) {
      const uint32_t dst = dst_smp + (ch << 10);
      uint8_t* const d = dp + (ch << 10);
      const bool copy = pgr3::LdB(base, router + 32u) != 0;
      if (ch >= src_ch) {
        if (!copy) break;
        std::memset(d, 0, 1024);
      } else if (!copy) {
        pgr3_audio_mix::AddChannel(d, sp_ + (ch << 10));
      } else {
        std::memmove(d, sp_ + (ch << 10), 1024);
      }
      ::banjo::hot::Card(base, dst, 1024u);
    }
  }

  depth = pgr3::LdW(base, kLock + 4u);
  if (depth != 0 && pgr3::LdW(base, kLock + 8u) == me) {
    --depth;
    pgr3::StW(base, kLock + 4u, depth);
    if (depth == 0) {
      const uint32_t saved = pgr3::LdB(base, kLock + 12u);
      pgr3::StB(base, kLock + 12u, 0);
      pgr3::StW(base, kLock + 8u, 0);
      ctx.r3.u64 = kLock;
      C::__imp__KeReleaseSpinLockFromRaisedIrql(ctx, base, s);
      ctx.r3.u64 = saved;
      C::__imp__KfLowerIrql(ctx, base, s);
    }
  }
  ctx.r1.u64 = sp;
  ctx.r3.u64 = 0;
  return true;
}
}
