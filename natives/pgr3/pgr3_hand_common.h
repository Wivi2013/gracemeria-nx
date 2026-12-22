#if defined(__SWITCH__) && !defined(REX_SITE_CACHE_OFF)
#define PGR3_CALL_VIRTUAL(fn) REX_CALL_INDIRECT_FUNC_AT(0, 0, fn)
#else
#define PGR3_CALL_VIRTUAL(fn) REX_CALL_INDIRECT_FUNC(fn)
#endif

namespace pgr3 {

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
[[gnu::always_inline]] inline uint64_t LdD(uint8_t* base, uint32_t a) {
  uint64_t v;
  std::memcpy(&v, ::banjo::hot::Raw(base, a), 8);
  return __builtin_bswap64(v);
}
[[gnu::always_inline]] inline float Bits(uint32_t b) { return std::bit_cast<float>(b); }
[[gnu::always_inline]] inline uint32_t Word(float f) { return std::bit_cast<uint32_t>(f); }
[[gnu::always_inline]] inline double LdF(uint8_t* base, uint32_t a) { return double(Bits(LdW(base, a))); }
[[gnu::always_inline]] inline double LdFD(uint8_t* base, uint32_t a) {
  return std::bit_cast<double>(LdD(base, a));
}
[[gnu::always_inline]] inline void StW(uint8_t* base, uint32_t a, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(::banjo::hot::Raw(base, a), &v, 4);
  ::banjo::hot::Card(base, a, 4);
}
[[gnu::always_inline]] inline void StH(uint8_t* base, uint32_t a, uint32_t v) {
  const uint16_t h = __builtin_bswap16(uint16_t(v));
  std::memcpy(::banjo::hot::Raw(base, a), &h, 2);
  ::banjo::hot::Card(base, a, 2);
}
[[gnu::always_inline]] inline void StB(uint8_t* base, uint32_t a, uint32_t v) {
  *::banjo::hot::Raw(base, a) = uint8_t(v);
  ::banjo::hot::Card(base, a, 1);
}
[[gnu::always_inline]] inline void StD(uint8_t* base, uint32_t a, uint64_t v) {
  v = __builtin_bswap64(v);
  std::memcpy(::banjo::hot::Raw(base, a), &v, 8);
  ::banjo::hot::Card(base, a, 8);
}
[[gnu::always_inline]] inline void StF(uint8_t* base, uint32_t a, double v) {
  StW(base, a, Word(float(v)));
}
[[gnu::always_inline]] inline void Prefetch(uint8_t* base, uint32_t a) { __builtin_prefetch(::banjo::hot::Raw(base, a)); }

template <class S>
[[gnu::always_inline]] inline bool Runs() {
  return std::is_same_v<S, ::banjo::hot::Fast> && !::banjo::hot::GuardBusy();
}

#if defined(__aarch64__)
[[gnu::always_inline]] inline float32x4_t Ld4(const uint8_t* p) { return vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(p))); }
[[gnu::always_inline]] inline void St4(uint8_t* p, float32x4_t v) { vst1q_u8(p, vrev32q_u8(vreinterpretq_u8_f32(v))); }
#endif

}
