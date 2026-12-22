namespace pgr4rv {

using u8 = uint8_t;
using u32 = uint32_t;

[[gnu::always_inline]] inline u32 Ld32(const u8* p) {
  u32 v;
  std::memcpy(&v, p, 4);
  return __builtin_bswap32(v);
}
[[gnu::always_inline]] inline void St32(u8* p, u32 v) {
  v = __builtin_bswap32(v);
  std::memcpy(p, &v, 4);
}
[[gnu::always_inline]] inline float LdF(const u8* p) { return std::bit_cast<float>(Ld32(p)); }
[[gnu::always_inline]] inline void StF(u8* p, float f) { St32(p, std::bit_cast<u32>(f)); }
[[gnu::always_inline]] inline float Q(float f) {
  u32 w = std::bit_cast<u32>(f);
  if ((w & 0x7FC00000u) == 0x7F800000u && (w & 0x003FFFFFu)) w |= 0x00400000u;
  return std::bit_cast<float>(w);
}
[[gnu::always_inline]] inline float Fm(float a, float c, float b) { return __builtin_fmaf(a, c, b); }

using F4 = float __attribute__((vector_size(16)));
using B16 = uint8_t __attribute__((vector_size(16)));

[[gnu::always_inline]] inline F4 Splat(float f) { return F4{f, f, f, f}; }
template <class T>
[[gnu::always_inline]] inline T At(const float* p) {
  if constexpr (std::is_same_v<T, float>) {
    return *p;
  } else {
    F4 v;
    std::memcpy(&v, p, 16);
    return v;
  }
}
[[gnu::always_inline]] inline void Put(float* p, F4 v) { std::memcpy(p, &v, 16); }
[[gnu::always_inline]] inline B16 Swap32(B16 b) {
  return __builtin_shufflevector(b, b, 3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12);
}
[[gnu::always_inline]] inline F4 LdF4(const u8* p) {
  B16 b;
  std::memcpy(&b, p, 16);
  b = Swap32(b);
  F4 v;
  std::memcpy(&v, &b, 16);
  return v;
}
[[gnu::always_inline]] inline void StF4(u8* p, F4 v) {
  B16 b;
  std::memcpy(&b, &v, 16);
  b = Swap32(b);
  std::memcpy(p, &b, 16);
}
[[gnu::always_inline]] inline F4 Fm(F4 a, F4 c, F4 b) {
#if defined(__aarch64__)
  return F4(vfmaq_f32(float32x4_t(b), float32x4_t(a), float32x4_t(c)));
#else
  return F4{__builtin_fmaf(a[0], c[0], b[0]), __builtin_fmaf(a[1], c[1], b[1]), __builtin_fmaf(a[2], c[2], b[2]),
            __builtin_fmaf(a[3], c[3], b[3])};
#endif
}

template <u32 M>
[[gnu::noinline, gnu::cold]] inline F4 LineLd4Wrap(const u8* line, u32 i) {
  return F4{LdF(line + 4 * i), LdF(line + 4 * ((i + 1) & M)), LdF(line + 4 * ((i + 2) & M)),
            LdF(line + 4 * ((i + 3) & M))};
}
template <u32 M>
[[gnu::noinline, gnu::cold]] inline void LineSt4Wrap(u8* line, u32 i, F4 v) {
  for (u32 k = 0; k < 4; ++k) StF(line + 4 * ((i + k) & M), v[k]);
}
template <u32 M>
[[gnu::always_inline]] inline F4 LineLd4(const u8* line, u32 i) {
  i &= M;
  if (i <= M - 3) [[likely]]
    return LdF4(line + 4 * i);
  return LineLd4Wrap<M>(line, i);
}
template <u32 M>
[[gnu::always_inline]] inline void LineSt4(u8* line, u32 i, F4 v) {
  i &= M;
  if (i <= M - 3) [[likely]]
    StF4(line + 4 * i, v);
  else
    LineSt4Wrap<M>(line, i, v);
}
template <u32 M>
[[gnu::always_inline]] inline bool GroupSafe(u32 d) {
  d &= M;
  return d == 0 || d >= 4;
}

struct Consts {
  float one, step, idle, fade_scale, copy_step, late_out, tap_in;
};

constexpr u32 kFrame = 17872;
constexpr u32 kImgLo = 128;
constexpr u32 kImgBytes = kImgLo + kFrame + 32;
constexpr u32 kRoom = 309712;
constexpr u32 kInputSpan = 1040;

struct Call {
  u8* base;
  u32 room;
  u8* r;
  u32 F;
  float* img;
  [[gnu::always_inline]] float* At(int32_t off) const { return img + (int32_t(kImgLo) + off) / 4; }
  [[gnu::always_inline]] u32 G(const float* p) const { return F - kImgLo + u32(p - img) * 4u; }
  [[gnu::always_inline]] void CardW(u32 off) const { pgr4a::CardV(base, room + off, 4); }
  [[gnu::always_inline]] void CardRing(u32 line_off, u32 N, u32 w, u32 n) const {
    w &= N - 1;
    const u32 first = (N - w < n) ? N - w : n;
    pgr4a::CardV(base, room + line_off + 4 * w, 4 * first);
    if (first < n) pgr4a::CardV(base, room + line_off, 4 * (n - first));
  }
  [[gnu::always_inline]] void SetW(int32_t off, u32 v) const { std::memcpy(At(off), &v, 4); }
};

template <u32 N, bool kCopyPath>
inline void VarDelay(const Call& c, u32 o_off, const float* in, float* out, const Consts& k, float* fct) {
  constexpr u32 M = N - 1;
  u8* const o = c.r + o_off;
  u8* const line = o + 32;
  out[0] = Q(LdF(o + 20));
  const u32 w = Ld32(o + 24);
  u32 dA = Ld32(o + 8);
  u32 dB = Ld32(o + 12);
  float xf = LdF(o + 4);
  const bool fading = (dA - dB > 4u) || (dB - dA > 4u);
  const u32 fw = u32(uint64_t(rex::ppc::fctidz(double(xf * k.fade_scale))));
  std::memcpy(fct, &fw, 4);
  const u32 n = fw >> 1;
  if (n < 256) {
    float g = k.one - xf;
    const u32 n4 = n & ~3u;
    for (u32 j = 0; j < n; ++j) {
      const float a = LdF(line + 4 * ((w + j - dA) & M));
      const float b = LdF(line + 4 * ((w + j - dB) & M));
      StF(line + 4 * (w + j), Q(in[j]));
      out[j + 1] = (j < n4 && (j & 3) != 0) ? Fm(a, g, b * xf) : Fm(b, xf, a * g);
      xf = xf - k.step;
      g = g + k.step;
    }
    const u32 target = Ld32(o + 16);
    xf = (target == dA) ? k.idle : k.one;
    g = k.one - xf;
    St32(o + 12, dA);
    St32(o + 8, target);
    c.CardW(o_off + 8);
    c.CardW(o_off + 12);
    dB = dA;
    dA = target;
    for (u32 j = n; j < 256; ++j) {
      const float a = LdF(line + 4 * ((w + j - dA) & M));
      const float b = LdF(line + 4 * ((w + j - dB) & M));
      StF(line + 4 * (w + j), Q(in[j]));
      out[j + 1] = Fm(b, xf, a * g);
      xf = xf - k.step;
      g = g + k.step;
    }
    StF(o + 4, xf);
    St32(o + 24, (w + 256) & M);
    StF(o + 20, Q(out[256]));
    c.CardW(o_off + 4);
    c.CardW(o_off + 20);
    c.CardW(o_off + 24);
    c.CardRing(o_off + 32, N, w, 256);
    return;
  }
  if constexpr (kCopyPath) {
    const u32 wa = w - dA, wb = w - dB;
    if (w + 256 < N && wb + 256 < N && wa + 256 < N && int32_t(wb) >= 0 && int32_t(wa) >= 0 && !fading) {
      u8* dst = line + 4 * w;
      const u8* src = line + 4 * wb;
      for (u32 ch = 0; ch < 65; ++ch) {
        u32 old[4];
        std::memcpy(old, src + 16 * ch, 16);
        for (u32 q = 0; q < 4; ++q) St32(dst + 16 * ch + 4 * q, std::bit_cast<u32>(in[4 * ch + q]));
        for (u32 q = 0; q < 4; ++q) {
          const u32 v = __builtin_bswap32(old[q]);
          std::memcpy(out + 1 + 4 * ch + q, &v, 4);
        }
      }
      St32(o + 24, w + 256);
      StF(o + 4, xf - k.copy_step);
      StF(o + 20, Q(out[256]));
      c.CardW(o_off + 24);
      c.CardW(o_off + 4);
      c.CardW(o_off + 20);
      c.CardRing(o_off + 32, N, w, 260);
      return;
    }
  }
  alignas(16) float xs[256], gs[256];
  float g = k.one - xf;
  for (u32 j = 0; j < 256; ++j) {
    xs[j] = xf;
    gs[j] = g;
    g = g + k.step;
    xf = xf - k.step;
  }
  if (GroupSafe<M>(dA) && GroupSafe<M>(dB) && in != out + 2) {
    for (u32 j = 0; j < 256; j += 4) {
      const F4 a = LineLd4<M>(line, w - dA + j);
      const F4 b = LineLd4<M>(line, w - dB + j);
      const F4 x = At<F4>(in + j);
      F4 xq;
      for (u32 q = 0; q < 4; ++q) xq[q] = Q(x[q]);
      StF4(line + 4 * (w + j), xq);
      Put(out + j + 1, Fm(b, At<F4>(xs + j), a * At<F4>(gs + j)));
    }
  } else {
    for (u32 j = 0; j < 256; ++j) {
      const float a = LdF(line + 4 * ((w - dA + j) & M));
      const float b = LdF(line + 4 * ((w - dB + j) & M));
      StF(line + 4 * (w + j), Q(in[j]));
      out[j + 1] = Fm(b, xs[j], a * gs[j]);
    }
  }
  StF(o + 4, xf);
  St32(o + 24, (w + 256) & M);
  StF(o + 20, Q(out[256]));
  c.CardW(o_off + 4);
  c.CardW(o_off + 20);
  c.CardW(o_off + 24);
  c.CardRing(o_off + 32, N, w, 256);
}

inline void Occlusion(const Call& c, u32 o_off, const float* in, float* out, const Consts& k) {
  u8* const o = c.r + o_off;
  const float a = LdF(o + 28), gain = LdF(o + 24);
  float s2 = LdF(o + 20), s1 = LdF(o + 16);
  const float oma = k.one - a;
  const float g = gain * oma;
  out[0] = Q(s2);
  for (u32 j = 0; j < 256; ++j) {
    const float x = in[j];
    const float as1 = a * s1, as2 = a * s2;
    const float n1 = (j & 3) == 0 ? Fm(a, s1, x * g) : Fm(x * gain, oma, as1);
    const float n2 = Fm(g, s1, as2);
    s1 = n1;
    s2 = n2;
    out[j + 1] = n2;
  }
  StF(o + 16, s1);
  StF(o + 20, s2);
  c.CardW(o_off + 16);
  c.CardW(o_off + 20);
}

template <u32 N>
inline void ThreeTap(const Call& c, u32 o_off, const float* in, float* out1, float* out2) {
  constexpr u32 M = N - 1;
  u8* const o = c.r + o_off;
  u8* const line = o + 44;
  const u32 d0 = Ld32(o + 0), d1 = Ld32(o + 12), d2 = Ld32(o + 24), w = Ld32(o + 36);
  const float c0 = LdF(o + 4), c1 = LdF(o + 16), c2 = LdF(o + 28);
  out1[0] = Q(LdF(o + 8));
  out2[0] = Q(LdF(o + 32));
  const bool alias = (in < out1 + 260 && out1 < in + 256) || (in < out2 + 260 && out2 < in + 256);
  if (GroupSafe<M>(d0) && GroupSafe<M>(d1) && GroupSafe<M>(d2) && !alias) {
    const F4 c0v = Splat(c0), c1v = Splat(c1), c2v = Splat(c2);
    for (u32 j = 0; j < 256; j += 4) {
      const F4 t0 = LineLd4<M>(line, w - d0 + j);
      const F4 t1 = LineLd4<M>(line, w - d1 + j);
      const F4 t2 = LineLd4<M>(line, w - d2 + j);
      StF4(line + 4 * (w + j), At<F4>(in + j));
      Put(out2 + j + 1, t2 * c2v);
      Put(out1 + j + 1, Fm(t1, c1v, t0 * c0v));
    }
  } else {
    for (u32 j = 0; j < 256; ++j) {
      const float t0 = LdF(line + 4 * ((w - d0 + j) & M));
      const float t1 = LdF(line + 4 * ((w - d1 + j) & M));
      const float t2 = LdF(line + 4 * ((w - d2 + j) & M));
      StF(line + 4 * (w + j), in[j]);
      out2[j + 1] = t2 * c2;
      out1[j + 1] = Fm(t1, c1, t0 * c0);
    }
  }
  StF(o + 8, Q(out1[256]));
  StF(o + 32, Q(out2[256]));
  St32(o + 36, (w + 256) & M);
  c.CardW(o_off + 8);
  c.CardW(o_off + 32);
  c.CardW(o_off + 36);
  c.CardRing(o_off + 44, N, w, 256);
}

template <u32 N>
inline void AllpassRun(const Call& c, u32 o_off, const float* x, float* y) {
  constexpr u32 M = N - 1;
  u8* const o = c.r + o_off;
  u8* const line = o + 24;
  const u32 d = Ld32(o + 0), w = Ld32(o + 16);
  const float b = LdF(o + 4), a = LdF(o + 8);
  y[0] = Q(LdF(o + 12));
  if (GroupSafe<M>(d)) {
    const F4 av = Splat(a), bv = Splat(b);
    for (u32 j = 0; j < 256; j += 4) {
      const F4 t = LineLd4<M>(line, w - d + j);
      const F4 v = Fm(av, t, At<F4>(x + j));
      LineSt4<M>(line, w + j, v);
      Put(y + j + 1, Fm(bv, v, t));
    }
  } else {
    for (u32 j = 0; j < 256; ++j) {
      const float t = LdF(line + 4 * ((w - d + j) & M));
      const float v = Fm(a, t, x[j]);
      StF(line + 4 * ((w + j) & M), v);
      y[j + 1] = Fm(b, v, t);
    }
  }
  StF(o + 12, Q(y[256]));
  St32(o + 16, (w + 256) & M);
  c.CardW(o_off + 12);
  c.CardW(o_off + 16);
  c.CardRing(o_off + 24, N, w, 256);
}

template <u32 N>
inline void AllpassInPlace(const Call& c, u32 o_off, float* io) {
  alignas(16) float y[260];
  AllpassRun<N>(c, o_off, io, y);
  std::memcpy(io, y, 257 * sizeof(float));
}

inline void Allpass512Out(const Call& c, u32 o_off, float* in, float* out) {
  alignas(16) float y[260];
  AllpassRun<512>(c, o_off, in, y);
  std::memcpy(out, y, 256 * sizeof(float));
  in[256] = y[256];
}

inline void TwoTap1024(const Call& c, u32 o_off, const float* in, float* out1, float* out2) {
  constexpr u32 M = 1023;
  u8* const o = c.r + o_off;
  u8* const line = o + 32;
  const u32 d0 = Ld32(o + 0), d1 = Ld32(o + 12), w = Ld32(o + 24);
  const float c0 = LdF(o + 4), c1 = LdF(o + 16);
  out1[0] = Q(LdF(o + 8));
  out2[0] = Q(LdF(o + 20));
  const bool alias = (in < out1 + 260 && out1 < in + 256) || (in < out2 + 260 && out2 < in + 256);
  if (GroupSafe<M>(d0) && GroupSafe<M>(d1) && !alias) {
    const F4 c0v = Splat(c0), c1v = Splat(c1);
    for (u32 j = 0; j < 256; j += 4) {
      const F4 t0 = LineLd4<M>(line, w - d0 + j);
      const F4 t1 = LineLd4<M>(line, w - d1 + j);
      StF4(line + 4 * (w + j), At<F4>(in + j));
      Put(out1 + j + 1, t0 * c0v);
      Put(out2 + j + 1, t1 * c1v);
    }
  } else {
    for (u32 j = 0; j < 256; ++j) {
      const float t0 = LdF(line + 4 * ((w - d0 + j) & M));
      const float t1 = LdF(line + 4 * ((w - d1 + j) & M));
      StF(line + 4 * (w + j), in[j]);
      out1[j + 1] = t0 * c0;
      out2[j + 1] = t1 * c1;
    }
  }
  StF(o + 8, Q(out1[256]));
  StF(o + 20, Q(out2[256]));
  St32(o + 24, (w + 256) & M);
  c.CardW(o_off + 8);
  c.CardW(o_off + 20);
  c.CardW(o_off + 24);
  c.CardRing(o_off + 32, 1024, w, 256);
}

template <u32 N>
struct LineAllpass {
  static constexpr u32 M = N - 1;
  u8* line;
  u32 d, w, w0;
  float a, b, y;
  void Load(u8* o) {
    d = Ld32(o + 0);
    b = LdF(o + 4);
    a = LdF(o + 8);
    y = LdF(o + 12);
    w = w0 = Ld32(o + 16);
    line = o + 24;
  }
  void Store(u8* o) const {
    StF(o + 12, y);
    St32(o + 16, w);
  }
  void Cards(const Call& c, u32 off) const {
    c.CardW(off + 12);
    c.CardW(off + 16);
    c.CardRing(off + 24, N, w0, 256);
  }
  float Read() const { return LdF(line + 4 * ((w - d) & M)); }
  void Write(float v) {
    StF(line + 4 * w, v);
    w = (w + 1) & M;
  }
};
struct LineAllpassC {
  static constexpr u32 M = 2047;
  u8* line;
  u32 d, w, w0;
  float a, b, cc, y;
  void Load(u8* o) {
    d = Ld32(o + 0);
    b = LdF(o + 4);
    a = LdF(o + 8);
    cc = LdF(o + 12);
    y = LdF(o + 16);
    w = w0 = Ld32(o + 20);
    line = o + 28;
  }
  void Store(u8* o) const {
    StF(o + 16, y);
    St32(o + 20, w);
  }
  void Cards(const Call& c, u32 off) const {
    c.CardW(off + 16);
    c.CardW(off + 20);
    c.CardRing(off + 28, 2048, w0, 256);
  }
  float Read() const { return LdF(line + 4 * ((w - d) & M)); }
  void Write(float v) {
    StF(line + 4 * w, v);
    w = (w + 1) & M;
  }
};
struct LineTwoTap {
  static constexpr u32 M = 4095;
  u8* line;
  u32 d0, d1, w, w0;
  float c0, c1, y0, y1;
  void Load(u8* o) {
    d0 = Ld32(o + 0);
    c0 = LdF(o + 4);
    y0 = LdF(o + 8);
    d1 = Ld32(o + 12);
    c1 = LdF(o + 16);
    y1 = LdF(o + 20);
    w = w0 = Ld32(o + 24);
    line = o + 32;
  }
  void Store(u8* o) const {
    StF(o + 8, y0);
    StF(o + 20, y1);
    St32(o + 24, w);
  }
  void Cards(const Call& c, u32 off) const {
    c.CardW(off + 8);
    c.CardW(off + 20);
    c.CardW(off + 24);
    c.CardRing(off + 32, 4096, w0, 256);
  }
  float Read0() const { return LdF(line + 4 * ((w - d0) & M)); }
  float Read1() const { return LdF(line + 4 * ((w - d1) & M)); }
  void Write(float v) {
    StF(line + 4 * w, v);
    w = (w + 1) & M;
  }
};
struct History {
  float h0, h1;
  bool second;
  void Load(const u8* p, u32 index) {
    h0 = LdF(p);
    h1 = LdF(p + 4);
    second = (index & 1) != 0;
  }
  void Store(u8* p) const {
    StF(p, h0);
    StF(p + 4, h1);
  }
  float Tap() const { return second ? h1 : h0; }
  void Push(float x) {
    h1 = h0;
    h0 = x;
  }
};
struct SecA {
  float c, y;
  History h;
  void Load(u8* o) {
    c = LdF(o + 4);
    y = LdF(o + 8);
    h.Load(o + 16, Ld32(o + 0));
  }
  void Store(u8* o) const {
    StF(o + 8, y);
    h.Store(o + 16);
  }
  void Cards(const Call& cl, u32 off) const {
    cl.CardW(off + 8);
    cl.CardW(off + 16);
    cl.CardW(off + 20);
  }
};
struct SecB {
  float c1, c2, c3, y;
  History h;
  void Load(u8* o) {
    c1 = LdF(o + 4);
    c2 = LdF(o + 8);
    c3 = LdF(o + 12);
    y = LdF(o + 16);
    h.Load(o + 24, Ld32(o + 0));
  }
  void Store(u8* o) const {
    StF(o + 16, y);
    h.Store(o + 24);
  }
  void Cards(const Call& cl, u32 off) const {
    cl.CardW(off + 16);
    cl.CardW(off + 24);
    cl.CardW(off + 28);
  }
};
struct SecC {
  float y, c, c0;
  History h;
  void Load(u8* o) {
    y = LdF(o + 4);
    c = LdF(o + 8);
    c0 = LdF(o + 12);
    h.Load(o + 20, Ld32(o + 0));
  }
  void Store(u8* o) const {
    StF(o + 4, y);
    h.Store(o + 20);
  }
  void Cards(const Call& cl, u32 off) const {
    cl.CardW(off + 4);
    cl.CardW(off + 20);
    cl.CardW(off + 24);
  }
};

struct LateState {
  LineAllpass<512> ap1, ap2, ap8, ap9;
  LineAllpass<2048> ap15, ap17, ap21, ap23;
  LineAllpass<1024> ap18, ap25;
  LineAllpassC apc16, apc22;
  LineTwoTap tt6, tt13, tt19, tt26;
  SecA s3, s7, s10, s14;
  SecB s4, s11;
  SecC s5, s12, s20, s27;
  float y17_last, y22_last, y23_last, y25_last, y26a_last;

#define PGR4RV_LATE(X)                                                                                                \
  X(ap1, 167544) X(ap2, 169616) X(s3, 171688) X(s4, 171712) X(s5, 171744) X(tt6, 171772) X(s7, 188188)                \
  X(ap8, 188212) X(ap9, 190284) X(s10, 192356) X(s11, 192380) X(s12, 192412) X(tt13, 192440) X(s14, 208856)          \
  X(ap15, 208880) X(apc16, 217096) X(ap17, 225316) X(ap18, 233532) X(tt19, 237652) X(s20, 254068) X(ap21, 254096)    \
  X(apc22, 262312) X(ap23, 270532) X(ap25, 278748) X(tt26, 282868) X(s27, 299284)
  void Load(u8* r) {
#define PGR4RV_LOAD(m, off) m.Load(r + off);
    PGR4RV_LATE(PGR4RV_LOAD)
#undef PGR4RV_LOAD
  }
  void Store(u8* r) const {
#define PGR4RV_STORE(m, off) m.Store(r + off);
    PGR4RV_LATE(PGR4RV_STORE)
#undef PGR4RV_STORE
  }
  void Cards(const Call& c) const {
#define PGR4RV_CARDS(m, off) m.Cards(c, off);
    PGR4RV_LATE(PGR4RV_CARDS)
#undef PGR4RV_CARDS
  }
};

struct LateIo {
  float* al5;
  float* al6p;
  float* ar5;
  float* ar6p;
  const float* l3;
  const float* r3;
  const float* lmix;
  const float* rmix;
};

inline void LatePerSample(LateState& state, const LateIo& io, float tap_in, float late_out) {
  LateState st = state;
  auto& [ap1, ap2, ap8, ap9, ap15, ap17, ap21, ap23, ap18, ap25, apc16, apc22, tt6, tt13, tt19, tt26, s3, s7, s10, s14,
         s4, s11, s5, s12, s20, s27, y17_last, y22_last, y23_last, y25_last, y26a_last] = st;
  for (u32 j = 0; j < 256; ++j) {
    if (j == 255) {
      y17_last = ap17.y;
      y22_last = apc22.y;
      y23_last = ap23.y;
      y25_last = ap25.y;
      y26a_last = tt26.y0;
    }
    const float in_al5 = io.al5[j], in_ar5 = io.ar5[j], in_al6 = io.al6p[j], in_ar6 = io.ar6p[j];
    const float l3 = io.l3[j], r3 = io.r3[j];

    const float t1 = ap1.Read();
    const float v1 = (Fm(t1, ap1.a, in_al5) + s27.y) + s20.y;
    ap1.Write(v1);
    const float n1 = Fm(v1, ap1.b, t1);

    const float t2 = ap2.Read();
    const float v2 = Fm(t2, ap2.a, ap1.y);
    ap2.Write(v2);
    const float n2 = Fm(ap2.b, v2, t2);

    const float x3 = l3 + ap2.y;
    const float n3 = Fm(s3.h.Tap(), s3.c, x3);

    const float h4 = s4.h.Tap();
    const float v4 = Fm(h4, s4.c2, s3.y);
    const float n4 = Fm(s4.c1, v4, h4 * s4.c3);

    const float v5 = Fm(s5.h.Tap(), s5.c0, s4.y);
    const float n5 = v5 * s5.c;

    const float n6a = tt6.Read0() * tt6.c0;
    const float n6b = tt6.c1 * tt6.Read1();
    tt6.Write(s5.y * tap_in);

    const float n7 = s7.h.Tap() * s7.c;

    const float t8 = ap8.Read();
    const float v8 = Fm(t8, ap8.a, s27.y - s20.y) + in_ar5;
    ap8.Write(v8);
    const float n8 = Fm(ap8.b, v8, t8);

    const float t9 = ap9.Read();
    const float v9 = Fm(t9, ap9.a, ap8.y);
    ap9.Write(v9);
    const float n9 = Fm(ap9.b, v9, t9);

    const float x10 = r3 + ap9.y;
    const float n10 = Fm(s10.h.Tap(), s10.c, x10);

    const float h11 = s11.h.Tap();
    const float v11 = Fm(h11, s11.c2, s10.y);
    const float n11 = Fm(s11.c3, h11, s11.c1 * v11);

    const float v12 = Fm(s12.h.Tap(), s12.c0, s11.y);
    const float n12 = s12.c * v12;

    const float r13b = tt13.Read1();
    const float r13a = tt13.Read0();
    const float n13b = r13b * tt13.c1;
    const float n13a = r13a * tt13.c0;
    tt13.Write(s12.y * tap_in);

    const float n14 = s14.h.Tap() * s14.c;

    const float t15 = ap15.Read();
    const float v15 = (Fm(ap15.a, t15, in_ar6) + s14.y) + s7.y;
    ap15.Write(v15);
    const float n15 = Fm(ap15.b, v15, t15);

    const float x16 = in_al6 + ap15.y;
    const float t16 = apc16.Read();
    apc16.Write(Fm(apc16.a, t16, x16));
    const float n16 = Fm(x16, apc16.b, t16 * apc16.cc);

    const float t17 = ap17.Read();
    const float v17 = Fm(t17, ap17.a, apc16.y);
    ap17.Write(v17);
    const float n17 = Fm(v17, ap17.b, t17);

    const float t18 = ap18.Read();
    const float v18 = Fm(ap18.a, t18, in_al6) + ap17.y;
    ap18.Write(v18);
    const float n18 = Fm(v18, ap18.b, t18);

    const float n19b = tt19.Read1() * tt19.c1;
    const float n19a = tt19.Read0() * tt19.c0;
    tt19.Write(l3 + ap18.y);

    const float n20 = Fm(s20.h.Tap(), s20.c0, tt19.y0 * s20.c);

    const float t21 = ap21.Read();
    const float v21 = Fm(t21, ap21.a, s14.y - s7.y) + in_al6;
    ap21.Write(v21);
    const float n21 = Fm(v21, ap21.b, t21);

    const float x22 = in_ar6 + ap21.y;
    const float t22 = apc22.Read();
    apc22.Write(Fm(t22, apc22.a, x22));
    const float n22 = Fm(x22, apc22.b, apc22.cc * t22);

    const float t23 = ap23.Read();
    const float v23 = Fm(t23, ap23.a, apc22.y);
    ap23.Write(v23);
    const float n23 = Fm(ap23.b, v23, t23);

    io.ar5[j] = ((io.rmix[j] + tt19.y1) + tt13.y1) * late_out;
    io.ar6p[j] = tt13.y1;
    io.al6p[j] = tt6.y1;
    io.al5[j] = ((io.lmix[j] + tt26.y1) + tt6.y1) * late_out;

    const float t25 = ap25.Read();
    const float v25 = Fm(t25, ap25.a, in_ar6) + ap23.y;
    ap25.Write(v25);
    const float n25 = Fm(ap25.b, v25, t25);

    const float r26b = tt26.Read1();
    const float r26a = tt26.Read0();
    const float n26a = r26a * tt26.c0;
    const float n26b = tt26.c1 * r26b;
    tt26.Write(r3 + ap25.y);

    const float n27 = Fm(s27.h.Tap(), s27.c0, s27.c * tt26.y0);

    s3.h.Push(x3);
    s4.h.Push(v4);
    s5.h.Push(v5);
    s7.h.Push(tt6.y0);
    s10.h.Push(x10);
    s11.h.Push(v11);
    s12.h.Push(v12);
    s14.h.Push(tt13.y0);
    s20.h.Push(tt19.y0);
    s27.h.Push(tt26.y0);
    ap1.y = n1;
    ap2.y = n2;
    s3.y = n3;
    s4.y = n4;
    s5.y = n5;
    tt6.y0 = n6a;
    tt6.y1 = n6b;
    s7.y = n7;
    ap8.y = n8;
    ap9.y = n9;
    s10.y = n10;
    s11.y = n11;
    s12.y = n12;
    tt13.y0 = n13a;
    tt13.y1 = n13b;
    s14.y = n14;
    ap15.y = n15;
    apc16.y = n16;
    ap17.y = n17;
    ap18.y = n18;
    tt19.y0 = n19a;
    tt19.y1 = n19b;
    s20.y = n20;
    ap21.y = n21;
    apc22.y = n22;
    ap23.y = n23;
    ap25.y = n25;
    tt26.y0 = n26a;
    tt26.y1 = n26b;
    s27.y = n27;
  }
  state = st;
}

inline bool LateBlockOk(const LateState& st) {
  const auto ok = [](u32 d) {
    d &= LineTwoTap::M;
    return d == 0 || d >= 256;
  };
  for (const LineTwoTap* t : {&st.tt6, &st.tt13, &st.tt19, &st.tt26})
    if (!ok(t->d0) || !ok(t->d1)) return false;
  return true;
}
inline void TapBlock(LineTwoTap& t, float* y0, float* y1) {
  constexpr u32 M = LineTwoTap::M;
  u8* const line = t.line;
  const u32 r0 = t.w - t.d0, r1 = t.w - t.d1;
  const F4 c0 = Splat(t.c0), c1 = Splat(t.c1);
  y0[0] = t.y0;
  y1[0] = t.y1;
  for (u32 j = 0; j < 256; j += 4) {
    Put(y0 + j + 1, LineLd4<M>(line, r0 + j) * c0);
    Put(y1 + j + 1, c1 * LineLd4<M>(line, r1 + j));
  }
  t.y0 = y0[256];
  t.y1 = y1[256];
}
template <class F>
inline void TapWriteBlock(LineTwoTap& t, F value) {
  constexpr u32 M = LineTwoTap::M;
  u8* const line = t.line;
  const u32 w = t.w;
  for (u32 j = 0; j < 256; j += 4) LineSt4<M>(line, w + j, value.template operator()<F4>(j));
  t.w = (w + 256) & M;
}
template <class Line, class In, class Out>
inline void AllpassBlock(Line& l, float* y, In in, Out out) {
  constexpr u32 M = Line::M;
  u8* const line = l.line;
  const u32 d = l.d;
  const float a = l.a, b = l.b;
  u32 w = l.w;
  y[0] = l.y;
  if (GroupSafe<M>(d)) {
    const F4 a4 = Splat(a), b4 = Splat(b);
    for (u32 j = 0; j < 256; j += 4) {
      const F4 t = LineLd4<M>(line, w + j - d);
      const F4 v = in(j, t, a4);
      LineSt4<M>(line, w + j, v);
      Put(y + j + 1, out(v, t, b4));
    }
    w = (w + 256) & M;
  } else {
    for (u32 j = 0; j < 256; ++j) {
      const float t = LdF(line + 4 * ((w - d) & M));
      const float v = in(j, t, a);
      StF(line + 4 * w, v);
      w = (w + 1) & M;
      y[j + 1] = out(v, t, b);
    }
  }
  l.w = w;
  l.y = y[256];
}
template <class In, class Mix, class Out>
inline void AllpassCBlock(LineAllpassC& l, float* y, In in, Mix mix, Out out) {
  constexpr u32 M = LineAllpassC::M;
  u8* const line = l.line;
  const u32 d = l.d;
  const float a = l.a, b = l.b, cc = l.cc;
  u32 w = l.w;
  y[0] = l.y;
  if (GroupSafe<M>(d)) {
    const F4 a4 = Splat(a), b4 = Splat(b), c4 = Splat(cc);
    for (u32 j = 0; j < 256; j += 4) {
      const F4 x = in.template operator()<F4>(j);
      const F4 t = LineLd4<M>(line, w + j - d);
      LineSt4<M>(line, w + j, mix(t, a4, x));
      Put(y + j + 1, out(x, t, b4, c4));
    }
    w = (w + 256) & M;
  } else {
    for (u32 j = 0; j < 256; ++j) {
      const float x = in.template operator()<float>(j);
      const float t = LdF(line + 4 * ((w - d) & M));
      StF(line + 4 * w, mix(t, a, x));
      w = (w + 1) & M;
      y[j + 1] = out(x, t, b, cc);
    }
  }
  l.w = w;
  l.y = y[256];
}
template <class Sec, class Out>
inline void HistFirBlock(Sec& sec, const float* x, float* y, Out out) {
  alignas(16) float hx[260];
  hx[0] = sec.h.h1;
  hx[1] = sec.h.h0;
  std::memcpy(hx + 2, x, 256 * sizeof(float));
  const float* const tap = sec.h.second ? hx : hx + 1;
  y[0] = sec.y;
  for (u32 j = 0; j < 256; j += 4) Put(y + j + 1, out(At<F4>(tap + j), At<F4>(x + j)));
  sec.h.h0 = x[255];
  sec.h.h1 = x[254];
  sec.y = y[256];
}

enum LateRow {
  kY1, kY2, kY3, kY4, kY5, kY6a, kY6b, kY7, kY8, kY9, kY10, kY11, kY12, kY13a, kY13b,
  kY14, kY15, kY16, kY17, kY18, kY19a, kY19b, kY20, kY21, kY22, kY23, kY25, kY26a, kY26b, kY27,
  kX3, kX10,
  kLateRows
};

inline void LateBlock(LateState& st, const LateIo& io, float tap_in, float late_out, float (*Y)[260]) {
  float* const al5 = io.al5;
  float* const ar5 = io.ar5;
  float* const al6p = io.al6p;
  float* const ar6p = io.ar6p;
  const float* const l3 = io.l3;
  const float* const r3 = io.r3;

  TapBlock(st.tt6, Y[kY6a], Y[kY6b]);
  TapBlock(st.tt13, Y[kY13a], Y[kY13b]);
  TapBlock(st.tt19, Y[kY19a], Y[kY19b]);
  TapBlock(st.tt26, Y[kY26a], Y[kY26b]);
  {
    const F4 c7 = Splat(st.s7.c), c14 = Splat(st.s14.c);
    HistFirBlock(st.s7, Y[kY6a], Y[kY7], [c7](F4 h, F4) { return h * c7; });
    HistFirBlock(st.s14, Y[kY13a], Y[kY14], [c14](F4 h, F4) { return h * c14; });
    const F4 c20 = Splat(st.s20.c), c20b = Splat(st.s20.c0);
    HistFirBlock(st.s20, Y[kY19a], Y[kY20], [=](F4 h, F4 x) { return Fm(h, c20b, x * c20); });
    const F4 c27 = Splat(st.s27.c), c27b = Splat(st.s27.c0);
    HistFirBlock(st.s27, Y[kY26a], Y[kY27], [=](F4 h, F4 x) { return Fm(h, c27b, c27 * x); });
  }
  {
    const float* y27 = Y[kY27];
    const float* y20 = Y[kY20];
    AllpassBlock(
        st.ap1, Y[kY1],
        [=](u32 j, auto t, auto a) {
          using T = decltype(t);
          return (Fm(t, a, At<T>(al5 + j)) + At<T>(y27 + j)) + At<T>(y20 + j);
        },
        [](auto v, auto t, auto b) { return Fm(v, b, t); });
    AllpassBlock(
        st.ap8, Y[kY8],
        [=](u32 j, auto t, auto a) {
          using T = decltype(t);
          return Fm(t, a, At<T>(y27 + j) - At<T>(y20 + j)) + At<T>(ar5 + j);
        },
        [](auto v, auto t, auto b) { return Fm(b, v, t); });
  }
  {
    const float* y1 = Y[kY1];
    const float* y8 = Y[kY8];
    AllpassBlock(
        st.ap2, Y[kY2], [=](u32 j, auto t, auto a) { return Fm(t, a, At<decltype(t)>(y1 + j)); },
        [](auto v, auto t, auto b) { return Fm(b, v, t); });
    AllpassBlock(
        st.ap9, Y[kY9], [=](u32 j, auto t, auto a) { return Fm(t, a, At<decltype(t)>(y8 + j)); },
        [](auto v, auto t, auto b) { return Fm(b, v, t); });
  }
  {
    const float* y2 = Y[kY2];
    const float* y9 = Y[kY9];
    float* x3 = Y[kX3];
    float* x10 = Y[kX10];
    for (u32 j = 0; j < 256; j += 4) {
      Put(x3 + j, At<F4>(l3 + j) + At<F4>(y2 + j));
      Put(x10 + j, At<F4>(r3 + j) + At<F4>(y9 + j));
    }
    const F4 c3 = Splat(st.s3.c), c10 = Splat(st.s10.c);
    HistFirBlock(st.s3, x3, Y[kY3], [c3](F4 h, F4 x) { return Fm(h, c3, x); });
    HistFirBlock(st.s10, x10, Y[kY10], [c10](F4 h, F4 x) { return Fm(h, c10, x); });
  }
  {
    const float* y3 = Y[kY3];
    const float* y10 = Y[kY10];
    float* y4 = Y[kY4];
    float* y11 = Y[kY11];
    float* y5 = Y[kY5];
    float* y12 = Y[kY12];
    SecB p = st.s4, q = st.s11;
    SecC u = st.s5, v = st.s12;
    y4[0] = p.y;
    y11[0] = q.y;
    y5[0] = u.y;
    y12[0] = v.y;
    for (u32 j = 0; j < 256; ++j) {
      const float hp = p.h.Tap();
      const float vp = Fm(hp, p.c2, y3[j]);
      y4[j + 1] = Fm(p.c1, vp, hp * p.c3);
      const float hq = q.h.Tap();
      const float vq = Fm(hq, q.c2, y10[j]);
      y11[j + 1] = Fm(q.c3, hq, q.c1 * vq);
      const float vu = Fm(u.h.Tap(), u.c0, y4[j]);
      y5[j + 1] = vu * u.c;
      const float vv = Fm(v.h.Tap(), v.c0, y11[j]);
      y12[j + 1] = v.c * vv;
      p.h.Push(vp);
      q.h.Push(vq);
      u.h.Push(vu);
      v.h.Push(vv);
    }
    p.y = y4[256];
    q.y = y11[256];
    u.y = y5[256];
    v.y = y12[256];
    st.s4 = p;
    st.s11 = q;
    st.s5 = u;
    st.s12 = v;
  }
  {
    const float* y5 = Y[kY5];
    const float* y12 = Y[kY12];
    const F4 g = Splat(tap_in);
    TapWriteBlock(st.tt6, [=]<class T>(u32 j) { return At<T>(y5 + j) * g; });
    TapWriteBlock(st.tt13, [=]<class T>(u32 j) { return At<T>(y12 + j) * g; });
  }
  {
    const float* y14 = Y[kY14];
    const float* y7 = Y[kY7];
    AllpassBlock(
        st.ap15, Y[kY15],
        [=](u32 j, auto t, auto a) {
          using T = decltype(t);
          return (Fm(a, t, At<T>(ar6p + j)) + At<T>(y14 + j)) + At<T>(y7 + j);
        },
        [](auto v, auto t, auto b) { return Fm(b, v, t); });
    AllpassBlock(
        st.ap21, Y[kY21],
        [=](u32 j, auto t, auto a) {
          using T = decltype(t);
          return Fm(t, a, At<T>(y14 + j) - At<T>(y7 + j)) + At<T>(al6p + j);
        },
        [](auto v, auto t, auto b) { return Fm(v, b, t); });
  }
  {
    const float* y15 = Y[kY15];
    const float* y21 = Y[kY21];
    AllpassCBlock(
        st.apc16, Y[kY16], [=]<class T>(u32 j) { return At<T>(al6p + j) + At<T>(y15 + j); },
        [](auto t, auto a, auto x) { return Fm(a, t, x); },
        [](auto x, auto t, auto b, auto c) { return Fm(x, b, t * c); });
    AllpassCBlock(
        st.apc22, Y[kY22], [=]<class T>(u32 j) { return At<T>(ar6p + j) + At<T>(y21 + j); },
        [](auto t, auto a, auto x) { return Fm(t, a, x); },
        [](auto x, auto t, auto b, auto c) { return Fm(x, b, c * t); });
  }
  {
    const float* y16 = Y[kY16];
    const float* y22 = Y[kY22];
    AllpassBlock(
        st.ap17, Y[kY17], [=](u32 j, auto t, auto a) { return Fm(t, a, At<decltype(t)>(y16 + j)); },
        [](auto v, auto t, auto b) { return Fm(v, b, t); });
    AllpassBlock(
        st.ap23, Y[kY23], [=](u32 j, auto t, auto a) { return Fm(t, a, At<decltype(t)>(y22 + j)); },
        [](auto v, auto t, auto b) { return Fm(b, v, t); });
  }
  {
    const float* y17 = Y[kY17];
    const float* y23 = Y[kY23];
    AllpassBlock(
        st.ap18, Y[kY18],
        [=](u32 j, auto t, auto a) {
          using T = decltype(t);
          return Fm(a, t, At<T>(al6p + j)) + At<T>(y17 + j);
        },
        [](auto v, auto t, auto b) { return Fm(v, b, t); });
    AllpassBlock(
        st.ap25, Y[kY25],
        [=](u32 j, auto t, auto a) {
          using T = decltype(t);
          return Fm(t, a, At<T>(ar6p + j)) + At<T>(y23 + j);
        },
        [](auto v, auto t, auto b) { return Fm(b, v, t); });
  }
  {
    const float* y18 = Y[kY18];
    const float* y25 = Y[kY25];
    TapWriteBlock(st.tt19, [=]<class T>(u32 j) { return At<T>(l3 + j) + At<T>(y18 + j); });
    TapWriteBlock(st.tt26, [=]<class T>(u32 j) { return At<T>(r3 + j) + At<T>(y25 + j); });
  }
  st.y17_last = Y[kY17][255];
  st.y22_last = Y[kY22][255];
  st.y23_last = Y[kY23][255];
  st.y25_last = Y[kY25][255];
  st.y26a_last = Y[kY26a][255];
  {
    const float* y6b = Y[kY6b];
    const float* y13b = Y[kY13b];
    const float* y19b = Y[kY19b];
    const float* y26b = Y[kY26b];
    const F4 g = Splat(late_out);
    for (u32 j = 0; j < 256; j += 4) {
      Put(ar5 + j, ((At<F4>(io.rmix + j) + At<F4>(y19b + j)) + At<F4>(y13b + j)) * g);
      Put(ar6p + j, At<F4>(y13b + j));
      Put(al6p + j, At<F4>(y6b + j));
      Put(al5 + j, ((At<F4>(io.lmix + j) + At<F4>(y26b + j)) + At<F4>(y6b + j)) * g);
    }
  }
}

inline bool IndexOk(const u8* r, u32 off, u32 len, u32 frame) { return Ld32(r + off) + frame <= len; }

inline bool StateOk(const u8* r) {
  for (u32 vd : {104u, 65672u}) {
    const u32 w = Ld32(r + vd + 24);
    if (!(w <= 16124 || w == 16128)) return false;
  }
  for (u32 o : {131312u, 149432u})
    if (!IndexOk(r, o + 36, 512, 256)) return false;
  for (u32 o : {133404u, 151524u, 142176u, 160296u})
    if (Ld32(r + o + 16) != 0) return false;
  for (u32 o : {133940u, 152060u})
    if (!IndexOk(r, o + 36, 2048, 256)) return false;
  for (u32 o : {143224u, 161344u, 299312u, 301384u, 303456u, 305528u})
    if (!IndexOk(r, o + 16, 512, 256)) return false;
  for (u32 o : {145296u, 163416u})
    if (!IndexOk(r, o + 24, 1024, 256)) return false;
  for (u32 o : {307600u, 308656u})
    if (Ld32(r + o + 24) != 0) return false;
  for (u32 o : {167544u, 169616u, 188212u, 190284u})
    if (!IndexOk(r, o + 16, 512, 1)) return false;
  for (u32 o : {208880u, 225316u, 254096u, 270532u})
    if (!IndexOk(r, o + 16, 2048, 1)) return false;
  for (u32 o : {217096u, 262312u})
    if (!IndexOk(r, o + 20, 2048, 1)) return false;
  for (u32 o : {233532u, 278748u})
    if (!IndexOk(r, o + 16, 1024, 1)) return false;
  for (u32 o : {171772u, 192440u, 237652u, 282868u})
    if (!IndexOk(r, o + 24, 4096, 1)) return false;
  return true;
}

inline bool ParamsOk(const u8* r) {
  static constexpr u32 kWords[] = {
      92, 96, 104 + 4, 65672 + 4, 131240 + 16, 131240 + 20, 131240 + 24, 131240 + 28, 131272 + 16, 131272 + 20,
      131272 + 24, 131272 + 28, 131304, 131308, 149424, 149428, 131312 + 4, 131312 + 16, 131312 + 28, 149432 + 4,
      149432 + 16, 149432 + 28, 133940 + 4, 133940 + 16, 133940 + 28, 152060 + 4, 152060 + 16, 152060 + 28,
      133404 + 4, 133404 + 8, 151524 + 4, 151524 + 8, 142176 + 4, 142176 + 8, 160296 + 4, 160296 + 8, 143224 + 4,
      143224 + 8, 161344 + 4, 161344 + 8, 299312 + 4, 299312 + 8, 301384 + 4, 301384 + 8, 303456 + 4, 303456 + 8,
      305528 + 4, 305528 + 8, 145296 + 4, 145296 + 16, 163416 + 4, 163416 + 16, 307600 + 4, 308656 + 4,
      167544 + 4, 167544 + 8, 169616 + 4, 169616 + 8, 188212 + 4, 188212 + 8, 190284 + 4, 190284 + 8, 208880 + 4,
      208880 + 8, 225316 + 4, 225316 + 8, 254096 + 4, 254096 + 8, 270532 + 4, 270532 + 8, 233532 + 4, 233532 + 8,
      278748 + 4, 278748 + 8, 217096 + 4, 217096 + 8, 217096 + 12, 262312 + 4, 262312 + 8, 262312 + 12,
      171772 + 4, 171772 + 16, 192440 + 4, 192440 + 16, 237652 + 4, 237652 + 16, 282868 + 4, 282868 + 16,
      171688 + 4, 188188 + 4, 192356 + 4, 208856 + 4, 171712 + 4, 171712 + 8, 171712 + 12, 192380 + 4, 192380 + 8,
      192380 + 12, 171744 + 8, 171744 + 12, 192412 + 8, 192412 + 12, 254068 + 8, 254068 + 12, 299284 + 8,
      299284 + 12};
  for (u32 o : kWords)
    if (pgr4a::NaN(Ld32(r + o))) return false;
  return true;
}

inline std::atomic<u32> g_tainted[8];
inline bool Tainted(u32 room) {
  for (auto& t : g_tainted)
    if (t.load(std::memory_order_relaxed) == room) return true;
  return false;
}
inline void Taint(u32 room) {
  for (auto& t : g_tainted) {
    u32 z = 0;
    if (t.load(std::memory_order_relaxed) == room) return;
    if (t.compare_exchange_strong(z, room, std::memory_order_relaxed)) return;
  }
  g_tainted[0].store(room, std::memory_order_relaxed);
}

struct Scratch {
  alignas(64) float img[kImgBytes / 4];
  alignas(16) float in_l[264];
  alignas(16) float in_r[264];
  alignas(16) float Y[kLateRows][260];
};
inline Scratch& ThreadScratch() {
  thread_local Scratch* s = nullptr;
  if (!s) s = new Scratch;
  return *s;
}

inline void CrossMix(const Call& c, float* lmix, float* rmix, const float* r_tt1, const float* l_t1,
                     const float* l_tt2, const float* l_tt1, const float* r_t1, const float* r_tt2) {
  const u8* const r = c.r;
  const float g = LdF(r + 96);
  const float g_l0 = LdF(r + 131304), g_t1 = LdF(r + 131308);
  const float g_r0 = LdF(r + 149424), g_r1 = LdF(r + 149428);
  const F4 gv = Splat(g), l0v = Splat(g_l0), t1v = Splat(g_t1), r0v = Splat(g_r0), r1v = Splat(g_r1);
  for (u32 j = 0; j < 256; j += 4) {
    F4 l = (Fm(At<F4>(r_tt1 + j), r0v, At<F4>(l_t1 + j) * t1v) + At<F4>(l_tt2 + j)) * gv;
    if ((j & 7) == 0) l[1] = Fm(g_t1, l_t1[j + 1], Fm(r_tt1[j + 1], g_r0, l_tt2[j + 1])) * g;
    const F4 rr = (Fm(At<F4>(l_tt1 + j), l0v, At<F4>(r_t1 + j) * r1v) + At<F4>(r_tt2 + j)) * gv;
    Put(lmix + j, l);
    Put(rmix + j, rr);
  }
}

}

namespace n_8290FFA8 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  using namespace pgr4rv;
  if (!katamari::KOn(kP4Reverb)) [[unlikely]] return false;
  const u32 room = ctx.r3.u32, vin = ctx.r4.u32, vout = ctx.r5.u32, sp = ctx.r1.u32;
  const u32 F = sp - kFrame, lo = F - kImgLo;
  if (!detail::Straight(room, kRoom) || !detail::Straight(vin, 8) || !detail::Straight(vout, 20) ||
      !detail::Straight(lo, kImgBytes) || pgr4::Overlap(room, kRoom, lo, kImgBytes)) [[unlikely]]
    return false;
  if (pgr4::Overlap(lo, kImgBytes, 0x7EFFF000u, 0x01001000u) || uint64_t(lo) + kImgBytes > 0x9FFFF000ull) [[unlikely]]
    return false;
  if (Tainted(room)) [[unlikely]] return false;
  u8* const r = ::banjo::hot::Raw(base, room);
  const int32_t mode = int32_t(Ld32(r + 100));
  const u32 in0 = pgr4::GetW(base, vin), in1 = pgr4::GetW(base, vin + 4);
  const u32 in_l = mode == 2 ? in1 : in0, in_r = mode == 1 ? in0 : in1;
  const u32 outs[4] = {pgr4::GetW(base, vout), pgr4::GetW(base, vout + 4), pgr4::GetW(base, vout + 12),
                       pgr4::GetW(base, vout + 16)};
  for (u32 in : {in_l, in_r}) {
    const u32 ilo = in & ~15u, ilen = (in - ilo) + kInputSpan;
    if (!detail::Straight(ilo, ilen) || pgr4::Overlap(ilo, ilen, room, kRoom) || pgr4::Overlap(ilo, ilen, lo, kImgBytes))
        [[unlikely]]
      return false;
    for (u32 o : outs)
      if (pgr4::Overlap(ilo, ilen, o & ~15u, 1024)) [[unlikely]] return false;
  }
  for (u32 o : outs)
    if (!detail::Straight(o & ~15u, 1024) || pgr4::Overlap(o & ~15u, 1024, room, kRoom) ||
        pgr4::Overlap(o & ~15u, 1024, lo, kImgBytes)) [[unlikely]]
      return false;
  if (!StateOk(r)) [[unlikely]] return false;
  {
    bool finite = ParamsOk(r);
    for (u32 in : {in_l, in_r}) {
      const u8* p = ::banjo::hot::Raw(base, in);
      u32 any = 0;
      for (u32 i = 0; i < kInputSpan / 4; ++i) any |= u32((Ld32(p + 4 * i) & 0x7F800000u) == 0x7F800000u);
      finite = finite && !any;
    }
    if (!finite) [[unlikely]] {
      Taint(room);
      return false;
    }
  }
  s.Hand(kP4Reverb, 256);
  if (!s.Note(room, kRoom) || !s.Note(lo, kImgBytes)) [[unlikely]] return true;
  for (u32 o : outs)
    if (!s.Note(o & ~15u, 1024)) [[unlikely]] return true;

  Scratch& sc = ThreadScratch();
  Call c{base, room, r, F, sc.img};
  {
    const u8* g = ::banjo::hot::Raw(base, lo);
    for (u32 i = 0; i < kImgBytes / 4; ++i) {
      const u32 v = Ld32(g + 4 * i);
      std::memcpy(sc.img + i, &v, 4);
    }
    for (u32 i = 0; i < kInputSpan / 4; ++i) {
      const u32 a = Ld32(::banjo::hot::Raw(base, in_l) + 4 * i), b = Ld32(::banjo::hot::Raw(base, in_r) + 4 * i);
      std::memcpy(sc.in_l + i, &a, 4);
      std::memcpy(sc.in_r + i, &b, 4);
    }
  }
  ctx.fpscr.disableFlushMode();
  PPCRegister temp{};
  Consts k;
  temp.u32 = REX_RO_U32(0x82258A24, 0x3F800000);
  k.one = temp.f32;
  temp.u32 = REX_RO_U32(0x82258A30, 0x3951B717);
  k.step = temp.f32;
  temp.u32 = REX_RO_U32(0x82258A0C, 0x00000000);
  k.idle = temp.f32;
  temp.u32 = REX_RO_U32(0x82002670, 0x461C4000);
  k.fade_scale = temp.f32;
  temp.u32 = REX_RO_U32(0x82245394, 0x3D51B717);
  k.copy_step = temp.f32;
  temp.u32 = REX_RO_U32(0x821B5D88, 0x40000000);
  k.late_out = temp.f32;
  const u32 tap_bits = REX_RO_CFG_U32(0x82000FA0, 0x41000000u, pgr4::GetW(base, 0x82000FA0u));
  k.tap_in = std::bit_cast<float>(tap_bits);

  float* const vdo = c.At(7648);
  float* const occ = c.At(9824);
  VarDelay<16384, true>(c, 104, sc.in_l, vdo, k, c.At(-128));
  Occlusion(c, 131240, vdo, occ, k);
  ThreeTap<512>(c, 131312, occ, c.At(4544), c.At(6608));
  AllpassInPlace<128>(c, 133404, c.At(4544));
  const u32 l_t1 = (F + 14207) & ~127u;
  ThreeTap<2048>(c, 133940, c.At(4544), c.At(int32_t(l_t1 - F)), c.At(13040));
  AllpassInPlace<256>(c, 142176, c.At(int32_t(l_t1 - F)));
  Allpass512Out(c, 143224, c.At(int32_t(l_t1 - F)), c.At(3504));
  const u32 al5 = (F + 16543) & ~127u, al6c = (F + 15375) & ~127u;
  TwoTap1024(c, 145296, c.At(3504), c.At(int32_t(al5 - F)), c.At(int32_t(al6c - F) + 8));
  VarDelay<16384, true>(c, 65672, sc.in_r, vdo, k, c.At(-128));
  Occlusion(c, 131272, vdo, occ, k);
  ThreeTap<512>(c, 149432, occ, c.At(2464), c.At(3504));
  AllpassInPlace<128>(c, 151524, c.At(2464));
  ThreeTap<2048>(c, 152060, c.At(2464), c.At(1424), c.At(12000));
  AllpassInPlace<256>(c, 160296, c.At(1424));
  Allpass512Out(c, 161344, c.At(1424), c.At(384));
  const u32 ar5 = (F + 9951) & ~127u, ar6c = (F + 7775) & ~127u;
  TwoTap1024(c, 163416, c.At(384), c.At(int32_t(ar5 - F)), c.At(int32_t(ar6c - F) + 8));

  CrossMix(c, c.At(5584), c.At(384), c.At(2464), c.At(int32_t(l_t1 - F)), c.At(6608), c.At(4544), c.At(1424),
           c.At(3504));

  LateState st;
  st.Load(r);
  const u32 w22 = st.apc22.w;
  const LateIo io{c.At(int32_t(al5 - F)), c.At(int32_t(al6c - F) + 8), c.At(int32_t(ar5 - F)), c.At(int32_t(ar6c - F) + 8),
                  c.At(13040), c.At(12000), c.At(5584), c.At(384)};
  const float f1 = *c.At(12000 + 1020);
  if (LateBlockOk(st))
    LateBlock(st, io, k.tap_in, k.late_out, sc.Y);
  else
    LatePerSample(st, io, k.tap_in, k.late_out);
  st.Store(r);
  st.Cards(c);

  AllpassInPlace<512>(c, 299312, c.At(int32_t(al5 - F)));
  AllpassInPlace<512>(c, 301384, c.At(int32_t(al5 - F)));
  AllpassInPlace<512>(c, 303456, c.At(int32_t(ar5 - F)));
  AllpassInPlace<512>(c, 305528, c.At(int32_t(ar5 - F)));
  VarDelay<256, false>(c, 307600, c.At(int32_t(al6c - F) + 8), c.At(int32_t(al6c - F)), k, c.At(-112));
  VarDelay<256, false>(c, 308656, c.At(int32_t(ar6c - F) + 8), c.At(int32_t(ar6c - F)), k, c.At(-112));

  {
    static constexpr struct {
      uint16_t at;
      uint32_t room_off;
    } kRoomPtrs[] = {{84, 278748},  {88, 270532},  {108, 254072}, {116, 192460}, {120, 299288}, {124, 171792},
                     {132, 169616}, {136, 254096}, {144, 167544}, {152, 262312}, {160, 237672}, {164, 282888},
                     {168, 171728}, {172, 190296}, {176, 169628}, {180, 188224}, {184, 171748}, {188, 188196},
                     {192, 167556}, {196, 171780}, {200, 171696}, {224, 233544}, {228, 192396}, {232, 192416},
                     {240, 208864}, {248, 217112}, {256, 192364}, {264, 254108}, {268, 282868}, {272, 270544},
                     {276, 299284}, {280, 282876}, {288, 188188}, {296, 190284}, {304, 208856}, {312, 217096},
                     {320, 233532}, {324, 188212}, {328, 192356}, {332, 192448}, {336, 208880}, {340, 225328},
                     {344, 225316}, {348, 262328}, {356, 171688}, {360, 254068}, {364, 208892}, {368, 278760},
                     {372, 237660}};
    for (const auto& e : kRoomPtrs) c.SetW(e.at, room + e.room_off);
    c.SetW(0, sp);
    c.SetW(int32_t(kFrame) + 20, room);
    c.SetW(148, in_l);
    c.SetW(140, in_r);
    c.SetW(316, outs[0]);
    c.SetW(308, outs[1]);
    c.SetW(300, outs[2]);
    c.SetW(292, outs[3]);
    c.SetW(220, al5);
    c.SetW(208, al6c + 8);
    c.SetW(212, ar5);
    c.SetW(216, ar6c + 8);
    c.SetW(92, al5 - ar5);
    c.SetW(96, al6c + 8 - ar5);
    c.SetW(128, ar6c + 8 - ar5);
    c.SetW(252, ar6c + 8 + 1020);
    c.SetW(204, tap_bits);
    c.SetW(80, 1024);
    c.SetW(100, 1024);
    c.SetW(104, 256);
    c.SetW(112, 1280);
    c.SetW(156, ((w22 + 255) & 2047) + 2);
    *c.At(352) = Q(st.y17_last);
    *c.At(236) = Q(st.y22_last);
    *c.At(260) = Q(st.y23_last);
    *c.At(244) = Q(st.y25_last);
    *c.At(284) = Q(st.y26a_last);
  }
  {
    u8* g = ::banjo::hot::Raw(base, lo);
    for (u32 i = 0; i < kImgBytes / 4; ++i) {
      u32 v;
      std::memcpy(&v, sc.img + i, 4);
      St32(g + 4 * i, v);
    }
  }

  ctx.fpscr.enableFlushMode();
  {
    simde__m128i t;
    const u32 wa = room + 92;
    simde__m128 v0, v12, v13;
    {
      simde__m128i w = REX_SHUFFLE_TABLE(simde_mm_load_si128((simde__m128i*)::banjo::hot::Raw(base, wa & ~0xFu)),
                                         &VectorMaskL[(wa & 0xF) * 16]);
      w = simde_mm_shuffle_epi32(w, 0xFF);
      v0 = simde_mm_castsi128_ps(w);
      t = REX_BSWAP128(simde_mm_load_si128((simde__m128i*)::banjo::hot::Raw(base, 0x82A7FEC0u)));
      v13 = simde_mm_sub_ps(simde_mm_castsi128_ps(t), v0);
      v12 = simde_mm_add_ps(v0, v0);
    }
    const u32 il = in_l & ~15u, ir = in_r & ~15u;
    const u32 o0 = outs[0] & ~15u, o1 = outs[1] & ~15u, o3 = outs[2] & ~15u, o4 = outs[3] & ~15u;
    auto ld = [&](u32 a) {
      return simde_mm_castsi128_ps(REX_BSWAP128(simde_mm_load_si128((simde__m128i*)::banjo::hot::Raw(base, a))));
    };
    auto st4 = [&](u32 a, simde__m128 v) {
      simde_mm_store_si128((simde__m128i*)::banjo::hot::Raw(base, a), REX_BSWAP128(simde_mm_castps_si128(v)));
    };
    simde__m128 v1{}, v2{}, v3{}, v4{};
    for (u32 i = 0; i < 32; ++i) {
      const u32 b = 32 * i;
      simde__m128 v10 = simde_mm_mul_ps(v0, ld(al5 + 16 + b));
      simde__m128 v9 = simde_mm_mul_ps(v0, ld(ar5 + b));
      simde__m128 v11 = simde_mm_mul_ps(v0, ld(al5 + b));
      simde__m128 v8 = simde_mm_mul_ps(v0, ld(ar5 + 16 + b));
      const simde__m128 v7in = ld(il + 16 + b), v6in = ld(ir + b), v5 = ld(il + b);
      v4 = ld(ir + 16 + b);
      v3 = simde_mm_mul_ps(v12, ld(al6c + b));
      v2 = simde_mm_mul_ps(v12, ld(al6c + 16 + b));
      v1 = ld(ar6c + b);
      const simde__m128 v31 = ld(ar6c + 16 + b);
      v10 = REX_VMADDFP(v13, v7in, v10);
      v9 = REX_VMADDFP(v13, v6in, v9);
      v11 = REX_VMADDFP(v13, v5, v11);
      v8 = REX_VMADDFP(v13, v4, v8);
      const simde__m128 v7 = simde_mm_mul_ps(v12, v1), v6 = simde_mm_mul_ps(v12, v31);
      st4(o3 + b, v3);
      st4(o3 + 16 + b, v2);
      st4(o0 + 16 + b, v10);
      st4(o1 + b, v9);
      st4(o0 + b, v11);
      st4(o1 + 16 + b, v8);
      st4(o4 + b, v7);
      st4(o4 + 16 + b, v6);
    }
    for (u32 o : {o3, o0, o1, o4}) pgr4a::CardV(base, o, 1024);
    simde_mm_store_ps(ctx.v1.f32, v1);
    simde_mm_store_ps(ctx.v2.f32, v2);
    simde_mm_store_ps(ctx.v3.f32, v3);
    simde_mm_store_ps(ctx.v4.f32, v4);
  }
  ctx.f1.f64 = double(f1);
  ctx.r3.u64 = uint64_t(al5) - uint64_t(in_l);
  ctx.r4.u64 = 0;
  return true;
}

}
