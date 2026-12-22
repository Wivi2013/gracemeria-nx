namespace banjo::hand {

enum : uint32_t {
  kMemcpy = 0,
  kMemset = 1,
  kConstants = 2,
  kFlush = 3,
  kAudioFilter = 4,
  kXAudioMix = 5,
  kValueRelease = 6,
  kChildPrefetch = 7,
  kNatives = 8
};
extern uint8_t g_state[kNatives];
uint8_t Init(uint32_t which);
[[gnu::always_inline]] inline bool On(uint32_t which) {
  const uint8_t state = g_state[which];
  if (state == 2) [[likely]] return true;
  return state == 0 && Init(which) == 2;
}

namespace detail {
[[gnu::always_inline]] inline uint32_t Load32(uint8_t* base, uint32_t a) {
  uint32_t v;
  std::memcpy(&v, ::banjo::hot::Raw(base, a), 4);
  return __builtin_bswap32(v);
}
[[gnu::always_inline]] inline void Store32(uint8_t* base, uint32_t a, uint32_t value) {
  const uint32_t v = __builtin_bswap32(value);
  std::memcpy(::banjo::hot::Raw(base, a), &v, 4);
}

constexpr uint32_t kPrefetchChildren = 12;
[[gnu::always_inline]] inline void PrefetchChildren(uint8_t* base, uint32_t list) {
  const uint32_t begin = Load32(base, list + 4);
  if (!begin) {
    return;
  }
  uint32_t n = (Load32(base, list + 8) - begin) >> 2;
  n = n < kPrefetchChildren ? n : kPrefetchChildren;
  uint32_t child[kPrefetchChildren];
  for (uint32_t i = 0; i < n; ++i) {
    child[i] = Load32(base, begin + i * 4);
    if (child[i]) {
      __builtin_prefetch(::banjo::hot::Raw(base, child[i]));
    }
  }
  for (uint32_t i = 0; i < n; ++i) {
    if (child[i]) {
      const uint32_t object = Load32(base, child[i]);
      if (object) {
        uint8_t* o = ::banjo::hot::Raw(base, object);
        __builtin_prefetch(o);
        __builtin_prefetch(o + 64);
      }
    }
  }
}
}

namespace n_92055D00 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kValueRelease) || ::banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) == 259) [[unlikely]] return false;
  const uint32_t p = ctx.r3.u32;
  if (!detail::Straight(p, 4)) [[unlikely]] return false;
  const uint32_t count = detail::Load32(base, p);
  if (count == 1) return false;
  s.Hand(kValueRelease, 0);
  const uint32_t sp = ctx.r1.u32;
  if (!s.Note(sp - 8, 4)) [[unlikely]] return true;
  detail::Store32(base, sp - 8, uint32_t(ctx.lr));
  if (!s.Note(sp - 24, 16)) [[unlikely]] return true;
  std::memset(::banjo::hot::Raw(base, sp - 24), 0, 16);
  if (!s.Note(sp - 112, 4)) [[unlikely]] return true;
  detail::Store32(base, sp - 112, sp);
  if (!s.Note(p, 4)) [[unlikely]] return true;
  ::banjo::hot::Card(base, p, 4);
  detail::Store32(base, p, count - 1);
  return true;
}
}

namespace n_9206C070 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kChildPrefetch) || ::banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) == 258) [[unlikely]] return false;
  s.Hand(kChildPrefetch, 0);
  detail::PrefetchChildren(base, ctx.r3.u32);
  if (ctx.r5.u32) {
    detail::PrefetchChildren(base, ctx.r5.u32);
  }
  return false;
}
}

namespace n_9206C9F8 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kChildPrefetch) || ::banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) == 258) [[unlikely]] return false;
  s.Hand(kChildPrefetch, 0);
  detail::PrefetchChildren(base, ctx.r3.u32);
  return false;
}
}

namespace n_920A5AB0 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return n_82C116F0::Native(ctx, base, s);
}

}

namespace n_920A9A90 {

template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  return n_82C111C0::Native(ctx, base, s);
}

}

}

namespace banjo::hand {

enum : uint32_t {
  kValueRelease = 0,
  kChildPrefetch = 1,
  kNatives = 2
};
extern uint8_t g_state[kNatives];
uint8_t Init(uint32_t which);
[[gnu::always_inline]] inline bool On(uint32_t which) {
  const uint8_t state = g_state[which];
  if (state == 2) [[likely]] return true;
  return state == 0 && Init(which) == 2;
}

namespace n_92055D00 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kValueRelease) || ::banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) == 82) [[unlikely]] return false;
  const uint32_t p = ctx.r3.u32;
  if (!detail::Straight(p, 4)) [[unlikely]] return false;
  const uint32_t count = detail::Load32(base, p);
  if (count == 1) return false;
  s.Hand(kValueRelease, 0);
  const uint32_t sp = ctx.r1.u32;
  if (!s.Note(sp - 8, 4)) [[unlikely]] return true;
  detail::Store32(base, sp - 8, uint32_t(ctx.lr));
  if (!s.Note(sp - 24, 16)) [[unlikely]] return true;
  std::memset(::banjo::hot::Raw(base, sp - 24), 0, 16);
  if (!s.Note(sp - 112, 4)) [[unlikely]] return true;
  detail::Store32(base, sp - 112, sp);
  if (!s.Note(p, 4)) [[unlikely]] return true;
  ::banjo::hot::Card(base, p, 4);
  detail::Store32(base, p, count - 1);
  return true;
}
}

namespace n_9206C070 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kChildPrefetch) || ::banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) == 81) [[unlikely]] return false;
  s.Hand(kChildPrefetch, 0);
  detail::PrefetchChildren(base, ctx.r3.u32);
  if (ctx.r5.u32) {
    detail::PrefetchChildren(base, ctx.r5.u32);
  }
  return false;
}
}

namespace n_9206C9F8 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kChildPrefetch) || ::banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) == 81) [[unlikely]] return false;
  s.Hand(kChildPrefetch, 0);
  detail::PrefetchChildren(base, ctx.r3.u32);
  return false;
}
}

}
