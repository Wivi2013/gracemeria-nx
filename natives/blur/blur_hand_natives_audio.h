#if defined(__SWITCH__) && !defined(REX_SITE_CACHE_OFF)
#define BLUR_CALL_VIRTUAL(fn) REX_CALL_INDIRECT_FUNC_AT(0, 0, fn)
#else
#define BLUR_CALL_VIRTUAL(fn) REX_CALL_INDIRECT_FUNC(fn)
#endif

extern "C" float blur_nx_voice_floor;
extern "C" bool blur_nx_skip_silent;
extern "C" bool blur_nx_skip_silent_fx;

namespace blur_audio {

[[gnu::always_inline]] inline uint32_t LdW(uint8_t* base, uint32_t a) {
  uint32_t v;
  std::memcpy(&v, ::banjo::hot::Raw(base, a), 4);
  return __builtin_bswap32(v);
}
[[gnu::always_inline]] inline uint32_t LdH(uint8_t* base, uint32_t a) {
  uint16_t v;
  std::memcpy(&v, ::banjo::hot::Raw(base, a), 2);
  return __builtin_bswap16(v);
}
[[gnu::always_inline]] inline uint32_t LdB(uint8_t* base, uint32_t a) { return *::banjo::hot::Raw(base, a); }
[[gnu::always_inline]] inline void StW(uint8_t* base, uint32_t a, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(::banjo::hot::Raw(base, a), &v, 4);
  ::banjo::hot::Card(base, a, 4);
}
[[gnu::always_inline]] inline float Bits(uint32_t b) { return std::bit_cast<float>(b); }
inline std::atomic<uint64_t> g_silent_nodes[4096];
[[gnu::always_inline]] inline std::atomic<uint64_t>& SilentEntry(uint32_t node) {
  return g_silent_nodes[(node * 2654435761u) >> 20];
}
[[gnu::always_inline]] inline void NoteSilent(uint32_t node, bool silent) {
  std::atomic<uint64_t>& e = SilentEntry(node);
  const uint64_t v = e.load(std::memory_order_relaxed);
  uint32_t count = uint32_t(v >> 32) == node ? uint32_t(v) : 0;
  count = silent ? (count < 255 ? count + 1 : 255) : 0;
  e.store((uint64_t(node) << 32) | count, std::memory_order_relaxed);
}
[[gnu::always_inline]] inline bool SettledSilent(uint32_t node) {
  const uint64_t v = SilentEntry(node).load(std::memory_order_relaxed);
  return uint32_t(v >> 32) == node && uint32_t(v) >= 128;
}
inline bool RowsZero(uint8_t* base, uint32_t a, uint32_t n) {
  const uint8_t* p = ::banjo::hot::Raw(base, a);
  constexpr uint64_t kNoSign = ~((uint64_t(1) << 7) | (uint64_t(1) << 39));
  for (uint32_t b = 0; b < n; b += 64) {
    uint64_t w[8];
    std::memcpy(w, p + b, 64);
    if (((w[0] | w[1] | w[2] | w[3] | w[4] | w[5] | w[6] | w[7]) & kNoSign) != 0) return false;
  }
  return true;
}

template <class S>
[[gnu::always_inline]] inline bool Runs() {
  return std::is_same_v<S, ::banjo::hot::Fast> && !::banjo::hot::GuardBusy();
}

enum : uint8_t { kSkip = 0, kAdd, kMad, kRamp };
struct Op {
  uint8_t kind;
  uint32_t src;
  float g;
  float step;
};

[[gnu::always_inline]] inline void MixRow(uint8_t* base, uint32_t d, const Op* ops, uint32_t n, bool fresh) {
  uint8_t* dp = ::banjo::hot::Raw(base, d);
  const uint8_t* sp[8];
  for (uint32_t k = 0; k < n; ++k) sp[k] = ::banjo::hot::Raw(base, ops[k].src);
  const simde__m128 zero = simde_mm_setzero_ps();
  const simde__m128 lane = simde_mm_set_ps(3.0f, 2.0f, 1.0f, 0.0f);
  for (uint32_t c = 0; c < 64; ++c) {
    simde__m128 acc = fresh ? zero : blur_swap::LoadWords(dp + 16 * c);
    for (uint32_t k = 0; k < n; ++k) {
      const simde__m128 sv = blur_swap::LoadWords(sp[k] + 16 * c);
      switch (ops[k].kind) {
        case kAdd:
          acc = simde_mm_add_ps(acc, sv);
          break;
        case kMad:
          acc = REX_VMADDFP(sv, simde_mm_set1_ps(ops[k].g), acc);
          break;
        default: {
          const simde__m128 idx = simde_mm_add_ps(simde_mm_set1_ps(float(4 * c)), lane);
          const simde__m128 gain = REX_VMADDFP(idx, simde_mm_set1_ps(ops[k].step), simde_mm_set1_ps(ops[k].g));
          acc = REX_VMADDFP(sv, gain, acc);
          break;
        }
      }
    }
    blur_swap::StoreWords(dp + 16 * c, acc);
  }
  ::banjo::hot::Card(base, d, 1024);
}

inline void MixRowSlow(uint8_t* base, uint32_t d, const Op& op) {
  for (uint32_t n = 0; n < 256; ++n) {
    const float sv = Bits(LdW(base, op.src + 4 * n));
    const float dv = Bits(LdW(base, d + 4 * n));
    float r;
    if (op.kind == kAdd) r = dv + sv;
    else if (op.kind == kMad) r = std::fma(sv, op.g, dv);
    else r = std::fma(sv, std::fma(float(n), op.step, op.g), dv);
    StW(base, d + 4 * n, std::bit_cast<uint32_t>(r));
  }
}

[[gnu::always_inline]] inline bool Apart(uint32_t a, uint32_t an, uint32_t b, uint32_t bn) {
  return !(uint32_t(a - b) < bn || uint32_t(b - a) < an);
}

}

namespace n_8230AD50 {
constexpr uint32_t kMaxRows = 8;
template <class C, class S>
inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  using namespace blur_audio;
  if (!On(kN8230AD50) || !Runs<S>()) [[unlikely]] return false;
  const uint32_t node = ctx.r3.u32, g = ctx.r4.u32, sp0 = ctx.r1.u32;
  if (!detail::Straight(node, 48) || !detail::Straight(g, 48)) [[unlikely]] return false;
  const uint32_t r11 = node + LdH(base, node + 26);
  const uint32_t kids = r11 + LdH(base, node + 38);
  const uint32_t cur = r11 + LdH(base, node + 46);
  const uint32_t tgt = r11 + LdH(base, node + 44);
  if (LdW(base, node + 8) == LdW(base, g + 0)) return true;
  const uint32_t index = LdW(base, node + 4);
  if (index == 0xFFFFFFFFu) return true;
  const uint32_t rows = (index << 2) + LdW(base, g + 28);
  const uint32_t outputs = LdH(base, node + 22);
  const uint32_t nkids = LdH(base, node + 36);
  const uint32_t inputs_field = LdH(base, node + 40);
  const uint32_t stride = LdH(base, node + 42);
  if (outputs > kMaxRows || inputs_field > kMaxRows) [[unlikely]] return false;
  if (outputs && !detail::Straight(rows & ~127u, outputs * 1024u + 128u)) [[unlikely]] return false;
  for (uint32_t i = 0; i < outputs; ++i) {
    const uint32_t z = (rows + (i << 10)) & ~127u;
    ::banjo::hot::Card(base, z, 1024);
    std::memset(::banjo::hot::Raw(base, z), 0, 1024);
  }
  bool fresh[kMaxRows];
  for (uint32_t i = 0; i < kMaxRows; ++i) fresh[i] = (rows & 127u) == 0;
  const bool mixes = LdB(base, node + 31) != 0;
  const uint32_t pool = LdW(base, g + 24);
  const float one = Bits(0x3F800000u), nought = Bits(0x00000000u);
  const uint32_t frame = sp0 - 208u;
  const auto pf = [&](uint32_t a) { __builtin_prefetch(::banjo::hot::Raw(base, a)); };
  const auto source_of = [&](uint32_t kk) -> uint32_t {
    const uint32_t e = kids + 8u * kk;
    if (LdW(base, e) != 2) return 0;
    const uint32_t ch = pool + LdW(base, e + 4);
    if (LdW(base, ch + 4) == 0xFFFFFFFFu || LdB(base, ch + 57) == 0) return 0;
    const uint32_t s52 = LdW(base, ch + 52);
    return s52 != 0xFFFFFFFFu && LdW(base, ch + 48) != 0xFFFFFFFFu ? pool + s52 : 0;
  };
  for (uint32_t kk = 0; kk < 3 && kk < nkids; ++kk) pf(pool + LdW(base, kids + 8u * kk + 4));
  for (uint32_t k = 0; k < nkids; ++k) {
    if (k + 3 < nkids) pf(pool + LdW(base, kids + 8u * (k + 3) + 4));
    if (k + 2 < nkids) {
      if (const uint32_t src2 = source_of(k + 2)) pf(src2);
    }
    if (k + 1 < nkids) {
      if (const uint32_t src1 = source_of(k + 1)) pf(LdW(base, src1) + 12);
    }
    const uint32_t entry = kids + 8u * k;
    const uint32_t type = LdW(base, entry);
    const uint32_t child = pool + LdW(base, entry + 4);
    const bool processed = type == 0 || type == 2 || type == 3 || type == 5;
    if (processed) {
      ctx.r3.u64 = child;
      ctx.r4.u64 = g;
      ctx.r1.u64 = frame;
      if (type == 0) C::sub_8230A4D8(ctx, base, s);
      else if (type == 2) C::sub_822E17C8(ctx, base, s);
      else if (type == 3) C::sub_8230AD50(ctx, base, s);
      else C::sub_822BD548(ctx, base, s);
      ctx.r1.u64 = sp0;
    }
    if (!mixes) continue;
    uint32_t src = 0;
    if (processed) src = (LdW(base, child + 4) << 2) + (type == 5 ? LdW(base, g + 32) : LdW(base, g + 28));
    const uint32_t inputs = REX_BLUR_STEREO_INPUTS(inputs_field, child);
    if (!inputs || !outputs) continue;
    const bool stereo = REX_BLUR_STEREO_ON(node);
    Op ops[kMaxRows][kMaxRows];
    for (uint32_t j = 0; j < inputs; ++j) {
      for (uint32_t i = 0; i < outputs; ++i) {
        const uint32_t w = ((inputs_field * k + j) * stride + i) << 2;
        if (LdB(base, g + 44)) {
          StW(base, w + cur, 0);
          if (stereo)
            for (uint32_t kk = 2; kk < stride; ++kk) StW(base, w - (i << 2) + (kk << 2) + cur, 0);
        }
        if (LdB(base, g + 45)) {
          StW(base, w + tgt, 0);
          if (stereo)
            for (uint32_t kk = 2; kk < stride; ++kk) StW(base, w - (i << 2) + (kk << 2) + tgt, 0);
        }
        const uint32_t tb = stereo ? uint32_t(REX_BLUR_STEREO_FOLD(w + tgt, i, stride)) : LdW(base, w + tgt);
        const double f0 = rex::ppc::SingleToDoublePure(tb);
        const double f13 = double(stereo ? std::bit_cast<float>(uint32_t(REX_BLUR_STEREO_FOLD(w + cur, i, stride)))
                                         : Bits(LdW(base, w + cur)));
        Op& op = ops[j][i];
        op.src = src + (j << 10);
        if ((REX_BLUR_NX_RAMP_SAME(f13, f0) ? f0 : f13) == f0) {
          if ((REX_BLUR_NX_UNITY(f0, double(one)) ? double(one) : f0) == double(one)) {
            op.kind = kAdd;
          } else if ((REX_BLUR_NX_SILENT(f0) ? double(nought) : f0) == double(nought)) {
            op.kind = kSkip;
          } else {
            op.kind = kMad;
            op.g = Bits(rex::ppc::QuietSingleBits(tb));
          }
        } else {
          const double f12 = double(Bits(LdW(base, g + 16)));
          const double f10 = double(Bits(LdW(base, g + 20)));
          const double f11 = REX_FSUBS(f0, f13);
          const double f9 = REX_FADDS(f10, f12);
          const float start = float(REX_FMADDS_KNOWN(f12, f11, f13));
          const float end = float(REX_FMADDS_KNOWN(f9, f11, f13));
          op.kind = kRamp;
          op.g = start;
          op.step = (end - start) * Bits(LdW(base, 0x82B9D114u));
        }
      }
    }
    if (blur_nx_skip_silent && processed && detail::Straight(src, inputs << 10)) {
      REX_NX_CENSUS(40);
      const bool zero = RowsZero(base, src, inputs << 10);
      if (type == 2) NoteSilent(child, zero);
      if (zero) {
        REX_NX_CENSUS(41);
        for (uint32_t j = 0; j < inputs; ++j)
          for (uint32_t i = 0; i < outputs; ++i) ops[j][i].kind = kSkip;
      }
    }
    bool plain = detail::Straight(src, inputs << 10);
    for (uint32_t i = 0; i < outputs && plain; ++i) plain = Apart(rows + (i << 10), 1024, src, inputs << 10);
    if (plain) {
      for (uint32_t i = 0; i < outputs; ++i) {
        Op list[kMaxRows];
        uint32_t n = 0;
        for (uint32_t j = 0; j < inputs; ++j)
          if (ops[j][i].kind != kSkip) list[n++] = ops[j][i];
        if (!n) continue;
        MixRow(base, rows + (i << 10), list, n, fresh[i]);
        fresh[i] = false;
      }
    } else {
      for (uint32_t j = 0; j < inputs; ++j)
        for (uint32_t i = 0; i < outputs; ++i)
          if (ops[j][i].kind != kSkip) {
            MixRowSlow(base, rows + (i << 10), ops[j][i]);
            fresh[i] = false;
          }
    }
  }
  if (mixes) {
    ctx.r3.u64 = node;
    ctx.r4.u64 = g;
    ctx.r1.u64 = frame;
    C::sub_822BEDD0(ctx, base, s);
    ctx.r1.u64 = sp0;
  }
  if (int32_t(LdH(base, g + 6)) == int32_t(LdH(base, g + 4) - 1u)) {
    const uint32_t bytes = (LdH(base, node + 42) * LdH(base, node + 40) * LdH(base, node + 36)) << 2;
    if (bytes && detail::Straight(cur, bytes) && detail::Straight(tgt, bytes)) {
      ::banjo::hot::Card(base, cur, bytes);
      std::memmove(::banjo::hot::Raw(base, cur), ::banjo::hot::Raw(base, tgt), bytes);
    } else {
      for (uint32_t b = 0; b < bytes; b += 4) StW(base, cur + b, LdW(base, tgt + b));
    }
  }
  return true;
}
}

namespace n_822DA210 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  using namespace blur_audio;
  (void)s;
  if (!On(kN822DA210) || !Runs<S>()) [[unlikely]] return false;
  const uint32_t p = ctx.r3.u32, buf = ctx.r4.u32;
  if (!detail::Straight(p, 92)) [[unlikely]] return false;
  const uint32_t rows = LdH(base, p + 8);
  if (rows && (!detail::Straight(buf, rows * 1024u) || !detail::Straight(p + 28, 4u * rows) ||
               !Apart(buf, rows * 1024u, p, 92) || !Apart(buf, rows * 1024u, p + 28, 4u * rows))) [[unlikely]]
    return false;
  ctx.r3.u64 = 1;
  if (LdB(base, p + 10) == 0 || LdB(base, 0x82C8E081u) != 0) return true;
  const float k = Bits(LdW(base, 0x82B9D114u));
  const float c76 = Bits(LdW(base, p + 76)), c84 = Bits(LdW(base, p + 84)), c80 = Bits(LdW(base, p + 80));
  const float start = c76 * c84;
  const float slope = std::fma(c80, c76, -start) * k;
  const simde__m128 vstart = simde_mm_set1_ps(start), vslope = simde_mm_set1_ps(slope);
  const simde__m128 lane = simde_mm_set_ps(3.0f, 2.0f, 1.0f, 0.0f);
  uint8_t* const rp = rows ? ::banjo::hot::Raw(base, buf) : nullptr;
  const bool meter = LdB(base, p + 88) == 0;
  const bool unity = start == 1.0f && slope == 0.0f;
  REX_NX_CENSUS(38);
  REX_NX_CENSUS_IF(unity, 39);
  double f6 = 0.0;
  if (!meter && unity) {
  } else if (!meter) {
    for (uint32_t r = 0; r < rows; ++r)
      for (uint32_t c = 0; c < 64; ++c) {
        uint8_t* q = rp + r * 1024u + 16u * c;
        const simde__m128 n = simde_mm_add_ps(simde_mm_set1_ps(float(4 * c)), lane);
        blur_swap::StoreWords(q, simde_mm_mul_ps(REX_VMADDFP(n, vslope, vstart), blur_swap::LoadWords(q)));
      }
    if (rows) ::banjo::hot::Card(base, buf, rows * 1024u);
  } else {
    const float b = Bits(LdW(base, p + 16)), a = Bits(LdW(base, p + 20));
    const simde__m128 vb = simde_mm_set1_ps(b), va = simde_mm_set1_ps(a);
    for (uint32_t r0 = 0; r0 < rows; r0 += 4) {
      const uint32_t nr = rows - r0 < 4 ? rows - r0 : 4;
      alignas(16) float st[4] = {0, 0, 0, 0};
      for (uint32_t l = 0; l < nr; ++l) st[l] = Bits(LdW(base, p + 28 + 4 * (r0 + l)));
      simde__m128 acc = simde_mm_load_ps(st);
      for (uint32_t c = 0; c < 64; ++c) {
        simde__m128 x[4];
        const simde__m128 n = simde_mm_add_ps(simde_mm_set1_ps(float(4 * c)), lane);
        const simde__m128 gain = REX_VMADDFP(n, vslope, vstart);
        for (uint32_t l = 0; l < 4; ++l) {
          if (l < nr) {
            uint8_t* q = rp + (r0 + l) * 1024u + 16u * c;
            x[l] = blur_swap::LoadWords(q);
            if (!unity) blur_swap::StoreWords(q, simde_mm_mul_ps(x[l], gain));
          } else {
            x[l] = simde_mm_setzero_ps();
          }
        }
        const simde__m128 t0 = simde_mm_unpacklo_ps(x[0], x[1]), t1 = simde_mm_unpackhi_ps(x[0], x[1]);
        const simde__m128 t2 = simde_mm_unpacklo_ps(x[2], x[3]), t3 = simde_mm_unpackhi_ps(x[2], x[3]);
        const simde__m128 e0 = simde_mm_movelh_ps(t0, t2), e1 = simde_mm_movehl_ps(t2, t0);
        const simde__m128 e2 = simde_mm_movelh_ps(t1, t3), e3 = simde_mm_movehl_ps(t3, t1);
        acc = REX_VMADDFP(simde_mm_mul_ps(e0, e0), vb, simde_mm_mul_ps(va, acc));
        acc = REX_VMADDFP(simde_mm_mul_ps(e1, e1), vb, simde_mm_mul_ps(va, acc));
        acc = REX_VMADDFP(simde_mm_mul_ps(e2, e2), vb, simde_mm_mul_ps(va, acc));
        acc = REX_VMADDFP(simde_mm_mul_ps(e3, e3), vb, simde_mm_mul_ps(va, acc));
      }
      simde_mm_store_ps(st, acc);
      for (uint32_t l = 0; l < nr; ++l) {
        StW(base, p + 28 + 4 * (r0 + l), std::bit_cast<uint32_t>(st[l]));
        f6 = double(float(double(st[l]) + f6));
      }
    }
    if (rows && !unity) ::banjo::hot::Card(base, buf, rows * 1024u);
    const double f0 = 1.0, f7 = 0.0, half = double(Bits(0x3F000000u));
    const double f10 = double(float(double(int64_t(int32_t(rows)))));
    const double f9 = REX_FDIVS(f6, f10);
    const double f8 = double(float(1.0 / sqrt(f9)));
    const double f6n = -f9;
    const double f5 = double(float(f8));
    const double f4 = REX_FMULS(f5, f5);
    const double f3 = -REX_FMADDS(f4, f9, -f0);
    const double f2 = REX_FMULS(f3, f5);
    const double f1 = REX_FMADDS(f2, half, f5);
    const double f12 = REX_FMULS(f1, f1);
    const double f11 = -REX_FMADDS(f12, f9, -f0);
    const double f10b = REX_FMULS(f11, f1);
    const double f8b = REX_FMADDS(f10b, half, f1);
    const double f5b = rex::ppc::GeZeroAnyMode(f8b) ? f8b : f7;
    const double f4b = double(float(f5b * f9));
    const double f3b = rex::ppc::GeZeroAnyMode(f6n) ? f7 : f4b;
    StW(base, p + 52, std::bit_cast<uint32_t>(float(f3b)));
  }
  {
    const double f0 = 1.0;
    const double f13 = double(Bits(LdW(base, p + 52)));
    const double f11 = double(Bits(LdW(base, p + 68)));
    const double f10 = double(float(1.0 / f13));
    const double f9 = double(float(f13 - f11));
    const double f8 = double(Bits(LdW(base, p + 72)));
    const uint32_t fb12 = LdW(base, p + 80);
    const double f12 = rex::ppc::SingleToDoublePure(fb12);
    StW(base, p + 84, rex::ppc::QuietSingleBits(fb12));
    const double f7 = REX_FMADDS(f8, f9, f11);
    const double f6 = double(float(f10 * f7));
    const double target = rex::ppc::GeZeroAnyMode(f9) ? f6 : f0;
    if (target < f12) {
      const double att = double(Bits(LdW(base, p + 60)));
      const double g = -REX_FMADDS(att, target, -f12);
      StW(base, p + 80, std::bit_cast<uint32_t>(float(g)));
      const double d = double(float(g - target));
      StW(base, p + 80, std::bit_cast<uint32_t>(float(rex::ppc::GeZeroAnyMode(d) ? g : target)));
    } else if (target > f12) {
      const double rel = double(Bits(LdW(base, p + 64)));
      const double g = REX_FMADDS(rel, target, f12);
      StW(base, p + 80, std::bit_cast<uint32_t>(float(g)));
      const double d = double(float(f0 - g));
      StW(base, p + 80, std::bit_cast<uint32_t>(float(rex::ppc::GeZeroAnyMode(d) ? g : f0)));
    }
  }
  return true;
}
}

namespace n_8230B778 {
constexpr uint32_t kMaxRows = 64;
template <class C, class S>
inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  using namespace blur_audio;
  if (!On(kN8230B778) || !Runs<S>()) [[unlikely]] return false;
  const uint32_t node = ctx.r3.u32, g = ctx.r4.u32, sp0 = ctx.r1.u32;
  if (!detail::Straight(node, 64) || !detail::Straight(g, 48)) [[unlikely]] return false;
  const uint32_t type = LdW(base, node + 36);
  if (type == 0xFFFFFFFFu) return true;
  if (LdH(base, node + 22) > kMaxRows) [[unlikely]] return false;
  const uint32_t child = LdW(base, g + 24) + LdW(base, node + 40);
  if (type == 0 || type == 2 || type == 3 || type == 5) {
    ctx.r3.u64 = child;
    ctx.r4.u64 = g;
    ctx.r1.u64 = sp0 - 128u;
    if (type == 0) C::sub_8230A4D8(ctx, base, s);
    else if (type == 2) C::sub_822E17C8(ctx, base, s);
    else if (type == 3) C::sub_8230AD50(ctx, base, s);
    else C::sub_822BD548(ctx, base, s);
    ctx.r1.u64 = sp0;
  }
  const uint32_t t2 = LdW(base, node + 36);
  uint32_t src = 0;
  if (t2 == 0 || t2 == 2 || t2 == 3 || t2 == 5) {
    const uint32_t at = t2 == 5 ? LdW(base, g + 32) : LdW(base, g + 28);
    src = (LdW(base, LdW(base, g + 24) + LdW(base, node + 40) + 4) << 2) + at;
  }
  const uint32_t r10 = LdW(base, node + 60) << 2;
  const uint32_t r9 = LdW(base, g + 32);
  const uint32_t dst = r10 + r9;
  const uint32_t rows = LdH(base, node + 22);
  if (!rows) {
    ctx.r8.u64 = 0;
    ctx.r9.u64 = r9;
    ctx.r10.u64 = r10;
    return true;
  }
  const uint32_t bytes = rows << 10;
  const bool plain = (dst & 15u) == 0 && (src & 15u) == 0 && detail::Straight(dst, bytes) &&
                     detail::Straight(src, bytes) && Apart(dst, bytes, src, bytes);
  if (plain) {
    ::banjo::hot::Card(base, dst, bytes);
    std::memmove(::banjo::hot::Raw(base, dst), ::banjo::hot::Raw(base, src), bytes);
    ctx.r3.s64 = 96;
    ctx.r4.s64 = 112;
    ctx.r5.s64 = 144;
    ctx.r6.s64 = 160;
    ctx.r7.s64 = 176;
    ctx.r8.s64 = 192;
    ctx.r9.s64 = 208;
    ctx.r10.s64 = int64_t(uint64_t(dst + ((rows - 1) << 10))) + 1056;
    return true;
  }
  ctx.r1.u64 = sp0 - 128u;
  for (uint32_t k = 0; k < rows; ++k) {
    ctx.r3.u64 = dst + (k << 10);
    ctx.r4.u64 = src + (k << 10);
    C::sub_822EA3C0(ctx, base, s);
  }
  ctx.r1.u64 = sp0;
  return true;
}
}

namespace n_822E17C8 {
template <class C, class S>
inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  using namespace blur_audio;
  if (!On(kN822E17C8) || !Runs<S>()) [[unlikely]] return false;
  const uint32_t node = ctx.r3.u32, g = ctx.r4.u32, sp0 = ctx.r1.u32;
  if (!detail::Straight(node, 64) || !detail::Straight(g, 48)) [[unlikely]] return false;
  if (LdW(base, node + 8) == LdW(base, g + 0)) return true;
  double f30, f31;
  if (LdB(base, node + 59) != 0) {
    f31 = double(Bits(LdW(base, node + 44)));
    f30 = LdH(base, g + 6) == 0 ? double(Bits(LdW(base, node + 40))) : f31;
  } else {
    const double f0 = double(Bits(LdW(base, node + 40)));
    ctx.f13.f64 = double(Bits(LdW(base, g + 20)));
    ctx.f12.f64 = double(Bits(LdW(base, g + 16)));
    ctx.f11.f64 = double(Bits(LdW(base, node + 44)));
    ctx.f10.f64 = REX_FADDS(ctx.f13.f64, ctx.f12.f64);
    ctx.f9.f64 = REX_FSUBS(ctx.f11.f64, f0);
    f30 = double(Bits(LdW(base, node + 36)));
    f31 = REX_FMADDS_KNOWN(ctx.f10.f64, ctx.f9.f64, f0);
  }
  const uint32_t frame = sp0 - 144u;
  const uint32_t index = LdW(base, node + 4);
  bool zeroed = false;
  if (index != 0xFFFFFFFFu) {
    const uint32_t rows = (index << 2) + LdW(base, g + 28);
    uint32_t source = 0;
    if (LdW(base, node + 52) != 0xFFFFFFFFu && LdW(base, node + 48) != 0xFFFFFFFFu)
      source = LdW(base, g + 24) + LdW(base, node + 52);
    ctx.r1.u64 = frame;
    const auto zero_rows = [&] {
      ctx.r3.u64 = rows;
      ctx.r4.u64 = LdH(base, node + 22);
      C::sub_822E4698(ctx, base, s);
    };
    const auto call_virtual = [&](uint32_t slot) {
      const uint32_t fn = LdW(base, LdW(base, source) + slot);
      BLUR_CALL_VIRTUAL(fn);
    };
    if (LdB(base, node + 57) != 0 && source != 0) {
      const double thr = double(Bits(LdW(base, 0x8202E3FCu)));
      const bool inaudible = !(f30 >= thr) && f31 < thr;
      const bool floored = !inaudible && blur_nx_voice_floor > 0.0f && !(std::fabs(f30) >= double(blur_nx_voice_floor)) &&
                           std::fabs(f31) < double(blur_nx_voice_floor);
      REX_NX_CENSUS(35);
      REX_NX_CENSUS_IF(inaudible, 36);
      REX_NX_CENSUS_IF(floored, 37);
      if (inaudible || floored || LdB(base, node + 31) == 0) {
        zeroed = true;
        zero_rows();
        ctx.r3.u64 = source;
        ctx.r4.u64 = g;
        call_virtual(24);
      } else {
        ctx.r3.u64 = source;
        ctx.r4.u64 = rows;
        ctx.r5.u64 = g;
        call_virtual(20);
        ctx.r3.u64 = source;
        ctx.r4.u64 = g + 36;
        call_virtual(12);
        if ((ctx.r3.u32 & 0xFFu) == 0) f31 = double(Bits(0x00000000u));
        const double one = double(Bits(0x3F800000u));
        if (!(f30 == one) && !(f31 == one)) {
          const uint32_t n = LdH(base, node + 22);
          for (uint32_t k = 0; k < n; ++k) {
            ctx.r3.u64 = rows + (k << 10);
            ctx.r4.u64 = rows + (k << 10);
            if (f30 == f31) {
              ctx.f1.f64 = f31;
              C::sub_822E4810(ctx, base, s);
            } else {
              ctx.r7.s64 = 256;
              ctx.f2.f64 = f31;
              ctx.f1.f64 = f30;
              C::sub_822E48F8(ctx, base, s);
            }
          }
        }
      }
      ctx.r3.u64 = source;
      ctx.r4.u64 = g + 36;
      call_virtual(12);
      if ((ctx.r3.u32 & 0xFFu) == 0) {
        *::banjo::hot::Raw(base, node + 57) = 0;
        ::banjo::hot::Card(base, node + 57, 1);
      }
    } else {
      zeroed = true;
      zero_rows();
    }
    if (zeroed && blur_nx_skip_silent_fx && SettledSilent(node)) {
      REX_NX_CENSUS(42);
      if (LdW(base, node + 8) != LdW(base, g + 0) && LdW(base, node + 4) != 0xFFFFFFFFu) StW(base, node + 8, LdW(base, g + 0));
      ctx.r3.u64 = 1;
    } else {
      ctx.r3.u64 = node;
      ctx.r4.u64 = g;
      C::sub_822BEDD0(ctx, base, s);
    }
    ctx.r1.u64 = sp0;
  }
  StW(base, node + 36, std::bit_cast<uint32_t>(float(f31)));
  ctx.r10.u64 = LdH(base, g + 6);
  ctx.r9.s64 = int64_t(LdH(base, g + 4)) - 1;
  if (ctx.r10.s32 == ctx.r9.s32) StW(base, node + 40, rex::ppc::QuietSingleBits(LdW(base, node + 44)));
  return true;
}
}

namespace n_822BEDD0 {
template <class C, class S>
inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  using namespace blur_audio;
  if (!On(kN822BEDD0) || !Runs<S>()) [[unlikely]] return false;
  const uint32_t node = ctx.r3.u32, g = ctx.r4.u32, sp0 = ctx.r1.u32;
  if (!detail::Straight(node, 32) || !detail::Straight(g, 32)) [[unlikely]] return false;
  const uint32_t list = node + LdH(base, node + 26);
  if (LdW(base, node + 8) != LdW(base, g + 0) && LdW(base, node + 4) != 0xFFFFFFFFu) {
    const uint32_t rows = (LdW(base, node + 4) << 2) + LdW(base, g + 28);
    ctx.r1.u64 = sp0 - 128u;
    for (uint32_t k = 0; k < LdH(base, node + 24); ++k) {
      const uint32_t entry = list + 8u * k;
      const uint32_t type = LdW(base, entry);
      if (type == 0xFFFFFFFFu) continue;
      const uint32_t effect = LdW(base, g + 24) + LdW(base, entry + 4);
      ctx.r6.u64 = LdB(base, node + 31);
      ctx.r3.u64 = effect;
      ctx.r4.u64 = rows;
      ctx.r5.u64 = g;
      switch (type - 2u) {
        case 0: C::sub_822E80E0(ctx, base, s); break;
        case 1: C::sub_822E53C8(ctx, base, s); break;
        case 2: C::sub_822E57E0(ctx, base, s); break;
        case 4: C::sub_822E4FE8(ctx, base, s); break;
        case 6: C::sub_822E6E98(ctx, base, s); break;
        case 10: C::sub_822E61E0(ctx, base, s); break;
        case 11: C::sub_822E8418(ctx, base, s); break;
        case 16: C::sub_822DA210(ctx, base, s); break;
        case 18: C::sub_822E69A0(ctx, base, s); break;
        case 19: C::sub_822E98B0(ctx, base, s); break;
        case 21: C::sub_822E95F8(ctx, base, s); break;
        case 22: C::sub_822BD5E8(ctx, base, s); break;
        case 23: C::sub_822BD6E8(ctx, base, s); break;
        case 25: C::sub_822E4EA0(ctx, base, s); break;
        default: break;
      }
    }
    ctx.r1.u64 = sp0;
    StW(base, node + 8, LdW(base, g + 0));
  }
  ctx.r3.u64 = 1;
  return true;
}
}

namespace n_822E98B0 {
template <class C, class S>
inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  using namespace blur_audio;
  if (!On(kN822E98B0) || !Runs<S>()) [[unlikely]] return false;
  const uint32_t p = ctx.r3.u32, row = ctx.r4.u32, sp0 = ctx.r1.u32, frame = sp0 - 368u;
  if (!detail::Straight(p, 272) || !detail::Straight(frame + 80, 300)) [[unlikely]] return false;
  if (LdB(base, p + 10) == 0 || LdB(base, 0x82C9E1E5u) != 0) {
    ctx.r3.u64 = 1;
    return true;
  }
  const uint32_t n = LdW(base, p + 164);
  if (LdB(base, p + 212) != 0 || n == 0 || n > 0x7FFFFFFFu) [[unlikely]] return false;
  const auto StStack = [&](uint32_t a, uint32_t v) {
    v = __builtin_bswap32(v);
    std::memcpy(::banjo::hot::Raw(base, a), &v, 4);
  };
  const auto LdD = [&](uint32_t a) {
    uint64_t v;
    std::memcpy(&v, ::banjo::hot::Raw(base, a), 8);
    return __builtin_bswap64(v);
  };
  const auto Mod = [](uint32_t a, uint32_t m) { return uint32_t(int32_t(a) - (int32_t(a) / int32_t(m)) * int32_t(m)); };
  StStack(sp0 + 28, row);
  ctx.r1.u64 = frame;
  constexpr uint32_t kIndex = 0x82C9E1ECu, kFirst = 0x82C9E1F0u;
  uint32_t idx;
  const uint32_t first = LdW(base, kFirst);
  if ((first & 1u) == 0) {
    StW(base, kFirst, first | 1u);
    idx = LdW(base, p + 164) - 256u;
  } else {
    idx = LdW(base, kIndex);
  }
  StW(base, kIndex, Mod(idx + 256u, n));
  ctx.r3.u64 = (LdW(base, p + 264) << 2) + LdW(base, p + 60);
  ctx.r4.u64 = row;
  C::sub_822EA3C0(ctx, base, s);
  StW(base, kIndex, Mod(LdW(base, kIndex) + 256u, LdW(base, p + 164)));
  const int32_t parts = int32_t(LdW(base, p + 124));
  for (int32_t k = 0; k < int32_t(LdW(base, p + 124)); ++k) {
    const uint32_t at = LdW(base, p + 264) + 256u * uint32_t(k);
    const uint32_t m = LdW(base, p + 164);
    ctx.r3.u64 = LdW(base, p + 64) + 1024u * uint32_t(k);
    ctx.r4.u64 = ((at - (at / m) * m) << 2) + LdW(base, p + 60);
    ctx.r5.u64 = 1024u * uint32_t(k) + LdW(base, p + 80);
    C::sub_822EA170(ctx, base, s);
  }
  (void)parts;
  ctx.r4.u64 = LdW(base, p + 164);
  ctx.r3.u64 = LdW(base, p + 64);
  C::sub_822D84C8(ctx, base, s);
  {
    const uint64_t a156 = LdD(p + 156);
    uint64_t be = __builtin_bswap64(a156);
    std::memcpy(::banjo::hot::Raw(base, frame + 88), &be, 8);
    ctx.r3.u64 = p;
    ctx.r5.u64 = LdW(base, p + 164);
    ctx.r4.u64 = LdW(base, p + 64);
    ctx.r6.u64 = LdD(p + 116);
    ctx.r7.u64 = LdD(p + 124);
    ctx.r8.u64 = LdD(p + 132);
    ctx.r9.u64 = LdD(p + 140);
    ctx.r10.u64 = LdD(p + 148);
    C::sub_822E9198(ctx, base, s);
  }
  ctx.r4.u64 = LdW(base, p + 164);
  ctx.r3.u64 = LdW(base, p + 64);
  C::sub_822D8918(ctx, base, s);
  const double f31 = double(Bits(LdW(base, 0x8202E764u)));
  for (int32_t k = 0; k < int32_t(LdW(base, p + 124)); ++k) {
    const uint32_t w = LdW(base, p + 64) + 1024u * uint32_t(k);
    ctx.r4.u64 = w;
    ctx.r5.u64 = 1024u * uint32_t(k) + LdW(base, p + 80);
    ctx.r3.u64 = w;
    C::sub_822EA170(ctx, base, s);
    ctx.r4.u64 = LdW(base, p + 64) + 1024u * uint32_t(k);
    ctx.f1.f64 = REX_FMULS(double(Bits(LdW(base, p + 48))), f31);
    ctx.r3.u64 = ctx.r4.u64;
    C::sub_822E4810(ctx, base, s);
    const uint32_t at = LdW(base, p + 264) + 256u * uint32_t(k);
    const uint32_t m = LdW(base, p + 164);
    ctx.r5.u64 = LdW(base, p + 64) + 1024u * uint32_t(k);
    ctx.r4.u64 = ((at - (at / m) * m) << 2) + LdW(base, p + 68);
    ctx.r3.u64 = ctx.r4.u64;
    C::sub_822E9F20(ctx, base, s);
  }
  ctx.r3.u64 = row;
  ctx.r4.u64 = (LdW(base, p + 264) << 2) + LdW(base, p + 68);
  C::sub_822EA3C0(ctx, base, s);
  {
    const uint32_t z = (LdW(base, p + 264) << 2) + LdW(base, p + 68);
    for (uint32_t b = 0; b < 1024; b += 128) {
      const uint32_t at = (z + b) & ~127u;
      ::banjo::hot::Card(base, at, 128);
      std::memset(::banjo::hot::Raw(base, at), 0, 128);
    }
  }
  const uint64_t r8 = uint64_t(LdW(base, p + 264)) + 256u;
  const uint32_t r9 = LdW(base, p + 164);
  const int32_t q = int32_t(uint32_t(r8)) / int32_t(r9);
  const uint32_t rot = (uint32_t(r8) << 1) | (uint32_t(r8) >> 31);
  const int64_t r6 = int64_t(q) * int64_t(int32_t(r9));
  const uint64_t r4 = r8 - uint64_t(r6);
  StW(base, p + 264, uint32_t(r4));
  ctx.r10.s64 = 896;
  ctx.r3.s64 = 1;
  ctx.r8.u64 = r8;
  ctx.r9.u64 = r9;
  ctx.r7.s64 = q;
  ctx.r5.u64 = uint64_t(rot) - 1u;
  ctx.r6.s64 = r6;
  ctx.r4.u64 = r4;
  ctx.r1.u64 = sp0;
  return true;
}
}
