#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>

#include <rex/graphics/xenos.h>
#include <rex/memory/utils.h>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace banjo::records {

namespace pm4 = rex::graphics::xenos;

inline constexpr uint32_t kMagic = 0x424A4E44u;
inline constexpr uint32_t kRecordHeader = 6;
inline constexpr uint32_t kPad = 0xFFFFFFFFu;
enum Op : uint32_t { kRun = 1, kRunSingle = 2, kType1 = 3, kType3 = 4, kType3Ref = 5 };
inline constexpr uint32_t kMaxRegion = 0x4000;
inline constexpr uint32_t kClearBegin = 0x424A434Cu, kClearEnd = 0x424A4345u;
inline constexpr uint32_t kResolveBegin = 0x424A5253u, kResolveEnd = 0x424A5245u;

inline bool ByReference(uint32_t opcode) {
  switch (opcode) {
    case pm4::PM4_SET_BIN_MASK_LO:
    case pm4::PM4_SET_BIN_MASK_HI:
    case pm4::PM4_SET_BIN_SELECT_LO:
    case pm4::PM4_SET_BIN_SELECT_HI:
    case pm4::PM4_SET_BIN_MASK:
    case pm4::PM4_SET_BIN_SELECT:
      return true;
    default:
      return false;
  }
}

inline void SwapWords(uint32_t* dst, const uint8_t* src, uint32_t n) {
  uint32_t i = 0;
#if defined(__aarch64__)
  for (; i + 4 <= n; i += 4)
    vst1q_u8(reinterpret_cast<uint8_t*>(dst + i), vrev32q_u8(vld1q_u8(src + size_t(i) * 4)));
#endif
  for (; i < n; ++i) {
    uint32_t w;
    std::memcpy(&w, src + size_t(i) * 4, 4);
    dst[i] = __builtin_bswap32(w);
  }
}

enum class Kind : uint8_t { kCopy, kRef, kNop, kBarrier, kPartial, kOurs };

inline std::atomic<bool> g_barriers_in_records{false};

inline Kind Classify(const uint8_t* src, uint32_t i, uint32_t words, uint32_t& size) {
  const uint32_t h = rex::memory::load_and_swap<uint32_t>(src + size_t(i) * 4);
  const uint32_t type = h >> 30;
  if (type == 2 || h == 0) {
    size = 1;
    return Kind::kCopy;
  }
  size = type == 1 ? 3u : ((h >> 16) & 0x3FFF) + 2;
  if (i + size > words) return Kind::kPartial;
  if (type != 3) return Kind::kCopy;
  const uint32_t opcode = (h >> 8) & 0x7F;
  if (opcode == pm4::PM4_INDIRECT_BUFFER || opcode == pm4::PM4_INDIRECT_BUFFER_PFD || opcode == pm4::PM4_WAIT_REG_MEM)
    return g_barriers_in_records.load(std::memory_order_relaxed) ? Kind::kCopy : Kind::kBarrier;
  if (ByReference(opcode)) return Kind::kRef;
  if (opcode == pm4::PM4_NOP) {
    const uint32_t first = size >= 2 ? rex::memory::load_and_swap<uint32_t>(src + size_t(i + 1) * 4) : 0;
    if (first == kMagic) return Kind::kOurs;
    if (first == kClearBegin || first == kClearEnd || first == kResolveBegin || first == kResolveEnd) return Kind::kCopy;
    return Kind::kNop;
  }
  return Kind::kCopy;
}

inline uint32_t* Emit(const uint8_t* src, uint32_t physical, uint32_t i, uint32_t size, Kind kind, uint32_t* out) {
  const uint8_t* const hp = src + size_t(i) * 4;
  const uint32_t h = rex::memory::load_and_swap<uint32_t>(hp);
  const uint32_t type = h >> 30;
  if (type == 2 || h == 0 || kind == Kind::kNop) return out;
  if (type == 0) {
    const uint32_t count = size - 1;
    *out++ = ((h >> 15) & 1 ? kRunSingle : kRun) | (count << 8);
    *out++ = h & 0x7FFF;
    SwapWords(out, hp + 4, count);
    return out + count;
  }
  if (type == 1) {
    *out++ = kType1;
    *out++ = h;
    SwapWords(out, hp + 4, 2);
    return out + 2;
  }
  const uint32_t count = size - 1;
  if (kind == Kind::kRef) {
    *out++ = kType3Ref | (count << 8);
    *out++ = h;
    *out++ = physical + i * 4;
    return out;
  }
  *out++ = kType3 | (count << 8);
  *out++ = h;
  *out++ = (physical + i * 4) & 0x1FFFFFFFu;
  std::memcpy(out, hp + 4, size_t(count) * 4);
  return out + count;
}

inline bool MayStartAt(uint32_t at, Kind kind) {
  return at >= 3 || kind == Kind::kCopy || (at == 2 && (kind == Kind::kRef || kind == Kind::kNop));
}

inline uint32_t DecodePiece(const uint8_t* src, uint32_t physical, uint32_t words, uint32_t begin, uint32_t*& out) {
  uint32_t j = begin;
  while (j < words) {
    uint32_t size = 0;
    const Kind kind = Classify(src, j, words, size);
    if (kind == Kind::kBarrier || kind == Kind::kPartial || kind == Kind::kOurs) break;
    if (!MayStartAt(j - begin, kind)) break;
    if (j + size - begin > kMaxRegion) break;
    out = Emit(src, physical, j, size, kind, out);
    j += size;
  }
  return j;
}

inline bool SamePiece(const uint8_t* src, uint32_t words, const uint32_t* ops, size_t size) {
  size_t o = 0;
  for (uint32_t p = 0; p < words;) {
    uint32_t n = 0;
    const Kind kind = Classify(src, p, words, n);
    if (kind == Kind::kBarrier || kind == Kind::kPartial || kind == Kind::kOurs) return false;
    const uint8_t* const hp = src + size_t(p) * 4;
    const uint32_t h = rex::memory::load_and_swap<uint32_t>(hp);
    p += n;
    if ((h >> 30) == 2 || h == 0 || kind == Kind::kNop) continue;
    if (o >= size) return false;
    const uint32_t tag = ops[o], op = tag & 0xFF, count = tag >> 8;
    if ((h >> 30) == 0) {
      if (op != (((h >> 15) & 1) ? kRunSingle : kRun) || count != n - 1 || ops[o + 1] != (h & 0x7FFF)) return false;
      for (uint32_t i = 0; i < count; ++i)
        if (ops[o + 2 + i] != rex::memory::load_and_swap<uint32_t>(hp + 4 + 4 * i)) return false;
      o += 2 + count;
    } else if ((h >> 30) == 1) {
      if (op != kType1 || ops[o + 1] != h || ops[o + 2] != rex::memory::load_and_swap<uint32_t>(hp + 4) ||
          ops[o + 3] != rex::memory::load_and_swap<uint32_t>(hp + 8))
        return false;
      o += 4;
    } else if (kind == Kind::kRef) {
      if (op != kType3Ref || count != n - 1 || ops[o + 1] != h) return false;
      o += 3;
    } else {
      if (op != kType3 || count != n - 1 || ops[o + 1] != h || std::memcmp(&ops[o + 3], hp + 4, size_t(count) * 4) != 0)
        return false;
      o += 3 + count;
    }
  }
  return o == size;
}

struct RecordOps {
  uint32_t* begin = nullptr;
  uint32_t* cur = nullptr;
  uint32_t* end = nullptr;
};
inline constexpr uint32_t kStagingWords = 0x10000;
inline constexpr uint32_t kBlockRoom = 0x1200;

[[gnu::always_inline]] inline uint32_t* EmitRun(uint32_t* out, uint32_t reg, const uint8_t* guest, uint32_t count) {
  out[0] = kRun | (count << 8);
  out[1] = reg;
  SwapWords(out + 2, guest, count);
  return out + 2 + count;
}
[[gnu::always_inline]] inline uint32_t* EmitType3(uint32_t* out, uint32_t header, uint32_t physical,
                                                  const uint32_t* host, uint32_t count) {
  out[0] = kType3 | (count << 8);
  out[1] = header;
  out[2] = physical & 0x1FFFFFFFu;
  for (uint32_t i = 0; i < count; ++i) out[3 + i] = __builtin_bswap32(host[i]);
  return out + 3 + count;
}
[[gnu::always_inline]] inline uint32_t* EmitRef(uint32_t* out, uint32_t header, uint32_t physical) {
  out[0] = kType3Ref | ((((header >> 16) & 0x3FFF) + 1) << 8);
  out[1] = header;
  out[2] = physical;
  return out + 3;
}

}
