#if !defined(__aarch64__) && !defined(__FMA__)
#error "build with -mfma (simde's vfmaq_f32 is unfused without it)"
#endif
#define SIMDE_ARM_NEON_A32V7_ENABLE_NATIVE_ALIASES
#include <simde/arm/neon.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>

#pragma clang fp contract(off)

namespace {

float LoadF(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  v = __builtin_bswap32(v);
  float f;
  std::memcpy(&f, &v, 4);
  return f;
}
void StoreF(uint8_t* p, float f) {
  uint32_t v;
  std::memcpy(&v, &f, 4);
  v = __builtin_bswap32(v);
  std::memcpy(p, &v, 4);
}

template <bool kFused>
void NativeNeon(uint8_t* d, const uint8_t* p, const uint8_t* gain, const uint8_t* step) {
  auto load = [](const uint8_t* at) { return vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(at))); };
  auto store = [](uint8_t* at, float32x4_t v) { vst1q_u8(at, vrev32q_u8(vreinterpretq_u8_f32(v))); };
  const float32x4_t sv = load(step);
  const float32x4_t s2 = vaddq_f32(sv, sv);
  float32x4_t g0 = load(gain);
  float32x4_t g1 = vaddq_f32(g0, sv);
  float32x4_t g2 = vaddq_f32(g0, s2);
  float32x4_t g3 = vaddq_f32(g0, vaddq_f32(s2, sv));
  const float32x4_t s4 = vaddq_f32(s2, s2);
  auto madd = [](float32x4_t a, float32x4_t g, float32x4_t b) {
    if constexpr (kFused)
      return vfmaq_f32(b, a, g);
    else
      return vaddq_f32(vmulq_f32(a, g), b);
  };
  for (uint32_t block = 0; block < 16; ++block, d += 64, p += 64) {
    const float32x4_t a0 = load(p), a1 = load(p + 16), a2 = load(p + 32), a3 = load(p + 48);
    const float32x4_t b0 = load(d), b1 = load(d + 16), b2 = load(d + 32), b3 = load(d + 48);
    store(d, madd(a0, g0, b0));
    store(d + 16, madd(a1, g1, b1));
    store(d + 32, madd(a2, g2, b2));
    store(d + 48, madd(a3, g3, b3));
    g0 = vaddq_f32(g0, s4);
    g1 = vaddq_f32(g1, s4);
    g2 = vaddq_f32(g2, s4);
    g3 = vaddq_f32(g3, s4);
  }
}

void NativePc(uint8_t* d, const uint8_t* p, const uint8_t* gain, const uint8_t* step) {
  auto load = [](const uint8_t* at, float out[4]) {
    for (uint32_t k = 0; k < 4; ++k)
      out[k] = LoadF(at + 4 * k);
  };
  float sv[4], g[4][4], s4[4];
  load(step, sv);
  load(gain, g[0]);
  for (uint32_t k = 0; k < 4; ++k) {
    const float s2 = sv[k] + sv[k];
    g[1][k] = g[0][k] + sv[k];
    g[2][k] = g[0][k] + s2;
    g[3][k] = g[0][k] + (s2 + sv[k]);
    s4[k] = s2 + s2;
  }
  for (uint32_t block = 0; block < 16; ++block, d += 64, p += 64) {
    float a[4][4], b[4][4];
    for (uint32_t v = 0; v < 4; ++v) {
      load(p + 16 * v, a[v]);
      load(d + 16 * v, b[v]);
    }
    for (uint32_t v = 0; v < 4; ++v) {
      for (uint32_t k = 0; k < 4; ++k) {
        const float product = a[v][k] * g[v][k];
        StoreF(d + 16 * v + 4 * k, product + b[v][k]);
        g[v][k] = g[v][k] + s4[k];
      }
    }
  }
}

template <bool kFused>
void Reference(uint8_t* d, const uint8_t* p, const uint8_t* gain, const uint8_t* step) {
  for (uint32_t i = 0; i < 256; ++i) {
    const uint32_t block = i / 16, v = (i / 4) % 4, k = i % 4;
    const float s = LoadF(step + 4 * k), s2 = s + s, s4 = s2 + s2;
    const float g0 = LoadF(gain + 4 * k);
    float g = v == 0 ? g0 : v == 1 ? g0 + s : v == 2 ? g0 + s2 : g0 + (s2 + s);
    for (uint32_t b = 0; b < block; ++b)
      g = g + s4;
    const float a = LoadF(p + 4 * i), was = LoadF(d + 4 * i);
    float out;
    if constexpr (kFused) {
      out = std::fmaf(a, g, was);
    } else {
      const float product = a * g;
      out = product + was;
    }
    StoreF(d + 4 * i, out);
  }
}

void Fill(uint8_t* at, uint32_t count, std::mt19937& rng, float lo, float hi) {
  std::uniform_real_distribution<float> dist(lo, hi);
  for (uint32_t i = 0; i < count; ++i)
    StoreF(at + 4 * i, dist(rng));
}

uint32_t Differ(const uint8_t* a, const uint8_t* b) {
  uint32_t n = 0;
  for (uint32_t i = 0; i < 1024; i += 4)
    n += std::memcmp(a + i, b + i, 4) != 0;
  return n;
}

}

int main(int argc, char** argv) {
  const int rounds = argc > 1 ? std::atoi(argv[1]) : 20000;
  std::mt19937 rng(420);
  alignas(16) uint8_t src[1024], dst[1024], gain[16], step[16];
  alignas(16) uint8_t out_fused[1024], out_unfused[1024], out_pc[1024], ref_fused[1024], ref_unfused[1024];
  uint64_t lanes = 0, bad_fused = 0, bad_unfused = 0, bad_pc = 0, forms_differ = 0;
  for (int r = 0; r < rounds; ++r) {
    Fill(src, 256, rng, -1.0f, 1.0f);
    Fill(dst, 256, rng, -2.0f, 2.0f);
    Fill(gain, 4, rng, 0.0f, 1.5f);
    Fill(step, 4, rng, -0.01f, 0.01f);
    std::memcpy(out_fused, dst, 1024);
    std::memcpy(out_unfused, dst, 1024);
    std::memcpy(out_pc, dst, 1024);
    std::memcpy(ref_fused, dst, 1024);
    std::memcpy(ref_unfused, dst, 1024);
    NativeNeon<true>(out_fused, src, gain, step);
    NativeNeon<false>(out_unfused, src, gain, step);
    NativePc(out_pc, src, gain, step);
    Reference<true>(ref_fused, src, gain, step);
    Reference<false>(ref_unfused, src, gain, step);
    bad_fused += Differ(out_fused, ref_fused);
    bad_unfused += Differ(out_unfused, ref_unfused);
    bad_pc += Differ(out_pc, ref_unfused);
    forms_differ += Differ(ref_fused, ref_unfused);
    lanes += 256;
  }
  std::printf("xaudio mix, %llu lanes: fused native vs fused reference %llu differ; unfused native vs unfused "
              "reference %llu; PC native vs unfused reference %llu; the two references differ in %llu (%.2f %%)\n",
              (unsigned long long)lanes, (unsigned long long)bad_fused, (unsigned long long)bad_unfused,
              (unsigned long long)bad_pc, (unsigned long long)forms_differ, 100.0 * double(forms_differ) / double(lanes));
  const bool ok = !bad_fused && !bad_unfused && !bad_pc && forms_differ != 0;
  std::printf("%s\n", ok ? "PASS" : "FAIL");
  return ok ? 0 : 1;
}
