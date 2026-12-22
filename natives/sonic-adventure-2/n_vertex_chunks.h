#pragma once

#include <atomic>
#include <climits>
#include <cmath>

#include <rex/logging.h>

#include "../sa2_hot_common.h"

namespace sa2::hot::vertex_chunks {

constexpr uint32_t kMatrixPointer = 0x839C07DCu;
constexpr uint32_t kFlagsWord = 0x8389F71Cu;
constexpr uint32_t kWeightScale = 0x820EABD0u;
constexpr uint32_t kMaxChunks = 1u << 16;

enum Reason : uint8_t { kOk, kNoTransformSkinned, kOverlap, kRange, kLong, kReasons };

struct Plan {
  Reason why = kRange;
  bool fp = false;
  bool flags = false;
  uint32_t lo = 0, hi = 0;
};

inline Plan Scan(const uint8_t* base, const PPCContext& c, bool normals) {
  Plan p;
  const uint32_t list = c.r3.u32, out_base = c.r4.u32;
  const bool transform = c.r5.u32 != 0;
  uint32_t at = list;
  uint64_t lo = UINT64_MAX, hi = 0, list_end = uint64_t(list) + 4;
  const auto writes = [&](uint64_t a, uint64_t b) {
    if (b > 0x100000000ull || PhysOff(uint32_t(a)) != PhysOff(uint32_t(b - 1))) return false;
    lo = std::min(lo, a);
    hi = std::max(hi, b);
    return true;
  };
  bool skinned = false;
  for (uint32_t n = 0;; ++n) {
    if (n > kMaxChunks) {
      p.why = kLong;
      return p;
    }
    if (uint64_t(at) + 8 > 0x100000000ull || PhysOff(at) != PhysOff(at + 7)) return p;
    const uint32_t h = Ld32(base, at);
    if ((h & 0xFF) == 255) {
      list_end = std::max(list_end, uint64_t(at) + 4);
      break;
    }
    const uint32_t len = h >> 16, type = h & 0xFF;
    const uint32_t w = Ld32(base, at + 4);
    const uint32_t count = w >> 16;
    const uint32_t first = ((w & 0xFFFF) << 5) + out_base;
    const uint64_t next = uint64_t(at) + 4 + uint64_t(len) * 4;
    if (type == 41 || type == 42 || type == 44 || type == 35) {
      if (type == 42 || type == 35) p.flags = true;
      if (count) {
        const uint32_t stride = type == 41 ? 24 : type == 35 ? 16 : 28;
        const uint64_t in_end = uint64_t(at) + 8 + uint64_t(count) * stride;
        if (in_end > 0x100000000ull || PhysOff(at) != PhysOff(uint32_t(in_end - 1))) return p;
        list_end = std::max(list_end, in_end);
        if (type == 44) {
          if (!transform) {
            p.why = kNoTransformSkinned;
            return p;
          }
          skinned = true;
          p.fp = true;
          const uint32_t mode = (h >> 8) & 0x7F;
          const uint32_t bytes = normals ? (mode == 2 ? 28 : 24) : 12;
          if (mode <= 2) {
            for (uint32_t i = 0; i < count; ++i) {
              const uint32_t ww = Ld32(base, at + 8 + i * 28 + 24);
              const uint64_t rec = uint64_t(first) + uint64_t(ww & 0xFFFF) * 32;
              if (uint64_t(first) + 0 > 0xFFFFFFFFull || !writes(rec & 0xFFFFFFFFull, (rec & 0xFFFFFFFFull) + bytes))
                return p;
              if (rec > 0xFFFFFFFFull) return p;
            }
          }
        } else {
          const uint32_t bytes = (normals || type == 35) ? 28 : 12;
          if (!writes(first, uint64_t(first) + uint64_t(count - 1) * 32 + bytes)) return p;
          if (transform || (normals && type == 42)) p.fp = true;
        }
      }
    }
    if (next + 4 > 0x100000000ull) return p;
    list_end = std::max(list_end, next + 4);
    at = uint32_t(next);
  }
  if (hi > lo) {
    if (hi - lo > (1u << 24)) return p;
    const auto overlaps = [&](uint64_t a, uint64_t b) { return a < hi && lo < b; };
    if (overlaps(list, list_end) || overlaps(kFlagsWord, uint64_t(kFlagsWord) + 4) ||
        (skinned && overlaps(kWeightScale, uint64_t(kWeightScale) + 4)) ||
        overlaps(kMatrixPointer, uint64_t(kMatrixPointer) + 4)) {
      p.why = kOverlap;
      return p;
    }
    if (transform) {
      const uint32_t m = Ld32(base, kMatrixPointer);
      if (uint64_t(m) + 48 > 0x100000000ull || PhysOff(m) != PhysOff(m + 47)) return p;
      if (overlaps(m, uint64_t(m) + 48)) {
        p.why = kOverlap;
        return p;
      }
    }
    p.lo = uint32_t(lo);
    p.hi = uint32_t(hi);
  }
  p.why = kOk;
  return p;
}

inline double LdF(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  v = __builtin_bswap32(v);
  float f;
  std::memcpy(&f, &v, 4);
  return double(f);
}
inline void StF(uint8_t* p, double d) {
  const float f = float(d);
  uint32_t v;
  std::memcpy(&v, &f, 4);
  v = __builtin_bswap32(v);
  std::memcpy(p, &v, 4);
}
inline uint32_t Ld32p(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return __builtin_bswap32(v);
}
inline void St32(uint8_t* p, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(p, &v, 4);
}
inline double R(double d) { return double(float(d)); }

struct Matrix {
  double m[12];
};
inline Matrix LoadMatrix(const uint8_t* base) {
  Matrix M;
  const uint8_t* p = Raw(base, Ld32(base, kMatrixPointer));
  for (int i = 0; i < 12; ++i) M.m[i] = LdF(p + i * 4);
  return M;
}

struct V3 {
  double x, y, z;
};

inline V3 CalcPoint(const Matrix& M, const uint8_t* in, bool point) {
  const double* m = M.m;
  const double z = LdF(in + 8), y = LdF(in + 4), x = LdF(in + 0);
  const double f8 = R(m[2] * z);
  const double f6 = R(m[5] * y);
  const double f5 = R(m[9] * y);
  const double f9 = R(std::fma(m[1], y, f8));
  const double f8b = R(std::fma(m[4], x, f6));
  const double f7 = R(std::fma(m[8], x, f5));
  double f0 = R(std::fma(m[0], x, f9));
  double f13 = R(std::fma(m[6], z, f8b));
  double f12 = R(std::fma(m[10], z, f7));
  if (point) {
    f0 = R(m[3] + f0);
    f13 = R(m[7] + f13);
    f12 = R(m[11] + f12);
  }
  return {f0, f13, f12};
}
inline void Store(uint8_t* p, const V3& v) {
  StF(p + 0, v.x);
  StF(p + 4, v.y);
  StF(p + 8, v.z);
}

inline uint32_t FctidzLow(double d) {
  const int64_t v = std::isnan(d) ? int64_t(0x8000000000000000ULL)
                    : (d > double(LLONG_MAX)) ? LLONG_MAX
                                              : simde_mm_cvttsd_si64(simde_mm_load_sd(&d));
  return uint32_t(uint64_t(v));
}

inline std::atomic<uint32_t> g_declined[2][kReasons];
inline std::atomic<uint32_t> g_handled[2];
inline void NoteDecline(bool normals, Reason why) {
  const uint32_t n = g_declined[normals][why].fetch_add(1, std::memory_order_relaxed) + 1;
  uint32_t total = 0;
  for (int r = 1; r < kReasons; ++r) total += g_declined[normals][r].load(std::memory_order_relaxed);
  if (total == 1 || total == 1024 || total == 65536 || total == (1u << 20)) [[unlikely]]
    REXLOG_INFO("[hot] {}: {} lists declined (skinned without the transform flag {}, overlaps {}, ranges {}, long {}), "
                "{} done natively",
                normals ? "sub_8214CF10" : "sub_8214D0F8", total,
                g_declined[normals][kNoTransformSkinned].load(std::memory_order_relaxed),
                g_declined[normals][kOverlap].load(std::memory_order_relaxed),
                g_declined[normals][kRange].load(std::memory_order_relaxed),
                g_declined[normals][kLong].load(std::memory_order_relaxed),
                g_handled[normals].load(std::memory_order_relaxed));
  (void)n;
}

inline bool Run(PPCContext& ctx, uint8_t* base, bool normals) {
  const Plan p = Scan(base, ctx, normals);
  if (p.why != kOk) {
    NoteDecline(normals, p.why);
    return false;
  }
  g_handled[normals].store(g_handled[normals].load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  const bool transform = ctx.r5.u32 != 0;
  Matrix M{};
  if (transform && p.hi > p.lo) M = LoadMatrix(base);
  double scale = 0;
  bool scale_read = false;
  uint32_t flags = 0;
  bool flags_read = false;
  if (p.fp) ctx.fpscr.disableFlushMode();
  const uint32_t out_base = ctx.r4.u32;
  uint32_t at = ctx.r3.u32;
  for (;;) {
    const uint32_t h = Ld32(base, at);
    if ((h & 0xFF) == 255) break;
    const uint32_t len = h >> 16, type = h & 0xFF;
    const uint32_t w = Ld32(base, at + 4);
    const uint32_t count = w >> 16;
    const uint32_t first = ((w & 0xFFFF) << 5) + out_base;
    if (type == 42 || type == 35) {
      if (!flags_read) {
        flags = Ld32(base, kFlagsWord);
        flags_read = true;
      }
      flags |= type == 42 ? 2 : 3;
      St32(Raw(base, kFlagsWord), flags);
    }
    const uint8_t* in = Raw(base, at + 8);
    if ((type == 41 || type == 42) && count) {
      const uint32_t stride = type == 41 ? 24 : 28;
      uint8_t* o = Raw(base, first);
      for (uint32_t i = 0; i < count; ++i, in += stride, o += 32) {
        if (transform) {
          Store(o, CalcPoint(M, in, true));
          if (normals) Store(o + 12, CalcPoint(M, in + 12, false));
        } else {
          std::memcpy(o, in, normals ? 24 : 12);
        }
        if (normals) St32(o + 24, type == 41 ? 0xFFFFFFFFu : FctidzLow(LdF(in + 24)));
      }
    } else if (type == 35 && count) {
      uint8_t* o = Raw(base, first);
      for (uint32_t i = 0; i < count; ++i, in += 16, o += 32) {
        if (transform) {
          Store(o, CalcPoint(M, in, true));
        } else {
          std::memcpy(o, in, 12);
        }
        St32(o + 24, Ld32p(in + 12));
      }
    } else if (type == 44 && count) {
      if (!scale_read) {
        scale = LdF(Raw(base, kWeightScale));
        scale_read = true;
      }
      const uint32_t mode = (h >> 8) & 0x7F;
      for (uint32_t i = 0; i < count; ++i, in += 28) {
        const V3 v = CalcPoint(M, in, true);
        V3 n{};
        if (normals) n = CalcPoint(M, in + 12, false);
        const uint32_t ww = Ld32p(in + 24);
        const double wt = R(double(int64_t(ww >> 16)) * scale);
        const V3 wv{R(v.x * wt), R(v.y * wt), R(v.z * wt)};
        uint8_t* rec = Raw(base, first + (ww & 0xFFFF) * 32);
        if (mode == 0) {
          Store(rec, wv);
          if (normals) Store(rec + 12, {R(n.x * wt), R(n.y * wt), R(n.z * wt)});
        } else if (mode == 1 || mode == 2) {
          const double rx = LdF(rec), ry = LdF(rec + 4), rz = LdF(rec + 8);
          Store(rec, {R(rx + wv.x), R(ry + wv.y), R(rz + wv.z)});
          if (normals) {
            const V3 wn{R(n.x * wt), R(n.y * wt), R(n.z * wt)};
            const double nx = LdF(rec + 12), ny = LdF(rec + 16), nz = LdF(rec + 20);
            Store(rec + 12, {R(nx + wn.x), R(ny + wn.y), R(nz + wn.z)});
            if (mode == 2) St32(rec + 24, 0xFFFFFFFFu);
          }
        }
      }
    }
    at = at + 4 + len * 4;
  }
  if (p.hi > p.lo) Card(base, p.lo, p.hi - p.lo);
  if (flags_read) Card(base, kFlagsWord, 4);
  ctx.r3.u64 = 0;
  return true;
}

inline void WritesOf(const PPCContext& c, const uint8_t* base, Writes& w, bool normals) {
  const Plan p = Scan(base, c, normals);
  if (p.why != kOk) return;
  if (p.hi > p.lo) w.Add(p.lo, p.hi - p.lo);
  if (p.flags) w.Add(kFlagsWord, 4);
}

}

namespace sa2::hot::n_vn_points_normals {
inline bool Native(PPCContext& ctx, uint8_t* base) { return vertex_chunks::Run(ctx, base, true); }
inline void Writes(const PPCContext& c, const uint8_t* base, sa2::hot::Writes& w) {
  vertex_chunks::WritesOf(c, base, w, true);
}
}

namespace sa2::hot::n_vn_points {
inline bool Native(PPCContext& ctx, uint8_t* base) { return vertex_chunks::Run(ctx, base, false); }
inline void Writes(const PPCContext& c, const uint8_t* base, sa2::hot::Writes& w) {
  vertex_chunks::WritesOf(c, base, w, false);
}
}
