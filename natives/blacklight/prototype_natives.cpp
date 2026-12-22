#include <algorithm>
#include <atomic>
#include <chrono>
#include <string>
#include <fmt/format.h>
#include <thread>
#include <rex/cvar.h>
#include <rex/platform.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc.h>
#include <rex/system/xthread.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#if REX_PLATFORM_SWITCH
#include <switch.h>
#endif

static inline PPCFunc* NativeIndirect(uint8_t* base, uint32_t target) {
  constexpr uint64_t kImageBase = 0x82000000ull, kImageSize = 0xE60000ull, kCodeBase = 0x82230000ull,
                     kCodeSize = 0x987124ull, kThunkReserve = 0x10000ull;
  if (uint32_t(target - uint32_t(kCodeBase)) < kCodeSize + kThunkReserve) {
    if (PPCFunc* f = *reinterpret_cast<PPCFunc**>(base + kImageBase + kImageSize +
                                                   uint64_t(uint32_t(target - uint32_t(kCodeBase))) * 2)) {
      return f;
    }
  }
  return rex::runtime::ResolveIndirectFunction(target);
}

namespace prototype_native {
namespace {
[[gnu::always_inline]] inline uint32_t L32(const uint8_t* b, uint32_t a) {
  uint32_t v;
  std::memcpy(&v, b + a, 4);
  return __builtin_bswap32(v);
}
[[gnu::always_inline]] inline void S32(uint8_t* b, uint32_t a, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(b + a, &v, 4);
}
[[gnu::always_inline]] inline uint64_t L64(const uint8_t* b, uint32_t a) {
  uint64_t v;
  std::memcpy(&v, b + a, 8);
  return __builtin_bswap64(v);
}
[[gnu::always_inline]] inline void S64(uint8_t* b, uint32_t a, uint64_t v) {
  v = __builtin_bswap64(v);
  std::memcpy(b + a, &v, 8);
}
}
}

REXCVAR_DEFINE_BOOL(prototype_native_82A21E68, true, "Prototype/Natives",
                    "sub_82A21E68 (a draw's sampler states) as a hand-written native. false: the recompiled code")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82A21E68);
REX_EXTERN(__imp__sub_82A6C4B8);
REX_EXTERN(__imp__sub_82A6C3C0);
REX_EXTERN(__imp__sub_82A6C218);
REX_EXTERN(__imp__sub_82A6C118);
REX_EXTERN(__imp__sub_82A6C2C0);
REX_EXTERN(__imp__sub_82A6C560);
REX_EXTERN(__imp__sub_82A728A0);

namespace prototype_native::n82A21E68 {
namespace {
constexpr uint32_t kSamplerCache = 0x82DCE8E8;
constexpr uint32_t kSurfaceCache = 0x82DCE97C;
constexpr uint32_t kDefaultTextures = 0x82DCE960;
constexpr uint32_t kZFilterFlag = 0x82D3B250;
constexpr uint32_t kT = 0x820E63E4;
constexpr uint32_t kTAddr = kT - 80, kTMin = kT - 44, kTMag = kT - 28, kTW3 = kT - 12, kTW0Hi = kT - 56;

struct State {
  PPCContext& ctx;
  uint8_t* base;
  uint32_t dev, s;
  uint32_t C(uint32_t off) const { return L32(base, kSamplerCache) + s * 320 + off; }
  uint64_t Bit() const {
    const uint32_t sh = (s + 32) & 127;
    return sh < 64 ? (uint64_t(1) << 63) >> sh : 0;
  }
  void Dirty() { S64(base, dev + 24, L64(base, dev + 24) | Bit()); }
  void Word(uint32_t at, uint32_t mask, uint32_t bits) {
    const uint32_t a = dev + 1152 + 24 * s + at;
    S32(base, a, (L32(base, a) & ~mask) | (bits & mask));
    Dirty();
  }
  void Call(void (*fn)(PPCContext&, uint8_t*), uint32_t value) {
    ctx.r3.u64 = dev;
    ctx.r4.u64 = s;
    ctx.r5.u64 = value;
    fn(ctx, base);
  }
  void ZFilters() {
    const uint32_t f = L32(base, C(1472));
    if (base[kZFilterFlag] != 0) {
      if (f != 1) return;
      Call(__imp__sub_82A6C4B8, 0);
      S32(base, C(1472), 0);
      Call(__imp__sub_82A6C3C0, 1);
      S32(base, C(1440), 1);
      Call(__imp__sub_82A6C218, 1);
      S32(base, C(1456), 1);
    } else {
      if (f != 0) return;
      Call(__imp__sub_82A6C4B8, 1);
      S32(base, C(1472), 1);
      Call(__imp__sub_82A6C3C0, 0);
      S32(base, C(1440), 0);
      Call(__imp__sub_82A6C218, 0);
      S32(base, C(1456), 0);
    }
  }
  void FieldWord(uint32_t cache_off, uint32_t value, uint32_t word, uint32_t mask, uint32_t shift) {
    if (L32(base, C(cache_off)) == value) return;
    S32(base, C(cache_off), value);
    Word(word, mask, value << shift);
  }
  void FieldCall(uint32_t cache_off, uint32_t value, void (*fn)(PPCContext&, uint8_t*)) {
    if (L32(base, C(cache_off)) == value) return;
    S32(base, C(cache_off), value);
    Call(fn, value);
  }
};

inline uint32_t Tab(const uint8_t* base, uint32_t table, int32_t index) {
  return L32(base, table + uint32_t(index * 4));
}
}

void Run(PPCContext& ctx, uint8_t* base) {
  const uint32_t dev = ctx.r5.u32, cursor_ptr = ctx.r6.u32, table = ctx.r7.u32;
  uint32_t touched = 0;
  if ((L32(base, L32(base, cursor_ptr)) & 0xF) == 0) {
    for (;;) {
      const uint32_t w = L32(base, L32(base, cursor_ptr));
      State st{ctx, base, dev, (w >> 7) & 0x3FF};
      const uint32_t pair = table + ((w >> 15) & 0x1FFFC);
      const uint32_t tex0 = L32(base, pair);
      uint32_t tex;
      if (tex0 != 0) {
        tex = tex0;
        const uint32_t sw = L32(base, pair + 4);
        const int32_t cube3 = L32(base, tex + 24) == 2 ? 3 : 0;
        st.FieldWord(1280, Tab(base, kTAddr, (int32_t(sw << 4) >> 30) + cube3), 0, 0x1C00, 10);
        st.ZFilters();
        st.FieldCall(1360, Tab(base, kTMin, int32_t(L32(base, pair + 4) << 10) >> 28), __imp__sub_82A6C118);
        st.FieldCall(1344, Tab(base, kTMag, int32_t(L32(base, pair + 4) << 14) >> 28), __imp__sub_82A6C2C0);
        st.FieldWord(1296, Tab(base, kTAddr, (int32_t(L32(base, pair + 4) << 6) >> 30) + cube3), 0, 0xE000, 13);
        st.FieldWord(1376, Tab(base, kTW3, int32_t(L32(base, pair + 4) << 18) >> 28), 12, 0x01800000, 23);
        st.FieldCall(1424, (L32(base, pair + 4) >> 5) & 0x1F, __imp__sub_82A6C560);
        if (L32(base, st.C(1504)) != 3) {
          S32(base, st.C(1504), 3);
          const uint32_t a = dev + 1152 + 24 * st.s + 20;
          S32(base, a, L32(base, a) | 24);
          st.Dirty();
        }
        st.FieldWord(1312, Tab(base, kTW0Hi, int32_t(L32(base, pair + 4) << 8) >> 30), 0, 0x70000, 16);
      } else {
        const int32_t kind = int32_t(L32(base, pair + 4)) >> 28;
        const uint32_t v = L32(base, kT + (kind == 3 ? 4 : 0));
        tex = Tab(base, kDefaultTextures, kind);
        st.FieldWord(1280, v, 0, 0x1C00, 10);
        st.ZFilters();
        st.FieldWord(1296, v, 0, 0xE000, 13);
        st.FieldCall(1360, 1, __imp__sub_82A6C118);
        st.FieldCall(1344, 1, __imp__sub_82A6C2C0);
        st.FieldWord(1376, 2, 12, 0x01800000, 23);
        st.FieldWord(1312, v, 0, 0x70000, 16);
      }
      const uint32_t kindt = L32(base, tex + 24);
      if (kindt >= 1 && kindt <= 3) {
        const uint32_t off = kindt == 1 ? 88 : kindt == 2 ? 96 : 92;
        const uint32_t parent = L32(base, tex + 16);
        const uint32_t surface = L32(base, (parent ? parent : tex) + off);
        const uint32_t slot = 4 * (st.s + 4);
        if (L32(base, L32(base, kSurfaceCache) + slot) != surface) {
          ctx.r3.u64 = dev;
          ctx.r4.u64 = st.s;
          ctx.r5.u64 = surface;
          ctx.r6.u64 = st.Bit();
          __imp__sub_82A728A0(ctx, base);
          S32(base, L32(base, kSurfaceCache) + slot, surface);
          const uint32_t counter = L32(base, kSurfaceCache) + 84;
          S32(base, counter, L32(base, counter) + 1);
        }
      }
      const uint32_t cur = L32(base, cursor_ptr);
      const uint32_t word = L32(base, cur);
      S32(base, cursor_ptr, cur + 4);
      const uint32_t sh = ((word >> 7) & 0x3FF) & 63;
      touched |= sh < 32 ? uint32_t(1) << sh : 0;
      if ((L32(base, cur + 4) & 0xF) != 0) break;
    }
  }
  const uint32_t cur = L32(base, cursor_ptr);
  S32(base, cursor_ptr, cur + 4);
  ctx.r3.u64 = touched;
}
}

REX_HOOK_RAW(sub_82A21E68) {
  static const bool on = REXCVAR_GET(prototype_native_82A21E68);
  if (!on) {
    __imp__sub_82A21E68(ctx, base);
    return;
  }
  const uint64_t lr = ctx.lr;
  prototype_native::n82A21E68::Run(ctx, base);
  ctx.lr = lr;
}

REXCVAR_DEFINE_BOOL(prototype_native_82A140D0, true, "Prototype/Natives",
                    "sub_82A140D0 (a draw's vertex streams) as a hand-written native. false: the recompiled code")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82A140D0);
REX_EXTERN(__imp__sub_82A13770);
REX_EXTERN(__imp__sub_82A73868);
REX_EXTERN(__imp__sub_82A6CC88);

namespace prototype_native::n82A140D0 {
namespace {
constexpr uint32_t kDevice = 0x82DCE8E4;
constexpr uint32_t kDeclCache = 0x82DCE974;
constexpr uint32_t kSlotCache = 0x82DCE744;
constexpr uint32_t kHighWater = 0x82DCE764;

void BindStream(PPCContext& ctx, uint8_t* base, uint32_t dev, uint32_t slot, uint32_t buf, uint32_t index) {
  const uint32_t q = uint32_t(int32_t(95 - slot) * 21846) >> 16;
  const uint32_t sh = (q + 32) & 127;
  ctx.r3.u64 = dev;
  ctx.r4.u64 = slot;
  ctx.r5.u64 = L32(base, buf + 24);
  ctx.r6.u64 = L32(base, buf + 16 * (index + 3));
  ctx.r7.u64 = base[buf + 16 * index + 53];
  ctx.r8.u64 = sh < 64 ? (uint64_t(1) << 63) >> sh : 0;
  __imp__sub_82A6CC88(ctx, base);
}
}

void Run(PPCContext& ctx, uint8_t* base) {
  const uint32_t set = ctx.r3.u32;
  const uint32_t first = L32(base, set + 4);
  const uint32_t dev = L32(base, kDevice);
  if (int32_t(L32(base, first + 324)) == -1 || base[set + 136] != 0) {
    ctx.r3.u64 = set + 4;
    ctx.r4.u64 = L32(base, set);
    __imp__sub_82A13770(ctx, base);
    S32(base, first + 324, ctx.r3.u32);
  }
  const uint32_t decl = L32(base, first + 324);
  const uint32_t dc = L32(base, kDeclCache);
  if (L32(base, dc + 28) != decl) {
    S32(base, dc + 28, decl);
    ctx.r3.u64 = L32(base, kDevice);
    ctx.r4.u64 = L32(base, L32(base, L32(base, kDeclCache)) + 16 * decl);
    __imp__sub_82A73868(ctx, base);
  }
  uint32_t slot = 0;
  for (uint32_t i = 0; i < L32(base, set); i++) {
    const uint32_t buf = L32(base, set + 4 + 4 * i);
    if (L32(base, kSlotCache + 4 * slot) == buf) {
      slot += int32_t(L32(base, buf + 316)) < 0 ? 1 : 2;
      continue;
    }
    BindStream(ctx, base, dev, slot, buf, L32(base, buf + 312));
    slot++;
    if (int32_t(L32(base, buf + 316)) < 0) continue;
    S32(base, kSlotCache + 4 * slot, 0);
    BindStream(ctx, base, dev, slot, buf, L32(base, buf + 316));
    slot++;
  }
  if (slot >= L32(base, kHighWater)) S32(base, kHighWater, slot);
}
}

REX_HOOK_RAW(sub_82A140D0) {
  static const bool on = REXCVAR_GET(prototype_native_82A140D0);
  if (!on) {
    __imp__sub_82A140D0(ctx, base);
    return;
  }
  const uint64_t lr = ctx.lr;
  prototype_native::n82A140D0::Run(ctx, base);
  ctx.lr = lr;
}

REXCVAR_DEFINE_BOOL(prototype_native_8282EA90, true, "Prototype/Natives",
                    "sub_8282EA90 (a node's bounding box) as a hand-written native. false: the recompiled code")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_8282EA90);
REX_EXTERN(__imp__sub_8276ADD8);

namespace prototype_native::n8282EA90 {
namespace {
[[gnu::always_inline]] inline float LF(const uint8_t* b, uint32_t a) {
  const uint32_t v = L32(b, a);
  float f;
  std::memcpy(&f, &v, 4);
  return f;
}
[[gnu::always_inline]] inline void SF(uint8_t* b, uint32_t a, float f) {
  uint32_t v;
  std::memcpy(&v, &f, 4);
  S32(b, a, v);
}
[[gnu::always_inline]] inline float Sel(float d, float if_ge, float if_lt) { return d >= 0.0f ? if_ge : if_lt; }
}

void Run(PPCContext& ctx, uint8_t* base) {
  const uint32_t node = ctx.r3.u32;
  if (base[node + 280] != 1) return;
  base[node + 280] = 0;
  const uint32_t box = node + 256;
  const float lo = LF(base, 0x820C4948), hi = LF(base, 0x820141F4);
  for (uint32_t k = 0; k < 3; k++) SF(base, box + 4 * k, lo);
  for (uint32_t k = 3; k < 6; k++) SF(base, box + 4 * k, hi);
  const int32_t count = int32_t(L32(base, node + 12) - L32(base, node + 8)) >> 2;
  if (count != 0) {
    uint32_t left = uint32_t(count), at = 0;
    do {
      const uint32_t child = L32(base, L32(base, node + 8) + at);
      if ((base[child + 272] & 0x80) == 0) {
        for (uint32_t k = 0; k < 3; k++) {
          const float b = LF(base, box + 4 * k), c = LF(base, child + 220 + 4 * k);
          SF(base, box + 4 * k, Sel(b - c, c, b));
        }
        for (uint32_t k = 3; k < 6; k++) {
          const float b = LF(base, box + 4 * k), c = LF(base, child + 220 + 4 * k);
          SF(base, box + 4 * k, Sel(b - c, b, c));
        }
      }
      at += 4;
    } while (--left != 0);
  }
  ctx.r3.u64 = box;
  __imp__sub_8276ADD8(ctx, base);
}
}

REX_HOOK_RAW(sub_8282EA90) {
  static const bool on = REXCVAR_GET(prototype_native_8282EA90);
  if (!on) {
    __imp__sub_8282EA90(ctx, base);
    return;
  }
  const uint64_t lr = ctx.lr;
  prototype_native::n8282EA90::Run(ctx, base);
  ctx.lr = lr;
}

REXCVAR_DEFINE_BOOL(prototype_native_823AA238, true, "Prototype/Natives",
                    "sub_823AA238 (a vertex list's bounding box) as a hand-written native. false: the recompiled code")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_823AA238);

namespace prototype_native::n823AA238 {
void Run(PPCContext& ctx, uint8_t* base) {
  const uint32_t box = ctx.r3.u32, list = ctx.r4.u32;
  auto LF = [base](uint32_t a) {
    const uint32_t v = L32(base, a);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
  };
  auto SF = [base](uint32_t a, float f) {
    uint32_t v;
    std::memcpy(&v, &f, 4);
    S32(base, a, v);
  };
  const float lo = LF(0x82031AE8), hi = LF(0x820141F4);
  for (uint32_t k = 0; k < 3; k++) SF(box + 4 * k, lo);
  for (uint32_t k = 3; k < 6; k++) SF(box + 4 * k, hi);
  const int32_t count = int32_t(L32(base, list + 4) - L32(base, list)) / 28;
  if (count <= 0) return;
  const uint32_t verts = L32(base, L32(base, 0x82DB0CC0) + 8);
  float mn[3] = {lo, lo, lo}, mx[3] = {hi, hi, hi};
  for (int32_t i = 0; i < count; i++) {
    uint16_t raw;
    std::memcpy(&raw, base + L32(base, list) + 28 * uint32_t(i), 2);
    const uint32_t v = verts + 12 * uint32_t(__builtin_bswap16(raw));
    for (uint32_t k = 0; k < 3; k++) {
      const float c = LF(v + 4 * k);
      mn[k] = (mn[k] - c >= 0.0f) ? c : mn[k];
    }
    for (uint32_t k = 0; k < 3; k++) {
      const float c = LF(v + 4 * k);
      mx[k] = (mx[k] - c >= 0.0f) ? mx[k] : c;
    }
    for (uint32_t k = 0; k < 3; k++) SF(box + 4 * k, mn[k]);
    for (uint32_t k = 0; k < 3; k++) SF(box + 12 + 4 * k, mx[k]);
  }
}
}

REX_HOOK_RAW(sub_823AA238) {
  static const bool on = REXCVAR_GET(prototype_native_823AA238);
  if (!on) {
    __imp__sub_823AA238(ctx, base);
    return;
  }
  prototype_native::n823AA238::Run(ctx, base);
}

REXCVAR_DEFINE_BOOL(prototype_native_82831A88, true, "Prototype/Natives",
                    "sub_82831A88 (an index list's words into a vector) as a hand-written native. false: the recompiled code")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82831A88);
REX_EXTERN(__imp__sub_82A0C820);
REX_EXTERN(__imp__sub_8238D618);

namespace prototype_native::n82831A88 {
void Run(PPCContext& ctx, uint8_t* base) {
  const uint32_t obj = ctx.r3.u32, out = ctx.r4.u32, arg = ctx.r5.u32;
  const uint32_t sp = ctx.r1.u32;
  const uint32_t frame = sp - 144;
  S32(base, frame, sp);
  ctx.r1.u64 = frame;
  const uint32_t first = L32(base, obj + 60);
  ctx.r3.u64 = obj + 72;
  ctx.r4.u64 = first;
  ctx.r5.u64 = uint64_t(int64_t(int32_t(L32(base, obj + 64) - first) >> 2));
  ctx.r6.u64 = arg;
  __imp__sub_82A0C820(ctx, base);
  const uint32_t n = ctx.r3.u32;
  S32(base, frame + 80, 0);
  ctx.r3.u64 = out;
  ctx.r4.u64 = n;
  ctx.r5.u64 = frame + 80;
  __imp__sub_8238D618(ctx, base);
  const uint32_t dst = L32(base, out);
  const uint32_t index = L32(base, obj + 60);
  const uint32_t table = L32(base, obj + 48);
  for (uint32_t i = 0; i < n; i++) {
    S32(base, dst + 4 * i, L32(base, table + 4 * L32(base, index + 4 * i)));
  }
  ctx.r1.u64 = sp;
}
}

REX_HOOK_RAW(sub_82831A88) {
  static const bool on = REXCVAR_GET(prototype_native_82831A88);
  if (!on) {
    __imp__sub_82831A88(ctx, base);
    return;
  }
  const uint64_t lr = ctx.lr;
  prototype_native::n82831A88::Run(ctx, base);
  ctx.lr = lr;
}

REXCVAR_DEFINE_BOOL(prototype_native_82A1EFD0, true, "Prototype/Natives",
                    "sub_82A1EFD0 (the device's dirty-state flush) as a hand-written native. false: the recompiled code")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82A1EFD0);
REX_EXTERN(__imp__sub_82A0ECB0);
REX_EXTERN(__imp__sub_82A1E430);
REX_EXTERN(__imp__sub_82A1E528);
REX_EXTERN(__imp__sub_82A1E5E0);
REX_EXTERN(__imp__sub_82A1E6B0);
REX_EXTERN(__imp__sub_82A1E7A8);
REX_EXTERN(__imp__sub_82A1E8A0);
REX_EXTERN(__imp__sub_82A1E970);
REX_EXTERN(__imp__sub_82A1EA40);
REX_EXTERN(__imp__sub_82A1EB10);
REX_EXTERN(__imp__sub_82A1EBE0);
REX_EXTERN(__imp__sub_82A1ED50);

namespace prototype_native::n82A1EFD0 {
void Run(PPCContext& ctx, uint8_t* base) {
  const uint32_t obj = ctx.r3.u32;
  const uint32_t dirty = L32(base, obj);
  if (dirty == 0) return;
  const uint32_t m = dirty & ctx.r4.u32;
  if (m & 0x1) {
    ctx.r3.u64 = obj + 336;
    ctx.r4.u64 = obj + 16;
    ctx.r5.u64 = obj + 176;
    __imp__sub_82A0ECB0(ctx, base);
    S32(base, obj, L32(base, obj) & ~0x1u);
  }
  if (m & 0x2) {
    ctx.r3.u64 = obj + 496;
    ctx.r4.u64 = obj + 256;
    ctx.r5.u64 = obj + 176;
    __imp__sub_82A0ECB0(ctx, base);
    S32(base, obj, L32(base, obj) & ~0x2u);
  }
  using Fn = void (*)(PPCContext&, uint8_t*);
  static constexpr struct {
    uint32_t bit;
    Fn fn;
  } kStates[] = {
      {0x10, __imp__sub_82A1E430},    {0x20, __imp__sub_82A1E528},    {0x80, __imp__sub_82A1E5E0},
      {0x400, __imp__sub_82A1E6B0},   {0x800, __imp__sub_82A1E7A8},   {0x2000, __imp__sub_82A1E8A0},
      {0x4000, __imp__sub_82A1E970},  {0x10000, __imp__sub_82A1EA40}, {0x20000, __imp__sub_82A1EB10},
      {0x80000, __imp__sub_82A1EBE0}, {0x100000, __imp__sub_82A1ED50},
  };
  for (const auto& s : kStates) {
    if (m & s.bit) {
      ctx.r3.u64 = obj;
      s.fn(ctx, base);
    }
  }
}
}

REX_HOOK_RAW(sub_82A1EFD0) {
  static const bool on = REXCVAR_GET(prototype_native_82A1EFD0);
  if (!on) {
    __imp__sub_82A1EFD0(ctx, base);
    return;
  }
  const uint64_t lr = ctx.lr;
  prototype_native::n82A1EFD0::Run(ctx, base);
  ctx.lr = lr;
}

REXCVAR_DEFINE_BOOL(prototype_native_822365B0, true, "Prototype/Natives",
                    "main's queue poll (guest 0x8226CA90) sleeps 100 us between looks instead of 1 ms. false: the game's sleep")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_822365B0);

REXCVAR_DEFINE_BOOL(prototype_queue_watch, true, "Prototype/Natives",
                    "main's queue poll wakes as soon as Main XThread posts (its queue's words watched), the game's own "
                    "sleep one look in 32. false: as run45 (100 us sleeps, the game's sleep one look in 8)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_INT32(prototype_queue_watch_sleep_us, 0, "Prototype/Natives",
                     "main's queue watch (prototype_queue_watch): microseconds slept between looks at the queue. 0: a "
                     "yield between looks (as before)")
    .range(0, 100)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace prototype_native::queue_watch {
inline bool Posted(const uint8_t* base) {
  const uint32_t q = prototype_native::L32(base, 0x82D844C4u);
  if (!q) return true;
  return prototype_native::L32(base, q + 56) != prototype_native::L32(base, q + 60);
}
}

REX_HOOK_RAW(sub_822365B0) {
  static const bool on = REXCVAR_GET(prototype_native_822365B0);
  static const bool watch = REXCVAR_GET(prototype_queue_watch);
  if (on && uint32_t(ctx.lr) == 0x8226CAE4u && ctx.r3.u32 == 1) {
    thread_local uint32_t looks = 0;
    if (watch) {
      using prototype_native::queue_watch::Posted;
      if (Posted(base)) {
        ctx.r3.u64 = 0;
        return;
      }
      if ((++looks & 31) != 0) {
        static const int nap_us = REXCVAR_GET(prototype_queue_watch_sleep_us);
        const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(100);
        if (nap_us > 0) {
          while (!Posted(base) && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::microseconds(nap_us));
        } else {
          while (!Posted(base) && std::chrono::steady_clock::now() < until) std::this_thread::yield();
        }
        ctx.r3.u64 = 0;
        return;
      }
    } else if ((++looks & 7) != 0) {
      std::this_thread::sleep_for(std::chrono::microseconds(100));
      ctx.r3.u64 = 0;
      return;
    }
  }
  __imp__sub_822365B0(ctx, base);
}

REXCVAR_DEFINE_BOOL(prototype_native_82434250, true, "Prototype/Natives",
                    "sub_82434250 (an object's relevance) as a hand-written native. false: the recompiled code")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82434250);
REX_EXTERN(sub_827F6D90);
REX_EXTERN(sub_824555C0);

namespace prototype_native::n82434250 {
void Run(PPCContext& ctx, uint8_t* base) {
  auto L16 = [base](uint32_t a) { return uint32_t(base[a]) << 8 | base[a + 1]; };
  auto LF = [base](uint32_t a) {
    const uint32_t v = L32(base, a);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
  };
  auto SF = [base](uint32_t a, float f) {
    uint32_t v;
    std::memcpy(&v, &f, 4);
    S32(base, a, v);
  };
  const uint32_t sp = ctx.r1.u32, obj = ctx.r3.u32, frustum = ctx.r4.u32, p = ctx.r5.u32, q = ctx.r6.u32;
  const double least = ctx.f1.f64, near2 = ctx.f3.f64, far2 = ctx.f4.f64;
  const float scale = float(ctx.f2.f64);
  uint32_t owner = 0;
  const uint32_t handle = L16(obj + 80);
  if (handle != 65535) {
    const uint32_t gen = L16(obj + 82);
    const uint32_t entry = L32(base, 0x82D88550) + 8 * handle;
    if (L16(entry + 4) == gen) owner = L32(base, entry);
  }
  const uint32_t out = L32(base, sp + 100);
  base[out + 1] = 0;
  base[out + 2] = 0;
  base[out] = 0;
  uint32_t at = obj;
  if (owner) {
    at = L32(base, owner + 28);
  } else if (!(base[obj + 194] & 1)) {
    return;
  }
  ctx.fpscr.disableFlushMode();
  const float x = LF(at + 64), y = LF(at + 68), z = LF(at + 72);
  const float py = y - LF(p + 4), qy = y - LF(q + 4);
  const float pz = z - LF(p + 8), qz = z - LF(q + 8);
  const float px = x - LF(p), qx = x - LF(q);
  const uint32_t frame = sp - 192;
  S32(base, frame, sp);
  const bool was = (base[obj + 194] >> 4) & 1;
  SF(frame + 84, y);
  SF(frame + 88, z);
  SF(frame + 80, x);
  const float d2 = __builtin_fmaf(px, px, __builtin_fmaf(pz, pz, py * py));
  SF(obj + 176, d2);
  const float e2 = __builtin_fmaf(qx, qx, __builtin_fmaf(qz, qz, qy * qy));
  bool seen = true;
  if (base[sp + 95] == 0 && (base[obj + 193] & 0xF) != 7 && base[sp + 87] == 0 && !(double(d2) < far2)) {
    ctx.r1.u64 = frame;
    ctx.r3.u64 = frustum;
    ctx.r4.u64 = frame + 80;
    ctx.f1.f64 = double(LF(obj + 184));
    ctx.lr = 0x82434388;
    sub_827F6D90(ctx, base);
    seen = (ctx.r3.u32 & 0xFF) != 0;
    if (!seen && owner) {
      ctx.r3.u64 = owner;
      ctx.lr = 0x824343A4;
      sub_824555C0(ctx, base);
      seen = (ctx.r3.u32 & 0xFF) != 0;
    }
    ctx.r1.u64 = sp;
    ctx.fpscr.disableFlushMode();
  }
  const uint8_t bits = uint8_t((base[obj + 194] & ~0x10) | (seen ? 0x10 : 0));
  base[obj + 194] = bits;
  if (seen == was) {
    const uint32_t left = (bits & 0xE) ? ((bits >> 1) & 7) - 1 : 0;
    base[obj + 194] = uint8_t((bits & ~0xE) | ((left << 1) & 0xE));
  } else {
    base[obj + 194] = bits | 14;
    if (!seen) base[obj + 195] &= uint8_t(~2);
  }
  if (base[obj + 195] & 2) {
    base[out] = 0;
    base[out + 2] = 0;
    base[out + 1] = 0;
    return;
  }
  SF(obj + 172, (LF(obj + 180) * d2) * scale);
  if (owner) SF(obj + 172, LF(obj + 172) * 0.9f);
  const uint32_t mode = base[obj + 193] & 0xF;
  constexpr float kFar = 15625.0f, kNear = 2500.0f;
  const bool now = (base[obj + 194] & 0x10) != 0;
  bool first = false;
  bool test = false;
  if (mode == 0 || (mode == 1 && d2 < kFar) || (mode == 2 && d2 < kNear) || (mode == 3 && now && d2 < kFar) ||
      (mode == 4 && now && d2 < kNear) || (mode == 5 && now)) {
    S32(base, obj + 172, L32(base, 0x82001BF8));
    first = true;
  } else if (double(e2) < near2) {
    const uint32_t bits01 = 0x3C23D70A;
    float k;
    std::memcpy(&k, &bits01, 4);
    SF(obj + 172, LF(obj + 172) * k);
    first = true;
  } else if (now) {
    if (owner || double(LF(obj + 172)) < least) first = true;
    if (!owner && !first) test = true;
  } else if (!owner) {
    test = true;
  } else {
    base[out + 2] = 1;
  }
  if (first) base[out] = 1;
  uint8_t last = 1;
  if (test || !owner) last = (double(LF(obj + 172)) < least) ? 1 : 0;
  base[out + 1] = last;
}
}

REX_HOOK_RAW(sub_82434250) {
  static const bool on = REXCVAR_GET(prototype_native_82434250);
  if (!on) {
    __imp__sub_82434250(ctx, base);
    return;
  }
  const uint64_t lr = ctx.lr;
  prototype_native::n82434250::Run(ctx, base);
  ctx.lr = lr;
}

REXCVAR_DEFINE_BOOL(prototype_native_82A1DE90, true, "Prototype/Natives",
                    "sub_82A1DE90 (one draw item) as a hand-written native. false: the recompiled code")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82A1DE90);
REX_EXTERN(sub_82A0FBB8);
REX_EXTERN(sub_82A15700);
REX_EXTERN(sub_82A140D0);
REX_EXTERN(sub_82A6CDA8);
REX_EXTERN(__imp__sub_82A1CB40);
REX_EXTERN(sub_82A12750);
REX_EXTERN(sub_82A13738);
REX_EXTERN(sub_82A19FA8);

namespace prototype_native::n82A1DE90 {
void Virtual(PPCContext& ctx, uint8_t* base, uint32_t object, uint32_t slot) {
  ctx.r3.u64 = object;
  NativeIndirect(base, L32(base, L32(base, object) + slot))(ctx, base);
}
void Run(PPCContext& ctx, uint8_t* base) {
  const uint32_t sp = ctx.r1.u32, renderer = ctx.r3.u32, name = ctx.r4.u32, item = ctx.r5.u32;
  uint32_t params = ctx.r6.u32;
  const uint32_t frame = sp - 160;
  S32(base, frame, sp);
  ctx.r1.u64 = frame;
  ctx.r4.u64 = item + 48;
  sub_82A0FBB8(ctx, base);
  uint32_t effect = L32(base, item + 112);
  if (!effect) effect = L32(base, renderer + 1872);
  Virtual(ctx, base, effect, 16);
  ctx.r4.u64 = name;
  sub_82A15700(ctx, base);
  uint32_t pass = ctx.r3.u32;
  if (pass == 0xFFFFFFFFu) {
    effect = L32(base, renderer + 1872);
    Virtual(ctx, base, effect, 16);
    ctx.r4.u64 = 0x82DC9DC8u;
    sub_82A15700(ctx, base);
    pass = ctx.r3.u32;
    params = 0;
  }
  base[0x82DCE95Cu] = 1;
  ctx.r3.u64 = item;
  sub_82A140D0(ctx, base);
  const uint32_t indices = L32(base, item + 36);
  if (indices && indices != L32(base, 0x82DCE738)) {
    ctx.r3.u64 = L32(base, 0x82DCE8E4);
    ctx.r4.u64 = L32(base, indices + 24);
    sub_82A6CDA8(ctx, base);
    S32(base, 0x82DCE738, indices);
  }
  ctx.r6.u64 = params;
  ctx.r4.u64 = uint64_t(int64_t(int32_t(pass)));
  ctx.r5.u64 = L32(base, renderer + 68);
  Virtual(ctx, base, effect, 24);
  const uint32_t extra = L32(base, item + 132);
  if (extra) {
    ctx.r3.u64 = renderer;
    ctx.r4.u64 = extra;
    ctx.r5.u64 = L32(base, item + 40);
    __imp__sub_82A1CB40(ctx, base);
  }
  base[0x82DCE95Cu] = 0;
  uint32_t count = 0;
  const uint32_t ib = L32(base, item + 36);
  if (ib) {
    count = L32(base, item + 128);
    if (!count) {
      ctx.r3.u64 = ib;
      sub_82A12750(ctx, base);
      count = ctx.r3.u32;
    }
  }
  const uint32_t kind = uint32_t(base[item + 116]) << 8 | base[item + 117];
  const uint32_t primitive = L32(base, 0x82D3A6F4 + 4 * kind);
  uint32_t vertices = L32(base, item + 128);
  if (!vertices) {
    ctx.r3.u64 = L32(base, item + 4);
    sub_82A13738(ctx, base);
    vertices = ctx.r3.u32;
  }
  ctx.r8.u64 = item;
  ctx.r4.u64 = L32(base, 0x82DCE8E4);
  ctx.r7.u64 = count;
  ctx.r5.u64 = primitive;
  ctx.r6.u64 = vertices;
  ctx.r3.u64 = renderer;
  sub_82A19FA8(ctx, base);
  ctx.r1.u64 = sp;
}
}

REX_HOOK_RAW(sub_82A1DE90) {
  static const bool on = REXCVAR_GET(prototype_native_82A1DE90);
  if (!on) {
    __imp__sub_82A1DE90(ctx, base);
    return;
  }
  const uint64_t lr = ctx.lr;
  prototype_native::n82A1DE90::Run(ctx, base);
  ctx.lr = lr;
}

REXCVAR_DEFINE_BOOL(prototype_native_82A0C708, true, "Prototype/Natives",
                    "sub_82A0C708 (a mesh part's bones into the palette) as a hand-written native. false: the recompiled code")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82A0C708);
REX_EXTERN(sub_82A5B7B0);
REX_EXTERN(sub_82A0C440);
REX_EXTERN(sub_82A0C570);

namespace prototype_native::n82A0C708 {
void Run(PPCContext& ctx, uint8_t* base) {
  const uint32_t sp = ctx.r1.u32, part = ctx.r3.u32, palette = ctx.r4.u32, inst = ctx.r5.u32;
  const uint32_t frame = sp - 144;
  S32(base, frame, sp);
  ctx.r1.u64 = frame;
  uint32_t mask = L32(base, inst);
  for (uint32_t i = 0; i < base[part + 112]; i++) {
    const uint32_t bit = mask & 1;
    mask >>= 1;
    const uint32_t bones = L32(base, part + 76), slots = L32(base, part + 88);
    const uint32_t bone = L32(base, bones + 4 * i);
    ctx.r11.u64 = bone << 2;
    ctx.r9.u64 = bit;
    ctx.r8.u64 = slots;
    ctx.r10.u64 = L32(base, palette + 8);
    ctx.r7.u64 = uint64_t(-int64_t(bit));
    ctx.r6.u64 = bone;
    ctx.r4.u64 = bit ? 0xFF : 0;
    ctx.r5.u64 = uint64_t(L32(base, slots + 4 * i)) << 2 & 0xFFFFFFFFu;
    ctx.r3.u64 = uint32_t(ctx.r11.u32 + ctx.r10.u32);
    sub_82A5B7B0(ctx, base);
  }
  const uint32_t end = L32(base, inst + 132);
  for (uint32_t rec = inst + 4; rec < end; rec += 8) {
    uint32_t matrix = uint32_t((L32(base, rec) << 4) + L32(base, part));
    ctx.r11.u64 = matrix;
    ctx.r10.u64 = L32(base, part);
    ctx.r9.u64 = base[rec + 4];
    ctx.r5.u64 = matrix;
    if (base[rec + 4]) {
      ctx.r4.u64 = matrix;
      ctx.r3.u64 = part + 28;
      sub_82A0C440(ctx, base);
      matrix = part + 28;
      ctx.r5.u64 = matrix;
    }
    ctx.r4.u64 = palette;
    ctx.r3.u64 = palette;
    sub_82A0C570(ctx, base);
  }
  ctx.r1.u64 = sp;
}
}

REX_HOOK_RAW(sub_82A0C708) {
  static const bool on = REXCVAR_GET(prototype_native_82A0C708);
  if (!on) {
    __imp__sub_82A0C708(ctx, base);
    return;
  }
  const uint64_t lr = ctx.lr;
  prototype_native::n82A0C708::Run(ctx, base);
  ctx.lr = lr;
}

REXCVAR_DEFINE_BOOL(prototype_native_82B05E70, true, "Prototype/Natives",
                    "sub_82B05E70 (an audio group's tick) as a hand-written native. false: the recompiled code")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82B05E70);
REX_EXTERN(sub_82B02908);
REX_EXTERN(sub_82B00F00);
REX_EXTERN(sub_82B056E8);
REX_EXTERN(sub_82B05B00);

namespace prototype_native::n82B05E70 {
void Walk(PPCContext& ctx, uint8_t* base, uint32_t list, uint32_t link, PPCFunc* tick, double step) {
  ctx.r3.u64 = list;
  sub_82B02908(ctx, base);
  uint32_t node = ctx.r3.u32 ? ctx.r3.u32 - link : 0;
  while (node) {
    ctx.r3.u64 = node;
    ctx.f1.f64 = step;
    tick(ctx, base);
    ctx.r4.u64 = ctx.r3.u32 ? uint32_t(ctx.r3.u32 + link) : 0;
    ctx.r3.u64 = list;
    sub_82B00F00(ctx, base);
    node = ctx.r3.u32 ? ctx.r3.u32 - link : 0;
    ctx.r11.u64 = node;
    ctx.r3.u64 = node;
  }
}
void Run(PPCContext& ctx, uint8_t* base) {
  const uint32_t sp = ctx.r1.u32, group = ctx.r3.u32;
  const uint32_t frame = sp - 112;
  S32(base, frame, sp);
  ctx.r1.u64 = frame;
  const uint32_t capbits = L32(base, 0x82D4BA08);
  float capf;
  std::memcpy(&capf, &capbits, 4);
  const double cap = double(capf);
  ctx.f0.f64 = cap;
  const double step = ctx.f1.f64 <= cap ? ctx.f1.f64 : cap;
  Walk(ctx, base, group + 20, 40, sub_82B056E8, step);
  Walk(ctx, base, group, 56, sub_82B05B00, step);
  ctx.r1.u64 = sp;
}
}

REX_HOOK_RAW(sub_82B05E70) {
  static const bool on = REXCVAR_GET(prototype_native_82B05E70);
  if (!on) {
    __imp__sub_82B05E70(ctx, base);
    return;
  }
  const uint64_t lr = ctx.lr;
  prototype_native::n82B05E70::Run(ctx, base);
  ctx.lr = lr;
}

REXCVAR_DEFINE_BOOL(prototype_native_82294BF8, true, "Prototype/Natives",
                    "sub_82294BF8 (an event to a character's listeners) as a hand-written native. false: the recompiled code")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82294BF8);

namespace prototype_native::n82294BF8 {
void Notify(PPCContext& ctx, uint8_t* base, uint32_t listener, uint32_t event) {
  ctx.r3.u64 = listener;
  ctx.r4.u64 = event;
  const uint32_t vtable = L32(base, listener);
  const uint32_t fn = L32(base, vtable + 24);
  ctx.r9.u64 = vtable;
  ctx.r8.u64 = fn;
  NativeIndirect(base, fn)(ctx, base);
}
void Run(PPCContext& ctx, uint8_t* base) {
  const uint32_t sp = ctx.r1.u32, obj = ctx.r3.u32, event = ctx.r4.u32;
  const uint32_t frame = sp - 160;
  S32(base, frame, sp);
  ctx.r1.u64 = frame;
  bool everyone = true;
  const uint32_t routes = L32(base, obj + 52);
  if (routes) {
    const uint32_t id = L32(base, event + 4);
    S64(base, frame + 80, L64(base, routes + 8 * id));
    int32_t k = int8_t(base[frame + 80]);
    if (k != -2) {
      everyone = false;
      for (uint32_t at = frame + 80; k != -1;) {
        const uint32_t table = L32(base, obj + 16);
        ctx.r11.u64 = uint32_t(k) << 2;
        ctx.r10.u64 = table;
        Notify(ctx, base, L32(base, table + 4 * uint32_t(k)), event);
        k = int8_t(base[++at]);
        ctx.r7.u64 = uint64_t(int64_t(k));
      }
    }
  }
  if (everyone) {
    const int32_t count = int32_t(L32(base, obj + 20) - L32(base, obj + 16)) >> 2;
    const int64_t shift = int64_t(int32_t(L32(base, event + 4)));
    const uint64_t bit = (shift & 64) ? 0 : (uint64_t(1) << (shift & 63));
    for (int32_t i = 0; i < count; i++) {
      const uint64_t word = L64(base, L32(base, obj + 48) + 8 * uint32_t(i));
      ctx.r10.u64 = word;
      ctx.r9.u64 = word & bit;
      if (word & bit) {
        const uint32_t table = L32(base, obj + 16);
        ctx.r11.u64 = table;
        Notify(ctx, base, L32(base, table + 4 * uint32_t(i)), event);
        ctx.r10.u64 = ctx.r9.u64;
      }
    }
  }
  ctx.r1.u64 = sp;
}
}

REX_HOOK_RAW(sub_82294BF8) {
  static const bool on = REXCVAR_GET(prototype_native_82294BF8);
  if (!on) {
    __imp__sub_82294BF8(ctx, base);
    return;
  }
  const uint64_t lr = ctx.lr;
  prototype_native::n82294BF8::Run(ctx, base);
  ctx.lr = lr;
}

REXCVAR_DEFINE_BOOL(prototype_native_82235C60, true, "Prototype/Natives",
                    "sub_82235C60 (a pool's allocation under its lock) as a hand-written native. false: the recompiled code")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82235C60);
REX_EXTERN(sub_82231DC0);
REX_EXTERN(sub_822354F0);
REX_EXTERN(sub_82231E48);
REX_EXTERN(sub_82231DD8);

namespace prototype_native::n82235C60 {
void Run(PPCContext& ctx, uint8_t* base) {
  const uint32_t sp = ctx.r1.u32, pool = ctx.r3.u32, size = ctx.r4.u32;
  const uint32_t frame = sp - 128;
  S32(base, frame, sp);
  ctx.r1.u64 = frame;
  const uint32_t lock = pool ? pool + 36 : 0;
  ctx.r3.u64 = lock;
  sub_82231DC0(ctx, base);
  ctx.r4.u64 = size;
  ctx.r3.u64 = pool + 80;
  sub_822354F0(ctx, base);
  const uint32_t block = ctx.r3.u32;
  if (block) {
    const uint32_t used = (L32(base, block - 4) & ~3u) + L32(base, pool + 120);
    S32(base, pool + 120, used);
    const uint32_t peak = L32(base, pool + 128);
    S32(base, pool + 128, used > peak ? used : peak);
    uint32_t cost;
    if (size) {
      ctx.r3.u64 = size;
      ctx.r4.u64 = L32(base, pool + 88);
      sub_82231E48(ctx, base);
      cost = ctx.r3.u32;
    } else {
      cost = L32(base, pool + 88);
    }
    const uint32_t total = cost + L32(base, pool + 124);
    const uint32_t a = L32(base, pool + 112) + 1, b = L32(base, pool + 116) + 1;
    S32(base, pool + 124, total);
    S32(base, pool + 112, a);
    S32(base, pool + 116, b);
    ctx.r9.u64 = total;
    ctx.r8.u64 = a;
    ctx.r7.u64 = b;
    ctx.r10.u64 = a - 1;
    ctx.r11.u64 = b - 1;
  }
  ctx.r3.u64 = lock;
  sub_82231DD8(ctx, base);
  ctx.r3.u64 = block;
  ctx.r1.u64 = sp;
}
}

REX_HOOK_RAW(sub_82235C60) {
  static const bool on = REXCVAR_GET(prototype_native_82235C60);
  if (!on) {
    __imp__sub_82235C60(ctx, base);
    return;
  }
  const uint64_t lr = ctx.lr;
  prototype_native::n82235C60::Run(ctx, base);
  ctx.lr = lr;
}

REXCVAR_DEFINE_BOOL(prototype_native_827A2BB0, true, "Prototype/Natives",
                    "sub_827A2BB0 (a call through a frame copy) as a hand-written native. false: the recompiled code")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_827A2BB0);
REX_EXTERN(sub_8224FB48);
REX_EXTERN(sub_827A2AA8);

namespace prototype_native::n827A2BB0 {
void Run(PPCContext& ctx, uint8_t* base) {
  const uint32_t sp = ctx.r1.u32, obj = ctx.r3.u32, a4 = ctx.r4.u32, a6 = ctx.r6.u32;
  const uint32_t frame = sp - 144;
  S32(base, frame, sp);
  ctx.r1.u64 = frame;
  const uint32_t flag = base[obj + 148];
  ctx.r11.u64 = flag;
  if (flag) {
    ctx.r4.u64 = obj + 80;
    ctx.r3.u64 = frame + 80;
    sub_8224FB48(ctx, base);
    ctx.r5.u64 = frame + 80;
  }
  ctx.r6.u64 = a6;
  ctx.r4.u64 = a4;
  ctx.r3.u64 = obj;
  sub_827A2AA8(ctx, base);
  ctx.r1.u64 = sp;
}
}

REX_HOOK_RAW(sub_827A2BB0) {
  static const bool on = REXCVAR_GET(prototype_native_827A2BB0);
  if (!on) {
    __imp__sub_827A2BB0(ctx, base);
    return;
  }
  const uint64_t lr = ctx.lr;
  prototype_native::n827A2BB0::Run(ctx, base);
  ctx.lr = lr;
}

REXCVAR_DEFINE_BOOL(prototype_native_822D22C8, true, "Prototype/Natives",
                    "sub_822D22C8 (a dispatcher's events to its handlers) as a hand-written native. false: the recompiled code")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_822D22C8);
REX_EXTERN(sub_8223AD20);
REX_EXTERN(sub_822D1E68);

namespace prototype_native::n822D22C8 {
void Run(PPCContext& ctx, uint8_t* base) {
  const uint32_t sp = ctx.r1.u32, obj = ctx.r3.u32, channel = ctx.r4.u32;
  const uint32_t frame = sp - 144;
  S32(base, frame, sp);
  ctx.r1.u64 = frame;
  for (uint32_t ev = L32(base, L32(base, obj + 24)); ev; ev = L32(base, ev)) {
    const uint32_t payload = L32(base, ev + 4);
    S64(base, frame + 80, 0);
    for (uint32_t rec = L32(base, L32(base, obj + 28)); rec; rec = L32(base, rec)) {
      const uint32_t off = L32(base, rec + 8), handler = L32(base, rec + 4), ch = L32(base, rec + 12);
      ctx.r10.u64 = off;
      ctx.r3.u64 = handler;
      ctx.r11.u64 = ch;
      if (off != 0 || channel != ch) continue;
      const uint64_t word = L64(base, obj + 8);
      S64(base, frame + 80, word);
      ctx.r11.u64 = word;
      ctx.r5.u64 = payload;
      ctx.r4.u64 = frame + 80;
      const uint32_t vtable = L32(base, handler);
      const uint32_t fn = L32(base, vtable);
      ctx.r10.u64 = vtable;
      ctx.r9.u64 = fn;
      NativeIndirect(base, fn)(ctx, base);
    }
    if (channel == 0 && payload) {
      const uint32_t type = L32(base, payload);
      ctx.r11.u64 = type;
      if (type == 3 || type == 2) {
        const uint32_t buf = L32(base, payload + 8);
        ctx.r3.u64 = buf;
        if (buf) {
          sub_8223AD20(ctx, base);
          S32(base, payload + 8, 0);
        }
      }
      ctx.r3.u64 = payload;
      sub_8223AD20(ctx, base);
    }
  }
  if (channel == 0) {
    ctx.r3.u64 = L32(base, obj + 24);
    sub_822D1E68(ctx, base);
  }
  ctx.r1.u64 = sp;
}
}

REX_HOOK_RAW(sub_822D22C8) {
  static const bool on = REXCVAR_GET(prototype_native_822D22C8);
  if (!on) {
    __imp__sub_822D22C8(ctx, base);
    return;
  }
  const uint64_t lr = ctx.lr;
  prototype_native::n822D22C8::Run(ctx, base);
  ctx.lr = lr;
}

REXCVAR_DEFINE_BOOL(prototype_native_822BDA38, true, "Prototype/Natives",
                    "sub_822BDA38 (an object's owner) as a hand-written native. false: the recompiled code")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_822BDA38);

REX_HOOK_RAW(sub_822BDA38) {
  static const bool on = REXCVAR_GET(prototype_native_822BDA38);
  using prototype_native::L32;
  if (!on) {
    __imp__sub_822BDA38(ctx, base);
    return;
  }
  const uint32_t obj = ctx.r3.u32;
  uint32_t r11 = L32(base, obj + 152);
  ctx.r11.u64 = r11;
  if (r11) {
    ctx.r3.u64 = r11;
    return;
  }
  r11 = L32(base, obj + 148);
  ctx.r11.u64 = r11;
  if (r11) {
    uint32_t r10 = L32(base, r11 + 12);
    ctx.r10.u64 = r10;
    if (r10) {
      ctx.r3.u64 = r10;
      return;
    }
    r10 = L32(base, L32(base, r11 + 8) + 24);
    ctx.r10.u64 = r10;
    if (r10) {
      ctx.r11.u64 = L32(base, r11 + 8);
      ctx.r3.u64 = r10;
      return;
    }
  }
  r11 = L32(base, obj + 144);
  ctx.r11.u64 = r11;
  if (r11) {
    const uint32_t r3 = L32(base, r11 + 24);
    if (r3) {
      ctx.r3.u64 = r3;
      return;
    }
  }
  ctx.r3.u64 = 0;
}

REXCVAR_DEFINE_BOOL(prototype_native_8283A768, true, "Prototype/Natives",
                    "sub_8283A768 (a tagged value's dispatch) as a hand-written native. false: the recompiled code")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_8283A768);
REX_EXTERN(sub_828399D0);
REX_EXTERN(sub_82839E90);
REX_EXTERN(sub_8283A078);
REX_EXTERN(sub_8283A2D0);
REX_EXTERN(sub_8283A4C0);

REX_HOOK_RAW(sub_8283A768) {
  static const bool on = REXCVAR_GET(prototype_native_8283A768);
  using prototype_native::L32;
  if (!on) {
    __imp__sub_8283A768(ctx, base);
    return;
  }
  const uint32_t type = L32(base, ctx.r3.u32);
  ctx.r11.u64 = type;
  if (type > 4) return;
  const uint64_t lr = ctx.lr;
  ctx.r3.u64 = ctx.r3.u32 + 4;
  switch (type) {
    case 0: ctx.ctr.u64 = ~uint64_t(0) - 2; sub_828399D0(ctx, base); break;
    case 1: ctx.ctr.u64 = 0; sub_82839E90(ctx, base); break;
    case 2: ctx.ctr.u64 = 0; sub_8283A078(ctx, base); break;
    case 3: ctx.ctr.u64 = 0; sub_8283A2D0(ctx, base); break;
    default: ctx.ctr.u64 = 1; sub_8283A4C0(ctx, base); break;
  }
  ctx.lr = lr;
}

REXCVAR_DEFINE_BOOL(prototype_native_828BBA88, true, "Prototype/Natives",
                    "sub_828BBA88 (a point through a 3x4 matrix) as a hand-written native. false: the recompiled code")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_828BBA88);

REX_HOOK_RAW(sub_828BBA88) {
  static const bool on = REXCVAR_GET(prototype_native_828BBA88);
  using prototype_native::n8282EA90::LF;
  using prototype_native::n8282EA90::SF;
  if (!on) {
    __imp__sub_828BBA88(ctx, base);
    return;
  }
  const uint32_t m = ctx.r3.u32, v = ctx.r4.u32, out = ctx.r5.u32;
  const float x = LF(base, v), y = LF(base, v + 4), z = LF(base, v + 8);
  float f10 = LF(base, m + 32) * z;
  float f8 = LF(base, m + 20) * y;
  const float f7 = LF(base, m + 24) * y;
  f10 = __builtin_fmaf(LF(base, m + 16), y, f10);
  f8 = __builtin_fmaf(LF(base, m + 4), x, f8);
  const float f4 = __builtin_fmaf(LF(base, m + 8), x, f7);
  const float f3 = __builtin_fmaf(x, LF(base, m + 0), f10);
  const float f2 = __builtin_fmaf(LF(base, m + 36), z, f8);
  const float f1 = __builtin_fmaf(LF(base, m + 40), z, f4);
  const float f11 = LF(base, m + 48), f9 = LF(base, m + 52), f5 = LF(base, m + 56);
  const float o0 = f3 + f11, o1 = f2 + f9, o2 = f1 + f5;
  SF(base, out, o0);
  SF(base, out + 4, o1);
  SF(base, out + 8, o2);
  ctx.f0.f64 = o0;
  ctx.f13.f64 = o1;
  ctx.f12.f64 = o2;
  ctx.f1.f64 = f1;
  ctx.f2.f64 = f2;
  ctx.f3.f64 = f3;
  ctx.f4.f64 = f4;
  ctx.f5.f64 = f5;
  ctx.f6.f64 = x;
  ctx.f7.f64 = f7;
  ctx.f8.f64 = f8;
  ctx.f9.f64 = f9;
  ctx.f10.f64 = f10;
  ctx.f11.f64 = f11;
}

REXCVAR_DEFINE_BOOL(prototype_native_82A0FBB8, true, "Prototype/Natives",
                    "sub_82A0FBB8 (a world matrix set when changed) as a hand-written native. false: the recompiled code")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82A0FBB8);
REX_EXTERN(sub_828BC270);
REX_EXTERN(sub_82A0F6F8);

REX_HOOK_RAW(sub_82A0FBB8) {
  using prototype_native::L32;
  using prototype_native::S32;
  static const bool on = REXCVAR_GET(prototype_native_82A0FBB8);
  if (!on) {
    __imp__sub_82A0FBB8(ctx, base);
    return;
  }
  const uint64_t lr = ctx.lr;
  const uint32_t sp = ctx.r1.u32, obj = ctx.r3.u32, m = ctx.r4.u32;
  const uint32_t frame = sp - 112;
  S32(base, frame, sp);
  ctx.r1.u64 = frame;
  ctx.r3.u64 = obj + 448;
  if (m != obj + 448) {
    sub_828BC270(ctx, base);
    const uint32_t same = ctx.r3.u32 & 0xFF;
    ctx.r11.u64 = same;
    if (!same) {
      ctx.r4.u64 = m;
      ctx.r3.u64 = obj + 352;
      sub_82A0F6F8(ctx, base);
      const uint32_t w = L32(base, obj + 340);
      ctx.r11.u64 = w;
      ctx.r10.u64 = w | 32;
      S32(base, obj + 340, w | 32);
    }
  }
  ctx.r1.u64 = sp;
  ctx.lr = lr;
}

REXCVAR_DEFINE_BOOL(prototype_native_82859338, true, "Prototype/Natives",
                    "sub_82859338 (a copy call and a flag clear) as a hand-written native. false: the recompiled code")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82859338);
REX_EXTERN(sub_82ADAFA8);

REX_HOOK_RAW(sub_82859338) {
  using prototype_native::L32;
  using prototype_native::S32;
  static const bool on = REXCVAR_GET(prototype_native_82859338);
  if (!on) {
    __imp__sub_82859338(ctx, base);
    return;
  }
  const uint64_t lr = ctx.lr;
  const uint32_t sp = ctx.r1.u32, a = ctx.r3.u32, b = ctx.r4.u32;
  const uint32_t frame = sp - 96;
  S32(base, frame, sp);
  ctx.r1.u64 = frame;
  const uint32_t w = L32(base, a + 4);
  ctx.r11.u64 = w;
  ctx.r4.u64 = L32(base, b + 36);
  ctx.r5.u64 = (w << 7) & 0xFFFFFF80u;
  ctx.r3.u64 = L32(base, a + 36);
  sub_82ADAFA8(ctx, base);
  const uint32_t flags = base[a + 48];
  ctx.r10.u64 = flags;
  ctx.r9.u64 = flags & 0x3F;
  base[a + 48] = uint8_t(flags & 0x3F);
  ctx.r1.u64 = sp;
  ctx.lr = lr;
}

REXCVAR_DEFINE_BOOL(prototype_native_82ADDB08, true, "Prototype/Natives",
                    "sub_82ADDB08 (a global table's objects updated) as a hand-written native. false: the recompiled code")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82ADDB08);
REX_EXTERN(__imp__RtlEnterCriticalSection);
REX_EXTERN(__imp__RtlLeaveCriticalSection);

REX_HOOK_RAW(sub_82ADDB08) {
  using prototype_native::L32;
  using prototype_native::S32;
  static const bool on = REXCVAR_GET(prototype_native_82ADDB08);
  if (!on) {
    __imp__sub_82ADDB08(ctx, base);
    return;
  }
  const uint64_t lr = ctx.lr;
  const uint32_t sp = ctx.r1.u32;
  const uint32_t frame = sp - 128;
  S32(base, frame, sp);
  ctx.r1.u64 = frame;
  constexpr uint32_t kLock = 0x82DF5118u, kCount = 0x82DF5150u, kFirst = 0x82DF484Cu, kStride = 284;
  auto vcall = [&](uint32_t obj, uint32_t slot) {
    ctx.r3.u64 = obj;
    const uint32_t vt = L32(base, obj);
    const uint32_t fn = L32(base, vt + slot);
    ctx.ctr.u64 = fn;
    NativeIndirect(base, fn)(ctx, base);
  };
  ctx.r3.u64 = kLock;
  __imp__RtlEnterCriticalSection(ctx, base);
  uint32_t count = L32(base, kCount);
  ctx.r11.u64 = count;
  for (uint32_t i = 0, rec = kFirst; i < count; i++, rec += kStride) {
    const uint32_t obj = L32(base, rec);
    if (!obj) continue;
    vcall(obj, 0);
    ctx.r3.u64 = kLock;
    __imp__RtlLeaveCriticalSection(ctx, base);
    vcall(obj, 12);
    vcall(obj, 4);
    ctx.r3.u64 = kLock;
    __imp__RtlEnterCriticalSection(ctx, base);
    count = L32(base, kCount);
    ctx.r11.u64 = count;
  }
  ctx.r3.u64 = kLock;
  __imp__RtlLeaveCriticalSection(ctx, base);
  ctx.r1.u64 = sp;
  ctx.lr = lr;
}

REXCVAR_DEFINE_BOOL(prototype_sleep_census, false, "Prototype/Diagnostics",
                    "Count the game's Sleep calls (sub_82A5EC50) by caller and milliseconds, a log line every 10 s")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82A5EC50);

namespace prototype_native::sleep_census {
struct Slot {
  std::atomic<uint64_t> key{0};
  std::atomic<uint64_t> calls{0}, ns{0};
};
Slot g_slots[64];
std::atomic<int64_t> g_next_report{0};
std::atomic<uint64_t> g_lost{0};

void Count(uint32_t lr, uint32_t ms, uint64_t ns) {
  const uint64_t key = (uint64_t(lr) << 32) | ms | (ms == 0 && lr == 0 ? 1 : 0);
  for (int i = 0; i < 64; i++) {
    Slot& s = g_slots[(uint32_t(key * 0x9E3779B97F4A7C15ull >> 58) + i) & 63];
    uint64_t k = s.key.load(std::memory_order_relaxed);
    if (k == 0 && s.key.compare_exchange_strong(k, key, std::memory_order_relaxed)) k = key;
    if (k == key) {
      s.calls.fetch_add(1, std::memory_order_relaxed);
      s.ns.fetch_add(ns, std::memory_order_relaxed);
      return;
    }
  }
  g_lost.fetch_add(1, std::memory_order_relaxed);
}

void MaybeReport(int64_t now_ms) {
  int64_t due = g_next_report.load(std::memory_order_relaxed);
  if (due == 0) {
    g_next_report.compare_exchange_strong(due, now_ms + 10000, std::memory_order_relaxed);
    return;
  }
  if (now_ms < due || !g_next_report.compare_exchange_strong(due, now_ms + 10000, std::memory_order_relaxed)) return;
  std::string line;
  for (Slot& s : g_slots) {
    const uint64_t k = s.key.load(std::memory_order_relaxed);
    const uint64_t n = s.calls.exchange(0, std::memory_order_relaxed);
    const uint64_t t = s.ns.exchange(0, std::memory_order_relaxed);
    if (!k || !n) continue;
    line += fmt::format(" | lr {:08X} Sleep({}): {} calls, {:.1f} ms asleep", uint32_t(k >> 32), uint32_t(k), n,
                        double(t) / 1e6);
  }
  REXLOG_INFO("[prototype_sleep_census] the game's Sleep in the last 10 s{} (lost {})", line,
              g_lost.exchange(0, std::memory_order_relaxed));
}
}

REX_HOOK_RAW(sub_82A5EC50) {
  static const bool on = REXCVAR_GET(prototype_sleep_census);
  if (!on) {
    __imp__sub_82A5EC50(ctx, base);
    return;
  }
  const uint32_t lr = uint32_t(ctx.lr), ms = ctx.r3.u32;
  const auto t0 = std::chrono::steady_clock::now();
  __imp__sub_82A5EC50(ctx, base);
  const auto t1 = std::chrono::steady_clock::now();
  prototype_native::sleep_census::Count(lr, ms,
                                        uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()));
  prototype_native::sleep_census::MaybeReport(
      std::chrono::duration_cast<std::chrono::milliseconds>(t1.time_since_epoch()).count());
}

REXCVAR_DEFINE_BOOL(prototype_wait_census, false, "Prototype/Diagnostics",
                    "Count the game's WaitForSingleObjectEx calls (sub_82A5E968) by caller, milliseconds and result, a "
                    "log line every 10 s")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82A5E968);

namespace prototype_native::wait_census {
struct Slot {
  std::atomic<uint64_t> key{0};
  std::atomic<uint64_t> calls{0}, timeouts{0}, ns{0};
  std::atomic<const char*> name{nullptr};
};
Slot g_slots[128];
std::atomic<int64_t> g_next{0};
void Count(uint32_t lr, uint32_t ms, bool timeout, uint64_t ns) {
  thread_local const char* t_name = nullptr;
  thread_local uint32_t t_hash = 0;
  if (!t_name) {
    auto* xt = rex::system::XThread::GetCurrentThread();
    static const std::string kNone = "?";
    t_name = xt && xt->thread() ? xt->thread()->name().c_str() : kNone.c_str();
    uint32_t h = 2166136261u;
    for (const char* c = t_name; *c; ++c) h = (h ^ uint8_t(*c)) * 16777619u;
    t_hash = (h ^ (h >> 16)) & 0xFFFFu;
  }
  const uint64_t key = (uint64_t(lr) << 32) | (uint64_t(t_hash) << 16) | (ms & 0xFFFFu);
  for (int i = 0; i < 128; i++) {
    Slot& s = g_slots[(uint32_t(key * 0x9E3779B97F4A7C15ull >> 57) + i) & 127];
    uint64_t k = s.key.load(std::memory_order_relaxed);
    if (k == 0 && s.key.compare_exchange_strong(k, key, std::memory_order_relaxed)) {
      k = key;
      s.name.store(t_name, std::memory_order_relaxed);
    }
    if (k == key) {
      s.calls.fetch_add(1, std::memory_order_relaxed);
      if (timeout) s.timeouts.fetch_add(1, std::memory_order_relaxed);
      s.ns.fetch_add(ns, std::memory_order_relaxed);
      return;
    }
  }
}
void MaybeReport(int64_t now_ms) {
  int64_t due = g_next.load(std::memory_order_relaxed);
  if (due == 0) {
    g_next.compare_exchange_strong(due, now_ms + 10000, std::memory_order_relaxed);
    return;
  }
  if (now_ms < due || !g_next.compare_exchange_strong(due, now_ms + 10000, std::memory_order_relaxed)) return;
  std::string line;
  for (Slot& s : g_slots) {
    const uint64_t k = s.key.load(std::memory_order_relaxed);
    const uint64_t n = s.calls.exchange(0, std::memory_order_relaxed);
    const uint64_t to = s.timeouts.exchange(0, std::memory_order_relaxed);
    const uint64_t t = s.ns.exchange(0, std::memory_order_relaxed);
    if (!k || !n) continue;
    const char* nm = s.name.load(std::memory_order_relaxed);
    const uint16_t m16 = uint16_t(k);
    static constexpr uint32_t kLightFn[4] = {0x82231F28u, 0x82231FA0u, 0x82232008u, 0x822320E0u};
    const std::string how = (m16 & 0xFFFCu) == 0x4000u ? fmt::format("via {:08X}", kLightFn[m16 & 3])
                                                       : fmt::format("wait({} ms)", int32_t(int16_t(m16)));
    line += fmt::format(" | lr {:08X} {} [{}]: {} calls, {} timed out, {:.1f} ms waiting", uint32_t(k >> 32), how,
                        nm ? nm : "?", n, to, double(t) / 1e6);
  }
  REXLOG_INFO("[prototype_wait_census] the game's waits in the last 10 s{}", line);
}
}

REX_HOOK_RAW(sub_82A5E968) {
  static const bool on = REXCVAR_GET(prototype_wait_census);
  if (!on) {
    __imp__sub_82A5E968(ctx, base);
    return;
  }
  uint32_t lr = uint32_t(ctx.lr), ms = ctx.r4.u32;
  static constexpr uint32_t kLight[4] = {0x82231F3Cu, 0x82231FC0u, 0x82232060u, 0x82232124u};
  for (uint32_t i = 0; i < 4; ++i)
    if (lr == kLight[i]) {
      lr = prototype_native::L32(base, ctx.r1.u32 + 88);
      ms = 0x4000u + i;
      break;
    }
  const auto t0 = std::chrono::steady_clock::now();
  __imp__sub_82A5E968(ctx, base);
  const auto t1 = std::chrono::steady_clock::now();
  prototype_native::wait_census::Count(lr, ms, ctx.r3.u32 == 0x102u,
                                       uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()));
  prototype_native::wait_census::MaybeReport(
      std::chrono::duration_cast<std::chrono::milliseconds>(t1.time_since_epoch()).count());
}

REXCVAR_DEFINE_BOOL(prototype_native_82A0F6F8, true, "Prototype/Natives",
                    "sub_82A0F6F8 (a node's local matrix set) as a hand-written native. false: the recompiled code")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82A0F6F8);
REX_EXTERN(sub_8224A078);

namespace prototype_native::n82A0F6F8 {
using prototype_native::L32;
using prototype_native::S32;
[[gnu::always_inline]] inline void Rows(uint8_t* base, uint32_t to, uint32_t from) {
  uint8_t rows[64];
  for (uint32_t i = 0; i < 4; i++) std::memcpy(rows + 16 * i, base + ((from + 16 * i) & ~15u), 16);
  for (uint32_t i = 0; i < 4; i++) std::memcpy(base + ((to + 16 * i) & ~15u), rows + 16 * i, 16);
}
void Run(PPCContext& ctx, uint8_t* base) {
  const uint32_t sp = ctx.r1.u32, node = ctx.r3.u32, src = ctx.r4.u32;
  const uint32_t frame = sp - 192;
  S32(base, frame, sp);
  ctx.r1.u64 = frame;
  uint32_t owner = L32(base, node + 164);
  Rows(base, node + 96, src);
  uint32_t block = L32(base, owner + 68);
  S32(base, owner + 340, L32(base, owner + 340) | 32);
  Rows(base, L32(base, block + 8) + (L32(base, node + 160) << 2), src);
  ctx.r3.u64 = frame + 80;
  ctx.r4.u64 = node + 96;
  ctx.r5.u64 = node + 16;
  sub_8224A078(ctx, base);
  uint8_t product[64];
  for (uint32_t i = 0; i < 4; i++) std::memcpy(product + 16 * i, base + ((frame + 80 + 16 * i) & ~15u), 16);
  for (uint32_t i = 0; i < 4; i++) std::memcpy(base + ((node + 256 + 16 * i) & ~15u), product + 16 * i, 16);
  owner = L32(base, node + 324);
  block = L32(base, owner + 68);
  S32(base, owner + 340, L32(base, owner + 340) | 32);
  const uint32_t slot = L32(base, node + 320);
  const uint32_t to = L32(base, block + 8) + (slot << 2);
  for (uint32_t i = 0; i < 4; i++) std::memcpy(base + ((to + 16 * i) & ~15u), product + 16 * i, 16);
  S32(base, node, L32(base, node) | 0x001A68A2u);
  ctx.r3.u64 = slot;
  ctx.r1.u64 = sp;
}
}

REX_HOOK_RAW(sub_82A0F6F8) {
  static const bool on = REXCVAR_GET(prototype_native_82A0F6F8);
  if (!on) {
    __imp__sub_82A0F6F8(ctx, base);
    return;
  }
  const uint64_t lr = ctx.lr;
  prototype_native::n82A0F6F8::Run(ctx, base);
  ctx.lr = lr;
}

REXCVAR_DEFINE_INT32(prototype_crowd_density, 100, "Prototype/Graphics",
                     "Pedestrians and cars on screen, in percent of the game's own (100: as on the Xbox 360; 75, 50, 25: "
                     "fewer, faster). The game menu changes it at once")
    .range(10, 100)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_823A5DD8);
REX_EXTERN(__imp__sub_823A5E68);

namespace prototype_native::crowd {
constexpr uint32_t kManagerPointer = 0x82DAAC80u, kPeds = 1272, kVehicles = 1276, kScaled = 1300;
std::atomic<float> g_game_peds{1.0f}, g_game_vehicles{1.0f};
std::atomic<int> g_live{-1};
std::atomic<int> g_applied{100};
inline float LF(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  v = __builtin_bswap32(v);
  float f;
  std::memcpy(&f, &v, 4);
  return f;
}
inline void SF(uint8_t* p, float f) {
  uint32_t v;
  std::memcpy(&v, &f, 4);
  v = __builtin_bswap32(v);
  std::memcpy(p, &v, 4);
}
void Remember(const uint8_t* manager) {
  g_game_peds.store(LF(manager + kPeds), std::memory_order_relaxed);
  g_game_vehicles.store(LF(manager + kVehicles), std::memory_order_relaxed);
  g_applied.store(-1, std::memory_order_relaxed);
}
}

int PrototypeCrowdDensityNow() {
  const int live = prototype_native::crowd::g_live.load(std::memory_order_relaxed);
  return std::clamp(live >= 0 ? live : int(REXCVAR_GET(prototype_crowd_density)), 10, 100);
}
void PrototypeSetCrowdDensityLive(int percent) {
  prototype_native::crowd::g_live.store(std::clamp(percent, 10, 100), std::memory_order_relaxed);
}

void PrototypeCrowdDensityTick(uint8_t* manager) {
  namespace c = prototype_native::crowd;
  if (!manager)
    return;
  const int percent = PrototypeCrowdDensityNow();
  const int applied = c::g_applied.load(std::memory_order_relaxed);
  if (percent == applied || (percent >= 100 && applied == 100))
    return;
  const float f = float(percent) / 100.0f;
  const float peds = c::g_game_peds.load(std::memory_order_relaxed) * f;
  const float vehicles = c::g_game_vehicles.load(std::memory_order_relaxed) * f;
  c::SF(manager + c::kPeds, peds);
  c::SF(manager + c::kVehicles, vehicles);
  manager[c::kScaled] = (peds != 1.0f || vehicles != 1.0f || c::LF(manager + 1280) != 1.0f) ? 1 : 0;
  c::g_applied.store(percent, std::memory_order_relaxed);
  REXLOG_INFO("[prototype] crowd density {} %: pedestrians {:.2f}, vehicles {:.2f} (the game's {:.2f} and {:.2f})",
              percent, peds, vehicles, c::g_game_peds.load(std::memory_order_relaxed),
              c::g_game_vehicles.load(std::memory_order_relaxed));
}
uint32_t PrototypeCrowdManagerPointer() { return prototype_native::crowd::kManagerPointer; }

REX_HOOK_RAW(sub_823A5DD8) {
  __imp__sub_823A5DD8(ctx, base);
  prototype_native::crowd::Remember(base + ctx.r3.u32);
}
REX_HOOK_RAW(sub_823A5E68) {
  __imp__sub_823A5E68(ctx, base);
  prototype_native::crowd::Remember(base + ctx.r3.u32);
}

REXCVAR_DEFINE_BOOL(prototype_native_skin, true, "Prototype/Natives",
                    "sub_8281B940 (the crowd's four-bone CPU skinning) as a hand-written native, one vertex at a time "
                    "(the same operations and stores). false: the generated copy")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(prototype_job_census, false, "Prototype/Diagnostics",
                    "Count the game's jobs (sub_82AD2FC8's call of each job function) by function: calls, total and "
                    "longest time, a log line every 10 s")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace prototype::jobs {
namespace {
struct Slot {
  std::atomic<uint32_t> fn{0};
  std::atomic<uint64_t> calls{0}, ns{0}, max_ns{0}, over1ms{0};
};
Slot g_slots[128];
std::atomic<int64_t> g_next_ms{0};
void Report(int64_t now_ms) {
  int64_t due = g_next_ms.load(std::memory_order_relaxed);
  if (due == 0) {
    g_next_ms.compare_exchange_strong(due, now_ms + 10000, std::memory_order_relaxed);
    return;
  }
  if (now_ms < due || !g_next_ms.compare_exchange_strong(due, now_ms + 10000, std::memory_order_relaxed))
    return;
  std::string line;
  for (Slot& sl : g_slots) {
    const uint32_t fn = sl.fn.load(std::memory_order_relaxed);
    const uint64_t n = sl.calls.exchange(0, std::memory_order_relaxed);
    const uint64_t t = sl.ns.exchange(0, std::memory_order_relaxed);
    const uint64_t mx = sl.max_ns.exchange(0, std::memory_order_relaxed);
    const uint64_t big = sl.over1ms.exchange(0, std::memory_order_relaxed);
    if (!fn || !n)
      continue;
    line += fmt::format(" | job {:08X}: {} calls, {:.1f} ms, longest {:.2f} ms, {} over 1 ms", fn, n, double(t) / 1e6,
                        double(mx) / 1e6, big);
  }
  REXLOG_INFO("[prototype_job_census] the game's jobs in the last 10 s{}", line);
}
}
bool On() {
  const bool on = REXCVAR_GET(prototype_job_census);
  if (on)
    REXLOG_INFO("[prototype] job census on");
  return on;
}
uint64_t Now() {
  return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                      std::chrono::steady_clock::now().time_since_epoch()).count());
}
void Note(uint32_t fn, uint32_t job, uint64_t ns) {
  (void)job;
  const uint32_t h = (fn * 0x9E3779B1u) >> 25;
  for (uint32_t i = 0; i < 128; ++i) {
    Slot& sl = g_slots[(h + i) & 127];
    uint32_t f = sl.fn.load(std::memory_order_relaxed);
    if (f == 0 && sl.fn.compare_exchange_strong(f, fn, std::memory_order_relaxed))
      f = fn;
    if (f != fn)
      continue;
    sl.calls.fetch_add(1, std::memory_order_relaxed);
    sl.ns.fetch_add(ns, std::memory_order_relaxed);
    if (ns > 1000000)
      sl.over1ms.fetch_add(1, std::memory_order_relaxed);
    uint64_t m = sl.max_ns.load(std::memory_order_relaxed);
    while (ns > m && !sl.max_ns.compare_exchange_weak(m, ns, std::memory_order_relaxed)) {
    }
    break;
  }
  Report(int64_t(Now() / 1000000));
}
}

REXCVAR_DEFINE_INT32(prototype_skin_mt_min, 0, "Prototype/Natives",
                     "Skinning calls of at least this many vertices are split between the calling thread and helper "
                     "threads (prototype_skin_mt_helpers). 0: never (one thread per call, as before)")
    .range(0, 65535)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(prototype_skin_mt_helpers, 2, "Prototype/Natives",
                     "prototype_skin_mt_min: the helper threads (each call: one chunk for each, one for the caller)")
    .range(1, 3)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(prototype_skin_mt_chunk, 128, "Prototype/Natives",
                     "prototype_skin_mt_min: the fewest vertices of a chunk (fewer chunks for a shorter call)")
    .range(32, 65535)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(prototype_skin_mt_priority, 0x3B, "Prototype/Natives",
                     "prototype_skin_mt_min: the helper threads' priority (0x3B: the game's threads')")
    .range(0x1C, 0x3F)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if REX_PLATFORM_SWITCH
extern "C" bool RexSwitchWaitIfEqual(volatile uint32_t* word, uint32_t value, int64_t ns);
extern "C" void RexSwitchWakeAddress(volatile uint32_t* word, int32_t count);
extern "C" bool RexSwitchSetCurrentThreadPriorityOk(int priority);
extern "C" void RexSwitchPerfSetThreadName(uint32_t handle, const char* name);
#endif

REXCVAR_DEFINE_BOOL(prototype_native_constlist, true, "Prototype/Natives",
                    "sub_82A21230 / sub_82A21438 (a draw's shader constant list, inside sub_82A229D0's copy) as a "
                    "hand-written native: plain 16-byte copies. false: the generated copy")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(prototype_constlist_precise, true, "Prototype/Natives",
                    "With prototype_native_constlist: sub_82A229D0 no longer marks its fixed range of float constant "
                    "groups pending (vertex 0-15, pixel 0-23) at every list; the native marks the groups whose bytes "
                    "it changes. false: the fixed range, as the game")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
namespace prototype::constlist {
bool NativeOn() {
  const bool on = REXCVAR_GET(prototype_native_constlist);
  REXLOG_INFO("[prototype] constant-list native (sub_82A21230 / sub_82A21438): {}", on ? "on" : "off");
  return on;
}
bool PreciseOn() {
  const bool on = REXCVAR_GET(prototype_constlist_precise);
  REXLOG_INFO("[prototype] constant-list precise pending marks: {}", on ? "on" : "off");
  return on;
}
}

namespace prototype::skin {
bool NativeOn() {
  const bool on = REXCVAR_GET(prototype_native_skin);
  REXLOG_INFO("[prototype] skinning native (sub_8281B940): {}", on ? "on" : "off");
  return on;
}

namespace {
struct Pool {
  alignas(64) std::atomic<uint32_t> seq{0};
  alignas(64) std::atomic<uint64_t> next{0};
  alignas(64) std::atomic<uint32_t> done{0};
  std::atomic<void (*)(void*, uint32_t)> fn{nullptr};
  std::atomic<void*> arg{nullptr};
  std::atomic<bool> busy{false};
  uint32_t gen = 0, count = 0;
  std::atomic<uint64_t> calls{0}, helper_chunks{0}, caller_chunks{0}, sleeps{0}, refused{0};
};
Pool g_pool;
int g_helpers = 0;

bool Take(uint32_t gen, void (*&fn)(void*, uint32_t), void*& arg, uint32_t& idx, uint32_t& count) {
  uint64_t v = g_pool.next.load(std::memory_order_acquire);
  for (;;) {
    if (uint32_t(v >> 32) != gen)
      return false;
    count = uint32_t(v >> 16) & 0xFFFFu;
    idx = uint32_t(v) & 0xFFFFu;
    if (idx >= count)
      return false;
    if (g_pool.next.compare_exchange_weak(v, v + 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
      fn = g_pool.fn.load(std::memory_order_relaxed);
      arg = g_pool.arg.load(std::memory_order_relaxed);
      return true;
    }
  }
}
void Finish(uint32_t count) {
  if (g_pool.done.fetch_add(1, std::memory_order_acq_rel) + 1 == count) {
#if REX_PLATFORM_SWITCH
    RexSwitchWakeAddress(reinterpret_cast<volatile uint32_t*>(&g_pool.done), 1);
#endif
  }
}

#if REX_PLATFORM_SWITCH
void Helper(int i) {
  const int priority = REXCVAR_GET(prototype_skin_mt_priority);
  const bool prio_ok = RexSwitchSetCurrentThreadPriorityOk(priority);
  const Result mask_rc = svcSetThreadCoreMask(CUR_THREAD_HANDLE, i % 3, 0x7);
  char name[16];
  std::snprintf(name, sizeof(name), "SkinHelper%d", i);
  if (Thread* self = threadGetSelf())
    RexSwitchPerfSetThreadName(self->handle, name);
  REXLOG_INFO("[prototype] skinning helper {}: priority 0x{:X}{}, cores 0-2 (preferred {}){}", i, priority,
              prio_ok ? "" : " (NOT accepted)", i % 3, R_SUCCEEDED(mask_rc) ? "" : " (mask NOT accepted)");
  uint32_t seen = 0;
  for (;;) {
    uint32_t s = g_pool.seq.load(std::memory_order_acquire);
    while (s == seen) {
      RexSwitchWaitIfEqual(reinterpret_cast<volatile uint32_t*>(&g_pool.seq), seen, -1);
      s = g_pool.seq.load(std::memory_order_acquire);
    }
    seen = s;
    void (*fn)(void*, uint32_t);
    void* arg;
    uint32_t idx, count;
    while (Take(s, fn, arg, idx, count)) {
      fn(arg, idx);
      g_pool.helper_chunks.fetch_add(1, std::memory_order_relaxed);
      Finish(count);
    }
  }
}
#endif

void Start() {
#if REX_PLATFORM_SWITCH
  static ::Thread threads[3];
  const int wanted = REXCVAR_GET(prototype_skin_mt_helpers);
  int started = 0;
  for (int i = 0; i < wanted && i < 3; ++i) {
    if (!R_SUCCEEDED(::threadCreate(&threads[started], [](void* p) { Helper(int(reinterpret_cast<intptr_t>(p))); },
                                    reinterpret_cast<void*>(intptr_t(started)), nullptr, 256 * 1024, 0x3B, -2)) ||
        !R_SUCCEEDED(::threadStart(&threads[started]))) {
      REXLOG_WARN("[prototype] skinning helper {} could not be started", started);
      break;
    }
    ++started;
  }
  g_helpers = started;
  REXLOG_INFO("[prototype] skinning split: calls of {}+ vertices, {} helper threads, chunks of {}+ vertices",
              REXCVAR_GET(prototype_skin_mt_min), g_helpers, REXCVAR_GET(prototype_skin_mt_chunk));
#endif
}

void MaybeReport() {
  static std::atomic<int64_t> next_ms{0};
  const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now().time_since_epoch()).count();
  int64_t due = next_ms.load(std::memory_order_relaxed);
  if (due == 0) {
    next_ms.compare_exchange_strong(due, now + 10000, std::memory_order_relaxed);
    return;
  }
  if (now < due || !next_ms.compare_exchange_strong(due, now + 10000, std::memory_order_relaxed))
    return;
  REXLOG_INFO("[prototype] skinning split, last 10 s: {} calls split ({} refused: pool busy), chunks by the helpers {}, "
              "by the calling threads {}, caller sleeps {}",
              g_pool.calls.exchange(0, std::memory_order_relaxed), g_pool.refused.exchange(0, std::memory_order_relaxed),
              g_pool.helper_chunks.exchange(0, std::memory_order_relaxed),
              g_pool.caller_chunks.exchange(0, std::memory_order_relaxed),
              g_pool.sleeps.exchange(0, std::memory_order_relaxed));
}
}

int MtMin() {
#if REX_PLATFORM_SWITCH
  static const int v = [] {
    const int m = REXCVAR_GET(prototype_skin_mt_min);
    if (m > 0)
      Start();
    return m;
  }();
  return v;
#else
  return 0;
#endif
}

uint32_t MtChunks(uint32_t n) {
  static const uint32_t chunk = uint32_t(REXCVAR_GET(prototype_skin_mt_chunk));
  const uint32_t most = uint32_t(g_helpers) + 1;
  const uint32_t by_size = n / chunk;
  return by_size < 2 ? 1u : (by_size < most ? by_size : most);
}

bool MtBegin(void (*fn)(void*, uint32_t), void* arg, uint32_t count) {
#if REX_PLATFORM_SWITCH
  if (count == 0 || g_pool.busy.exchange(true, std::memory_order_acquire)) {
    g_pool.refused.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  if (++g_pool.gen == 0)
    ++g_pool.gen;
  g_pool.count = count;
  g_pool.fn.store(fn, std::memory_order_relaxed);
  g_pool.arg.store(arg, std::memory_order_relaxed);
  g_pool.done.store(0, std::memory_order_relaxed);
  g_pool.next.store((uint64_t(g_pool.gen) << 32) | (uint64_t(count) << 16), std::memory_order_release);
  g_pool.seq.store(g_pool.gen, std::memory_order_release);
  RexSwitchWakeAddress(reinterpret_cast<volatile uint32_t*>(&g_pool.seq), int32_t(count));
  g_pool.calls.fetch_add(1, std::memory_order_relaxed);
  MaybeReport();
  return true;
#else
  (void)fn;
  (void)arg;
  (void)count;
  return false;
#endif
}

void MtJoin() {
#if REX_PLATFORM_SWITCH
  const uint32_t gen = g_pool.gen, count = g_pool.count;
  void (*fn)(void*, uint32_t);
  void* arg;
  uint32_t idx, n;
  while (Take(gen, fn, arg, idx, n)) {
    fn(arg, idx);
    g_pool.caller_chunks.fetch_add(1, std::memory_order_relaxed);
    Finish(n);
  }
  for (int spin = 0;; ++spin) {
    const uint32_t d = g_pool.done.load(std::memory_order_acquire);
    if (d == count)
      break;
    if (spin < 64) {
      std::this_thread::yield();
    } else {
      g_pool.sleeps.fetch_add(1, std::memory_order_relaxed);
      RexSwitchWaitIfEqual(reinterpret_cast<volatile uint32_t*>(&g_pool.done), d, 200000);
    }
  }
  g_pool.busy.store(false, std::memory_order_release);
#endif
}
}
