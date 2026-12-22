namespace banjo::hand {

enum : uint32_t {
  kMemcpy = 0,
  kMemset = 1,
  kConstants = 2,
  kFlush = 3,
  kAudioFilter = 4,
  kXAudioMix = 5,
  kObjectUpdatePrefetch = 6,
  kSortCompare = 7,
  kAssignPrefetch = 8,
  kOwnerPrefetch = 9,
  kSweepPrefetch = 10,
  kReleasePrefetch = 11,
  kStepPrefetch = 12,
  kStateApplyPrefetch = 13,
  kStateCapturePrefetch = 14,
  kDrawWalkPrefetch = 15,
  kDrawSetupPrefetch = 16,
  kDrawObjectPrefetch = 17,
  kMatrixPrefetch = 18,
  kResourcePrefetch = 19,
  kLookupPrefetch = 20,
  kNatives = 21
};
extern uint8_t g_state[kNatives];
uint8_t Init(uint32_t which);
[[gnu::always_inline]] inline bool On(uint32_t which) {
  const uint8_t state = g_state[which];
  if (state == 2) [[likely]] return true;
  return state == 0 && Init(which) == 2;
}

namespace detail {

[[gnu::always_inline]] inline uint32_t Ld32(uint8_t* base, uint32_t a) {
  uint32_t v;
  std::memcpy(&v, ::banjo::hot::Raw(base, a), 4);
  return __builtin_bswap32(v);
}
[[gnu::always_inline]] inline void Pf(uint8_t* base, uint32_t a) { __builtin_prefetch(::banjo::hot::Raw(base, a), 0, 3); }

template <uint32_t N>
[[gnu::always_inline]] inline void PrefetchVectorFields(uint8_t* base, uint32_t obj, uint32_t at, uint32_t size,
                                                        const uint32_t (&fields)[N], uint32_t cap) {
  const uint32_t begin = Ld32(base, obj + at), end = Ld32(base, obj + at + 4u);
  if (!begin || end <= begin) return;
  uint32_t n = (end - begin) / size;
  if (n > cap) n = cap;
  for (uint32_t i = 0, e = begin; i < n; ++i, e += size) {
    for (uint32_t f = 0; f < N; ++f) Pf(base, e + fields[f]);
  }
}

}

namespace n_821E5F50 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kObjectUpdatePrefetch)) [[unlikely]] return false;
  const uint32_t self = ctx.r3.u32;
  static constexpr uint32_t kC[] = {600u, 604u};
  static constexpr uint32_t kA[] = {552u, 820u};
  static constexpr uint32_t kB[] = {824u};
  detail::PrefetchVectorFields(base, self, 716u, 608u, kC, 64u);
  detail::PrefetchVectorFields(base, self, 684u, 840u, kA, 64u);
  detail::PrefetchVectorFields(base, self, 700u, 872u, kB, 64u);
  return false;
}

}

namespace n_821AA1B8 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kSortCompare)) [[unlikely]] return false;
  const uint32_t r1 = ctx.r1.u32;
  PPCRegister r12{};
  REX_LR_READ(r12);
  REX_DEAD_LR_SAVE(BANJO_HOT_STORE_D_U32(r1, -8, r12.u32));
  REX_DEAD_SAVE(BANJO_HOT_STORE_D_U64(r1, -24, uint64_t(0)));
  REX_DEAD_SAVE(BANJO_HOT_STORE_D_U64(r1, -16, uint64_t(0)));
  REX_CHAIN_STORE(BANJO_HOT_STORE_U32(r1 - 112u, r1));
  REX_CHAIN_STORE(BANJO_HOT_STORE_U32(r1 - 224u, r1 - 112u));
  const uint32_t a = REX_LOAD_D_U32(ctx.r3.u32, 0), b = REX_LOAD_D_U32(ctx.r4.u32, 0);
  int order = 0;
  uint32_t key = 96;
  bool floats = false;
  const int32_t a96 = int32_t(REX_LOAD_D_U32(a, 96)), b96 = int32_t(REX_LOAD_D_U32(b, 96));
  if (a96 != b96) {
    order = a96 < b96 ? -1 : 1;
  } else {
    const uint32_t ka = uint32_t(REX_LOAD_D_U8(REX_LOAD_D_U32(a, 20), 272));
    const uint32_t kb = uint32_t(REX_LOAD_D_U8(REX_LOAD_D_U32(b, 20), 272));
    if (ka != kb) {
      order = ka < kb ? -1 : 1;
    } else {
      static constexpr uint32_t kUnsigned[] = {20u, 16u, 28u, 24u};
      for (const uint32_t k : kUnsigned) {
        key = k;
        const uint32_t x = REX_LOAD_D_U32(a, k), y = REX_LOAD_D_U32(b, k);
        if (x != y) {
          order = x < y ? -1 : 1;
          break;
        }
      }
      if (!order) {
        key = 224;
        const int32_t x = int32_t(REX_LOAD_D_U32(a, 224)), y = int32_t(REX_LOAD_D_U32(b, 224));
        if (x != y) {
          order = x < y ? -1 : 1;
        } else {
          floats = true;
          const double fa = REX_LOAD_D_F64ANY(a, 228), fb = REX_LOAD_D_F64ANY(b, 228);
          PPCCRRegister ab{}, ba{};
          REX_COMPARE_SINGLES(ab, fa, fb);
          if (ab.lt) {
            order = -1;
          } else {
            REX_COMPARE_SINGLES(ba, fb, fa);
            if (ba.lt) order = 1;
          }
        }
      }
    }
  }
  const uint32_t y = order < 0 ? b : a;
  ctx.r10.u64 = REX_LOAD_D_U32(y, key);
  if (floats) ctx.f13.f64 = REX_LOAD_D_F64ANY(y, 228);
  if (order < 0) {
    ctx.r3.s64 = -1;
    ctx.r4.u64 = a;
    ctx.r5.u64 = b;
  } else {
    ctx.r3.u64 = order > 0 ? 1u : 0u;
    ctx.r4.u64 = b;
    ctx.r5.u64 = a;
  }
  r12.u64 = r12.u32;
  REX_LR_WRITE(r12);
  return true;
}

}

namespace n_820E25C0 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kAssignPrefetch)) [[unlikely]] return false;
  const uint32_t fresh = ctx.r4.u32;
  if (fresh) __builtin_prefetch(::banjo::hot::Raw(base, fresh + 4u), 1, 3);
  return false;
}

}

namespace n_821AA498 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kOwnerPrefetch)) [[unlikely]] return false;
  const uint32_t old = detail::Ld32(base, ctx.r3.u32 + 8u);
  if (old && old != ctx.r4.u32) __builtin_prefetch(::banjo::hot::Raw(base, old + 4u), 1, 3);
  return false;
}

}

namespace n_821AB518 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kSweepPrefetch)) [[unlikely]] return false;
  static constexpr uint32_t kEntry[] = {4u};
  detail::PrefetchVectorFields(base, ctx.r3.u32, 2052u, 16u, kEntry, 64u);
  return false;
}

}

namespace detail {
[[gnu::always_inline]] inline void PfW(uint8_t* base, uint32_t a) {
  __builtin_prefetch(::banjo::hot::Raw(base, a), 1, 3);
}
}

namespace n_820E1188 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kReleasePrefetch)) [[unlikely]] return false;
  detail::PfW(base, ctx.r3.u32 + 4u);
  return false;
}
}

namespace n_821A1450 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kStepPrefetch)) [[unlikely]] return false;
  const uint32_t self = ctx.r3.u32;
  detail::Pf(base, self + 192u);
  detail::Pf(base, self);
  detail::Pf(base, self + 48u);
  return false;
}
}

namespace n_82239A28 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kStateApplyPrefetch)) [[unlikely]] return false;
  const uint32_t block = ctx.r3.u32;
  detail::Pf(base, block + 256u);
  detail::Pf(base, block + 320u);
  return false;
}
}

namespace n_82239650 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kStateCapturePrefetch)) [[unlikely]] return false;
  const uint32_t device = ctx.r3.u32;
  detail::Pf(base, device + 12416u);
  detail::Pf(base, device + 12608u);
  detail::Pf(base, device + 12672u);
  detail::Pf(base, device + 11776u);
  return false;
}
}

namespace n_821AEA68 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kDrawWalkPrefetch)) [[unlikely]] return false;
  const uint32_t self = ctx.r3.u32, other = ctx.r4.u32;
  detail::Pf(base, self + 192u);
  detail::Pf(base, self + 256u);
  detail::Pf(base, self + 320u);
  if (other) {
    detail::Pf(base, other + 320u);
    detail::Pf(base, other + 640u);
  }
  return false;
}
}

namespace n_822D9E48 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kDrawSetupPrefetch)) [[unlikely]] return false;
  detail::Pf(base, ctx.r3.u32 + 192u);
  if (ctx.r4.u32) detail::Pf(base, ctx.r4.u32 + 64u);
  return false;
}
}

namespace n_821AAA08 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kDrawObjectPrefetch)) [[unlikely]] return false;
  detail::Pf(base, ctx.r3.u32 + 2176u);
  return false;
}
}

namespace n_821E4C60 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kMatrixPrefetch)) [[unlikely]] return false;
  const uint32_t self = ctx.r3.u32;
  detail::Pf(base, self + 128u);
  const uint32_t target = detail::Ld32(base, self + 88u);
  if (target) {
    detail::PfW(base, target + 48u);
    detail::PfW(base, target + 111u);
    detail::Pf(base, target + 176u);
  }
  return false;
}
}

namespace n_822D94A8 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kResourcePrefetch)) [[unlikely]] return false;
  detail::Pf(base, ctx.r3.u32);
  detail::Pf(base, ~ctx.r4.u32);
  if (ctx.r5.u32) {
    detail::Pf(base, ctx.r5.u32);
    detail::Pf(base, ctx.r5.u32 + 64u);
  }
  return false;
}
}

namespace n_821B2D10 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kLookupPrefetch)) [[unlikely]] return false;
  const uint32_t self = ctx.r3.u32, kind = ctx.r4.u32 & 0xFFFFu;
  const uint32_t entries = detail::Ld32(base, self + 392u);
  if (entries) detail::Pf(base, entries + (kind == 9u ? 64u : 2u * kind));
  const uint32_t table = detail::Ld32(base, self + 384u);
  if (table) detail::Pf(base, table);
  return false;
}
}

}
