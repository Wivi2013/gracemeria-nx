#include <algorithm>
#include <atomic>
#include <bit>
#include <cstring>
#include <mutex>
#include <unordered_set>
#include <chrono>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/runtime.h>

#include <rex/hook.h>

#include "renut_engine/gpu/banjo_renut_select.h"
#include <rex/types.h>

#include "renut_engine/gpu/guest/command_buffers.h"
#include "renut_engine/gpu/render/draw.h"
#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/d3d/d3d_native.h"
#include "renut_engine/gpu/d3d/game_tables.h"
#include "renut_engine/gpu/guest/guest_memory.h"
#include "renut_engine/gpu/guest/guest_records.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/backend/queued.h"
#include "renut_engine/gpu/guest/callbacks.h"
#include "renut_engine/gpu/guest/resources.h"
#include "renut_engine/gpu/render/surfaces.h"
#include "renut_engine/gpu/render/textures.h"
#include "renut_engine/gpu/render/resolved_va_table.h"
#include "renut_engine/gpu/backend/video.h"

using namespace renut::gpu;

REX_IMPORT(__imp__sub_821D8038, GameXMemFree, void(u32, u32));
REX_IMPORT(__imp__MmAllocatePhysicalMemoryEx, MmAllocatePhysicalMemoryEx,
           u32(u32, u32, u32, u32, u32, u32));
REX_IMPORT(__imp__MmFreePhysicalMemory, MmFreePhysicalMemory, void(u32, u32));

REXCVAR_DEFINE_BOOL(ilomilo_physical_census, false, "Nuts&Bolts/Debug",
                    "Diagnostic: every 10 s, the D3D physical allocations still live, by size and the game's caller "
                    "(a leak's caller grows)");

namespace {

namespace census {
std::mutex g_mutex;
std::unordered_map<u32, std::pair<u32, u32>> g_live;
std::map<std::pair<u32, u32>, std::pair<int64_t, uint64_t>> g_by;
int64_t g_next_ms = 0;

void Add(u32 va, u32 size) {
  const auto *ctx = rex::runtime::current_ppc_context();
  const u32 caller = ctx ? u32(ctx->lr) : 0u;
  const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now().time_since_epoch()).count();
  std::lock_guard lock(g_mutex);
  g_live[va] = {size, caller};
  auto &group = g_by[{size, caller}];
  ++group.first;
  ++group.second;
  if (now < g_next_ms)
    return;
  g_next_ms = now + 10000;
  std::vector<std::pair<std::pair<u32, u32>, std::pair<int64_t, uint64_t>>> groups(g_by.begin(), g_by.end());
  std::sort(groups.begin(), groups.end(), [](const auto &a, const auto &b) {
    return int64_t(a.first.first) * a.second.first > int64_t(b.first.first) * b.second.first;
  });
  uint64_t total = 0;
  for (const auto &[va_, item] : g_live)
    total += item.first;
  std::string line;
  for (size_t i = 0; i < groups.size() && i < 8; ++i)
    line += fmt::format("{}{} B from {:08X}: {} live ({} made)", i ? "; " : "", groups[i].first.first,
                        groups[i].first.second, groups[i].second.first, groups[i].second.second);
  RGPU_INFO("[physical census] {} live, {:.1f} MB: {}", g_live.size(), total / 1048576.0, line);
}

void Remove(u32 va) {
  std::lock_guard lock(g_mutex);
  const auto it = g_live.find(va);
  if (it == g_live.end())
    return;
  --g_by[it->second].first;
  g_live.erase(it);
}
}

constexpr u32 kAllocPhysical = 0xB1800000u;
constexpr u32 kAllocHeader = 0x24800000u;

std::mutex g_owned_mutex;
std::unordered_set<u32> g_owned_headers;

u32 AllocHeader(u32 size) {
  void *host = records::AllocRaw(size);
  if (!host)
    return 0;
  std::memset(host, 0, size);
  const u32 va = REX_KERNEL_MEMORY()->HostToGuestVirtual(host);
  std::lock_guard lock(g_owned_mutex);
  if (g_owned_headers.insert(va).second)
    records::MarkOwned(va, true);
  return va;
}

bool OwnsHeader(u32 va) {
  if (const int fast = records::OwnedFast(va); fast >= 0)
    return fast != 0;
  std::lock_guard lock(g_owned_mutex);
  return g_owned_headers.count(va) != 0;
}

void FreeHeader(u32 va) {
  {
    std::lock_guard lock(g_owned_mutex);
    if (!g_owned_headers.erase(va))
      return;
    records::MarkOwned(va, false);
  }
  records::FreeRaw(GuestPtr<void>(va));
}

constexpr u32 kGameNoLargePagesVa = 0x826EB800;

u32 AllocPhysical(u32 size, u32 attributes) {
  static constexpr u32 kAlignment[16] = {4,    4,    4,     8,     16,    32,     64,     128,
                                         256,  512,  0x400, 0x800, 0x1000, 0x2000, 0x4000, 0x8000};
  static constexpr u32 kProtect[4] = {0x20000404, 0x204, 4, 0x404};
  if (!size)
    return 0;
  u32 protect = kProtect[(attributes >> 28) & 3];
  if (const auto *no_large_pages = GuestPtr<const be_u32>(kGameNoLargePagesVa); u32(*no_large_pages))
    protect &= ~0x20000000u;
  const u32 va = MmAllocatePhysicalMemoryEx(0, size, protect, 0, ~0u, kAlignment[(attributes >> 24) & 0xF]);
  if (!va)
    RGPU_ERROR("D3D: {} bytes of physical memory not available", size);
  else if (REXCVAR_GET(ilomilo_physical_census))
    census::Add(va, size);
  return va;
}

void FreePhysical(u32 va) {
  if (va && REXCVAR_GET(ilomilo_physical_census))
    census::Remove(va);
  if (va)
    MmFreePhysicalMemory(0, va);
}


u16 FormatTableEntry(u32 format) {
  const auto *table = GuestPtr<const be_u16>(gracemeria_format_table_address);
  return table ? u16(table[format & 0x3F]) : 0;
}

u32 FormatBitsPerPixel(u32 format) {
  return FormatTableEntry(format) & 0xFF;
}

constexpr u32 kHiZOwnerVa = 0x829372F0;

u32 LoadU32(u32 va) {
  const auto *p = GuestPtr<const be_u32>(va);
  return p ? u32(*p) : 0;
}

void StoreU32(u32 va, u32 value) {
  if (auto *p = GuestPtr<be_u32>(va))
    *p = value;
}

u32 AtomicAddGuest(u32 va, u32 delta) {
  auto *p = GuestPtr<u32>(va);
  if (!p)
    return 0;
  std::atomic_ref<u32> word(*p);
  u32 raw = word.load(std::memory_order_relaxed);
  for (;;) {
    const u32 old = __builtin_bswap32(raw);
    if (word.compare_exchange_weak(raw, __builtin_bswap32(old + delta),
                                   std::memory_order_acq_rel))
      return old;
  }
}

constexpr u32 kEdramTiles = 0x1800;
constexpr u32 kEdramWords = kEdramTiles / 32;

struct Edram {
  std::mutex mutex;
  u32 free_tiles = kEdramTiles;
  u32 bits[kEdramWords + 1] = {};
  Edram() { bits[kEdramWords] = 0x55555555u; }
};

Edram &EdramState() {
  static Edram edram;
  return edram;
}

u32 Shr(u32 value, u32 shift) {
  return shift >= 32 ? 0 : value >> shift;
}

void MarkBits(Edram &edram, u32 first, u32 end, bool set) {
  const u32 first_word = first >> 5, last_word = end >> 5;
  const u32 first_bit = first & 31, end_bit = end & 31;
  u32 *p = edram.bits + first_word;
  u32 *const last = edram.bits + last_word;
  if (set) {
    if (first_word == last_word) {
      *p |= Shr(~0u, first_bit) & ~Shr(~0u, end_bit);
      return;
    }
    *p++ |= Shr(~0u, first_bit);
    while (p < last)
      *p++ = ~0u;
    *p |= ~Shr(~0u, end_bit);
  } else {
    if (first_word == last_word) {
      *p &= ~(Shr(~0u, first_bit) & ~Shr(~0u, end_bit));
      return;
    }
    *p++ &= ~Shr(~0u, first_bit);
    while (p < last)
      *p++ = 0;
    *p &= Shr(~0u, end_bit);
  }
}

u32 CountLeadingZeros(u32 v) {
  return v ? u32(__builtin_clz(v)) : 32;
}

i32 AllocateEdram(u32 tiles) {
  Edram &edram = EdramState();
  std::lock_guard lock(edram.mutex);
  if (tiles > edram.free_tiles)
    return -1;
  const u32 *const words = edram.bits;
  const u32 *const sentinel = edram.bits + kEdramWords;
  u32 cursor = 0, best_start = 0, best_length = ~0u;
  for (;;) {
    const u32 *w = words + (cursor >> 5);
    if (w == sentinel)
      break;
    u32 word = *w;
    u32 free_bit = CountLeadingZeros(Shr(~0u, cursor & 31) & ~word);
    if (free_bit == 32) {
      do {
        ++w;
        word = *w;
      } while (word == ~0u);
      if (w == sentinel)
        break;
      free_bit = CountLeadingZeros(~word);
    }
    const u32 *end_word = w;
    u32 end_bit = CountLeadingZeros(Shr(~0u, free_bit) & word);
    if (end_bit == 32) {
      ++end_word;
      while (*end_word == 0)
        ++end_word;
      end_bit = end_word == sentinel ? 0 : CountLeadingZeros(*end_word);
    }
    const u32 start = u32(w - words) * 32 + free_bit;
    const u32 length = u32(end_word - words) * 32 - start + end_bit;
    if (!length)
      break;
    if (length >= tiles && length < best_length) {
      best_start = start;
      best_length = length;
    }
    cursor = start + length;
  }
  if (best_length == ~0u)
    return -1;
  edram.free_tiles -= tiles;
  MarkBits(edram, best_start, best_start + tiles, true);
  return i32(best_start);
}

void FreeEdram(u32 base, u32 tiles) {
  Edram &edram = EdramState();
  std::lock_guard lock(edram.mutex);
  edram.free_tiles += tiles;
  MarkBits(edram, base, base + tiles, false);
}

struct SurfaceRecord {
  d3d::Surface x360;

  RecordKind kind = RecordKind::Surface;
  u32 self_va = 0;
};

u32 EdramTileCount(u32 width, u32 height, u32 format, u32 multisample) {
  const u32 f = format & 0x3F;
  u32 w = width, h = height;
  if (i32(multisample) >= 1)
    h = 2 * height;
  if (multisample == 2)
    w = 2 * width;
  const u32 units = (f == 21 || f == 32 || f == 37) ? 8 : 4;
  return ((h + 15) & ~15u) * 80 * ((w + 79) / 80) * units / 0x1400;
}

void SetSurfaceHeader(u32 width, u32 height, u32 format, u32 multisample, u32 parameters_va,
                      be_u32 *s, u32 &edram_tiles, u32 &hiz_size) {
  u32 f = format & 0x3F;
  const bool depth = f == 22 || f == 23;
  if (f == 54)
    f = 7;
  s[1] = 1u;
  s[0] = 4u;
  s[5] = 0xFFFF0000u;
  i32 hiz_base = -1;
  const u32 tiles = EdramTileCount(width, height, format, multisample);
  hiz_size = 0;
  if (depth) {
    u32 w = width, h = height;
    if (i32(multisample) >= 1)
      h = 2 * height;
    if (multisample == 2)
      w = 2 * width;
    hiz_size = (((w + 31) >> 5) * ((h + 15) >> 4)) & 0x7FFFFF;
  }
  const auto *parameters = GuestPtr<const be_u32>(parameters_va);
  u32 base = 0, color_exp_bias = 0;
  if (parameters) {
    base = parameters[0];
    hiz_base = i32(u32(parameters[1]));
    color_exp_bias = parameters[2];
  } else if (depth && !LoadU32(kHiZOwnerVa)) {
    hiz_base = 0;
  }
  u32 pitch_tiles, pitch;
  if (multisample == 0 || multisample == 1) {
    pitch_tiles = 80 * ((width + 79) / 80);
    pitch = (width + 31) & ~31u;
  } else {
    pitch_tiles = 40 * ((width + 39) / 40);
    pitch = (width + 15) & ~15u;
  }
  s[10] = format;
  u32 size = ((width - 1) << 18) | (u32(s[9]) & 7);
  size = native::Insert(size, height - 1, 3, 15);
  s[9] = size;
  s[6] = (((pitch << 2) | (multisample & 3)) << 16) | (pitch_tiles & 0x3FFF);
  u32 format_flags = native::Extract(FormatTableEntry(f), 8, 4);
  if (depth) {
    s[7] = ((format_flags & 1) << 16) | (base & 0xFFF);
    if (hiz_base == -1) {
      s[8] = 0u;
    } else {
      u32 hiz_flag;
      if (parameters && u32(parameters[3]))
        hiz_flag = u32(parameters[3]) - 1;
      else
        hiz_flag = f != 22 ? 1 : 0;
      s[8] = (((hiz_flag & 1) | (u32(hiz_base) << 13)) << 4) | 1;
    }
  } else {
    if (!format_flags && !(format & 0x20000) && (format & 0x600) == 0x600 &&
        (format & 0x1800) == 0x1800 && (format & 0x6000) == 0x6000 && !(format & 0x18000))
      format_flags = 1;
    format_flags = native::Insert(format_flags, color_exp_bias, 4, 6);
    s[7] = ((format_flags & 0x3FF) << 16) | (base & 0xFFF);
  }
  s[11] = tiles * 0x1400;
  edram_tiles = tiles;
}

}

namespace renut::gpu::native {

u32 CreateSurface(u32 width, u32 height, u32 format, u32 multisample, u32 parameters_va) {
  auto *record = CreateRecord<SurfaceRecord>(RecordKind::Surface);
  if (!record)
    return 0;
  auto *s = reinterpret_cast<be_u32 *>(&record->x360);
  u32 tiles = 0, hiz_size = 0;
  SetSurfaceHeader(width, height, format, multisample, parameters_va, s, tiles, hiz_size);
  s[0] = u32(s[0]) | kCommonD3DCreated;
  if (!parameters_va) {
    const u32 f = u32(s[10]) & 0x3F;
    const bool depth = f == 22 || f == 23;
    const i32 base = AllocateEdram(tiles);
    if (base < 0) {
      DestroyRecord(record);
      return 0;
    }
    if (u32(base) + tiles > 0x800) {
      FreeEdram(u32(base), tiles);
      DestroyRecord(record);
      return 0;
    }
    s[0] = u32(s[0]) | 0x80000000u;
    s[7] = Insert(s[7], u32(base), 0, 12);
    if (depth && !LoadU32(kHiZOwnerVa)) {
      StoreU32(kHiZOwnerVa, 1);
      s[8] = u32(s[8]) & 0x1FFFF;
    }
  }
  return record->self_va;
}

}

namespace {

void BlockSize(u32 format, u32 &width, u32 &height) {
  const u32 f = format;
  if (f <= 0x2C) {
    if (f == 0x2C) {
      width = 4, height = 1;
    } else if (f < 0xB) {
      width = height = 1;
    } else if (f <= 0xC) {
      width = 2, height = 1;
    } else if (f <= 0x11) {
      width = height = 1;
    } else if (f <= 0x14) {
      width = height = 4;
    } else if (f == 0x27) {
      width = 4, height = 1;
    } else if (f == 0x28) {
      width = 2, height = 1;
    } else {
      width = height = 1;
    }
  } else if (f == 0x31 || (f > 0x32 && f <= 0x35) || (f > 0x39 && f <= 0x3D)) {
    width = height = 4;
  } else {
    width = height = 1;
  }
}

u32 AlignTextureDimensions(u32 &width, u32 &height, u32 &depth, u32 bpp, u32 format,
                           u32 dimension, bool tiled) {
  u32 row_blocks = 32;
  const u32 column_blocks = dimension == 0 ? 1 : 32;
  const u32 depth_align = dimension == 2 ? 4 : 1;
  u32 block_width, block_height;
  BlockSize(format, block_width, block_height);
  if (!tiled) {
    const u32 block_bytes = (block_width * block_height * bpp) >> 3;
    if (block_bytes && 0x100 / block_bytes >= 32)
      row_blocks = 0x100 / block_bytes;
  }
  const u32 wa = block_width * row_blocks, ha = block_height * column_blocks;
  width = (width + wa - 1) & ~(wa - 1);
  height = (height + ha - 1) & ~(ha - 1);
  depth = (depth + depth_align - 1) & ~(depth_align - 1);
  const u32 plane = ((width * bpp) >> 3) * height;
  return dimension == 2 ? (depth * plane + 0xFFF) & ~0xFFFu : ((plane + 0xFFF) & ~0xFFFu) * depth;
}

u32 CeilLog2(u32 v) {
  return 32 - CountLeadingZeros(v - 1);
}

u32 MipTailOffset(u32 level, u32 width, u32 height, u32 depth, u32 row_pitch, u32 slice_pitch,
                  u32 format, u32 &x_blocks, u32 &y_blocks, u32 &z) {
  const u32 bpp = FormatBitsPerPixel(format);
  u32 block_width, block_height;
  BlockSize(format, block_width, block_height);
  const u32 log2_width = CeilLog2(width);
  const u32 log2_height = CeilLog2(height);
  const u32 log2_depth = CeilLog2(depth);
  const u32 size[2] = {1u << log2_width, 1u << log2_height};
  u32 coords[2] = {0, 0};
  z = 0;
  const u32 index = log2_height < log2_width ? 1 : 0;
  if (level < 3) {
    coords[index] = u32(16 >> level);
  } else {
    const u32 other = index ^ 1;
    coords[other] = Shr(size[other], level - 2);
    if (coords[other] < 4) {
      u32 slices = log2_depth - level;
      if (slices <= 1)
        slices = 1;
      z = 4 * slices;
    }
  }
  x_blocks = coords[0] / block_width;
  y_blocks = coords[1] / block_height;
  return ((block_width * bpp * coords[0]) >> 3) + coords[1] * row_pitch + z * slice_pitch;
}

struct Subresource {
  u32 address = 0;
  u32 row_pitch = 0;
  u32 slice_bytes = 0;
  u32 level_bytes = 0;
  u32 tail_offset = 0;
  u32 width = 0, height = 0, depth = 0;
};

Subresource SubresourceLayout(u32 texture, u32 slice, u32 level) {
  Subresource out;
  const auto *t = GuestPtr<const be_u32>(texture);
  if (!t)
    return out;
  const u32 dword0 = t[7], dword1 = t[8], dword2 = t[9], dword3 = t[10], dword4 = t[11],
            dword5 = t[12];
  const u32 border = dword3 >> 31;
  const bool tiled = (dword0 >> 31) != 0;
  const u32 dimension = native::Extract(dword5, 9, 2);
  const u32 bpp = FormatBitsPerPixel(dword1);
  const u32 format = dword1 & 0x3F;
  const u32 add = ((dword3 >> 30) & 2) + 1;
  u32 width, height, depth = 1;
  if (dimension == 0) {
    width = (dword2 & 0xFFFFFF) + add;
    height = 1;
  } else if (dimension == 2) {
    width = (dword2 & 0x7FF) + add;
    height = ((dword2 >> 11) & 0x7FF) + add;
    depth = (dword2 >> 22) + add;
  } else {
    width = (dword2 & 0x1FFF) + add;
    height = ((dword2 >> 13) & 0x1FFF) + add;
  }
  const u32 b2 = border * 2;
  auto pow2 = [border](u32 v) {
    const u32 shift = border + 32 - CountLeadingZeros(v - 1);
    return shift >= 32 ? 0u : 1u << shift;
  };
  const u32 inner_height = height - b2, inner_width = width - b2;
  u32 pow2_height = pow2(inner_height);
  const u32 pow2_width = pow2(inner_width);
  u32 pow2_depth = dimension == 2 ? pow2(depth - b2) : 1;
  const bool packed_base = (pow2_width <= 16 || pow2_height <= 16) && (dword5 & 0x800);
  u32 address = (level == 0 || packed_base) ? (dword1 & ~0xFFFu) : (dword5 & ~0xFFFu);
  u32 row_pitch = 0, rows = 0, slices_of_level = 1;
  u32 out_width = width, out_height = height, out_depth = depth;
  if (level == 0 && !packed_base) {
    u32 w = width, h = height, d = depth;
    AlignTextureDimensions(w, h, d, bpp, format, dimension, tiled);
    rows = h;
    if (!tiled && !(dword1 & 0x400) && !(dword5 & 0x800) && dimension == 1 && !(dword4 & 0x3C0) &&
        !border) {
      u32 block_width, block_height;
      BlockSize(format, block_width, block_height);
      rows = (block_height + height - 1) & ~(block_height - 1);
    }
    slices_of_level = d;
    row_pitch = dimension == 0 ? (w * bpp) >> 3 : ((native::Extract(dword0, 22, 9) * bpp) << 2) & 0x1FFFFFFCu;
  } else {
    out_width = std::max(Shr(inner_width, level), 1u) + b2;
    out_height = std::max(Shr(inner_height, level), 1u) + b2;
    out_depth = dimension == 2 ? std::max(Shr(depth - b2, level), 1u) + b2 : 1;
    u32 stored_slices = 1;
    const u32 type = u32(t[0]) & 0xF;
    const bool cube = type == 3 && dimension == 3;
    const bool array = type == 3 && dimension == 1 && (dword1 & 0x400);
    if (cube || array) {
      const u32 align = 1u << ((dword1 >> 9) & 2);
      stored_slices = ((dword2 >> 26) + align) & ~(align - 1);
    }
    u32 log2_width = 31 - CountLeadingZeros(pow2_width);
    u32 log2_height = 31 - CountLeadingZeros(pow2_height);
    u32 log2_depth = 31 - CountLeadingZeros(pow2_depth);
    i32 remaining = i32(level);
    if (packed_base) {
      ++log2_width, ++log2_height, ++log2_depth;
    } else {
      --remaining;
    }
    while (remaining >= 0) {
      if (log2_width)
        --log2_width;
      if (log2_height)
        --log2_height;
      if (log2_depth)
        --log2_depth;
      u32 w = 1u << log2_width, h = 1u << log2_height, d = 1u << log2_depth;
      AlignTextureDimensions(w, h, d, bpp, format, dimension, tiled);
      row_pitch = (w * bpp) >> 3;
      if (((1u << log2_width) <= 16 || (1u << log2_height) <= 16) && (dword5 & 0x800)) {
        rows = h;
        slices_of_level = d;
        u32 x, y, z;
        out.tail_offset = MipTailOffset(u32(remaining), 1u << log2_width, 1u << log2_height,
                                        1u << log2_depth, row_pitch, row_pitch * h, format, x, y,
                                        z);
        address += out.tail_offset;
        break;
      }
      rows = h;
      slices_of_level = d;
      if (remaining > 0) {
        const u32 bytes = dimension == 2 ? (row_pitch * d * h + 0xFFF) & ~0xFFFu
                                         : ((row_pitch * h + 0xFFF) & ~0xFFFu) * d;
        address += bytes * stored_slices;
      }
      --remaining;
    }
  }
  const u32 plane = row_pitch * rows;
  const u32 plane_aligned = (plane + 0xFFF) & ~0xFFFu;
  out.address = plane_aligned * slice + address;
  out.row_pitch = row_pitch;
  if ((dword5 & 0x600) == 0x400) {
    out.slice_bytes = plane;
    out.level_bytes = (plane * slices_of_level + 0xFFF) & ~0xFFFu;
  } else {
    out.slice_bytes = plane_aligned;
    out.level_bytes = plane_aligned * slices_of_level;
  }
  out.width = out_width;
  out.height = out_height;
  out.depth = out_depth;
  return out;
}

u32 LockResource(u32 resource, u32 mip_lock, u32 base_address, u32 mip_address, u32 address,
                 u32 size, u32 flags) {
  if (UnleashedCensusOn())
    NoteResourceLock(resource, size);
  auto *r = GuestPtr<be_u32>(resource);
  if (!r)
    return address;
  const u32 common = r[0];
  if (((common & 0xF) == 3 || (common & 0xF) == 4) && (flags & 0x10)) {
    static std::atomic<uint32_t> logged{0};
    if (logged.fetch_add(1, std::memory_order_relaxed) < 24)
      RGPU_INFO("[katamari] texture lock: resource {:08X} type {} address {:08X} size {} flags {:X}", resource,
                common & 0xF, address, size, flags);
  }
  if ((common & 0xF) == 3 || (common & 0xF) == 4)
    NoteTextureLockRange(resource, address, size);
  u32 fenced = resource;
  if ((common & 0xF) == 4 && (common & 0x40000000u) && u32(r[6]))
    fenced = r[6];
  const u32 fence = LoadU32(fenced + ((flags & 0x1010) ? 0xC : 0x8));
  if (fence)
    native::BlockOnFence(native::GlobalDevice(), fence);
  if ((flags & 0x10) || (common & 0x200000u)) {
    if (!(flags & 1)) {
      u32 base, flush_offset;
      if (mip_lock && mip_address) {
        base = mip_address & ~0x7Fu;
        flush_offset = 0x18;
      } else {
        base = base_address & ~0x7Fu;
        flush_offset = 0x14;
      }
      const u32 relative = address - base;
      const u32 first = relative >> 7;
      const u32 end = (relative + size + 0x7F) >> 7;
      const u32 range = LoadU32(resource + flush_offset);
      u32 new_end = range & 0xFFFF;
      u32 new_first = range >> 16;
      if (end > new_end)
        new_end = end;
      if (first < new_first)
        new_first = first;
      StoreU32(resource + flush_offset, (new_first << 16) | new_end);
    }
    if (flags & 0x10)
      address = native::GpuAddress(address) - 0x40000000u;
  }
  AtomicAddGuest(resource, 0x100);
  return address;
}

u32 LockResource_hook(u32 resource, u32 , u32 mip_lock, u32 base_address, u32 mip_address,
                      u32 address, u32 size, u32 flags, u32 ) {
  return LockResource(resource, mip_lock, base_address, mip_address, address, size, flags);
}

u32 D3DVertexBuffer_Lock_hook(u32 buffer, u32 , u32 , u32 flags) {
  const u32 base = LoadU32(buffer + 0x18) & ~3u;
  return LockResource(buffer, 0, base, 0, base, LoadU32(buffer + 0x1C) & 0x3FFFFFC, flags);
}

u32 D3DIndexBuffer_Lock_hook(u32 buffer, u32 , u32 , u32 flags) {
  const u32 base = LoadU32(buffer + 0x18);
  return LockResource(buffer, 0, base, 0, base, LoadU32(buffer + 0x1C), flags | 2);
}

void ReadBackResolvedForLock(u32 texture) {
  if (!ResolveLockReadbackOn() || !MaybeResolvedTextureVa(texture))
    return;
  const auto *header = GuestPtr<const d3d::BaseTexture>(texture);
  if (!header || FormatBitsPerPixel(LoadU32(texture + 0x20)) != 32)
    return;
  const TextureFetch fetch = TextureFetch::FromHeader(header->Format);
  if (fetch.Dimension() != TextureDimension::Tex2D)
    return;
  u32 width = 0, height = 0, depth = 0;
  fetch.Size(width, height, depth);
  if (!width || !height || width > 2048 || height > 2048)
    return;
  const TextureLevelLayout layout = GetTextureLevelLayout(fetch, 0);
  if (layout.in_tail || !layout.pitch_texels || layout.pitch_texels < width)
    return;
  u32 base_bytes = 0, mip_bytes = 0;
  GetTextureDataSizes(fetch, base_bytes, mip_bytes);
  const u32 physical = (layout.page << 12) + layout.offset;
  if (layout.offset >= base_bytes || uint64_t(physical) + (base_bytes - layout.offset) > 0x20000000ull)
    return;
  const u32 level_bytes = base_bytes - layout.offset;
  auto *dest = GuestPhysicalPtr<u8>(physical);
  auto &s = State();
  const u32 device = native::GlobalDevice();
  if (!dest || !s.host_ready || s.shutting_down.load(std::memory_order_acquire) ||
      (device && IsRecordingCommandBuffer(device)))
    return;
  if (device)
    FlushDeferredVertices(device);
  RunReadyCallbacks();
  struct Readback {
    u32 texture = 0, width = 0, height = 0;
    std::vector<u32> words;
    bool done = false;
  };
  auto readback = std::make_shared<Readback>();
  readback->texture = texture;
  readback->width = width;
  readback->height = height;
  render_thread::Queue([readback] {
    readback->done = ReadResolvedTextureLocked(readback->texture, readback->width, readback->height, readback->words);
  });
  render_thread::Drain();
  ForgetResolvedTextureVa(texture);
  if (!readback->done || readback->words.size() < size_t(readback->width) * readback->height) {
    static std::atomic<uint32_t> failed{0};
    if (failed.fetch_add(1, std::memory_order_relaxed) < 8)
      RGPU_INFO("[thumbnail] resolved texture {:08X} ({}x{}) not read back: no readable host texture for it "
                "(f3_resolve_lock_readback)", texture, width, height);
    return;
  }
  const u32 endian = fetch.Endian();
  const bool tiled = fetch.Tiled();
  uint32_t outside = 0;
  for (u32 y = 0; y < readback->height; ++y) {
    for (u32 x = 0; x < readback->width; ++x) {
      const u32 v = thumbnail::GuestPixelWord(readback->words[size_t(y) * readback->width + x], endian);
      const u32 at = tiled ? TiledOffset2D(x, y, layout.pitch_texels, 2) : (y * layout.pitch_texels + x) * 4u;
      if (uint64_t(at) + 4 > level_bytes) {
        ++outside;
        continue;
      }
      std::memcpy(dest + at, &v, 4);
    }
  }
  static std::atomic<uint32_t> logged{0};
  if (logged.fetch_add(1, std::memory_order_relaxed) < 8)
    RGPU_INFO("[thumbnail] resolved texture {:08X} read back for a CPU lock: {}x{} ({}, pitch {}, endian {}), first "
              "pixel {:08X}, {} pixels outside the level skipped (f3_resolve_lock_readback)", texture, readback->width,
              readback->height, tiled ? "tiled" : "linear", layout.pitch_texels, endian, readback->words[0], outside);
}

void LockSurface(u32 texture, u32 slice, u32 level, u32 flags, u32 &address, u32 &row_pitch,
                 u32 &slice_bytes, u32 &tail_offset) {
  if (level == 0 && slice == 0)
    ReadBackResolvedForLock(texture);
  const Subresource sub = SubresourceLayout(texture, slice, level);
  const u32 dword1 = LoadU32(texture + 0x20);
  u32 block_width, block_height;
  BlockSize(dword1 & 0x3F, block_width, block_height);
  row_pitch = sub.row_pitch * block_height;
  slice_bytes = sub.slice_bytes;
  tail_offset = sub.tail_offset;
  address = LockResource(texture, level, dword1 & ~0xFFFu, LoadU32(texture + 0x30) & ~0xFFFu,
                         sub.address - sub.tail_offset, sub.level_bytes, flags) +
            sub.tail_offset;
}

void D3D_LockSurface_hook(u32 texture, u32 slice, u32 level, u32 flags, mapped_u32 address,
                          mapped_u32 row_pitch, mapped_u32 slice_bytes, mapped_u32 tail_offset) {
  u32 a, p, s, t;
  LockSurface(texture, slice, level, flags, a, p, s, t);
  if (address)
    *address = a;
  if (row_pitch)
    *row_pitch = p;
  if (slice_bytes)
    *slice_bytes = s;
  if (tail_offset)
    *tail_offset = t;
}

void D3D_Lock2DSurface_hook(u32 texture, u32 slice, u32 level, mapped_u32 locked_rect,
                            mapped_u32 rect, u32 flags) {
  u32 address, row_pitch, slice_bytes, tail_offset;
  LockSurface(texture, slice, level, flags, address, row_pitch, slice_bytes, tail_offset);
  if (rect) {
    const u32 bpp = FormatBitsPerPixel(LoadU32(texture + 0x20));
    address += ((bpp * u32(rect[0])) >> 3) + u32(rect[1]) * row_pitch;
  }
  if (locked_rect) {
    locked_rect[0] = row_pitch;
    locked_rect[1] = address;
  }
}

void D3D_Lock3DSurface_hook(u32 texture, u32 level, mapped_u32 locked_box, mapped_u32 box,
                            u32 flags) {
  u32 address, row_pitch, slice_bytes, tail_offset;
  LockSurface(texture, 0, level, flags, address, row_pitch, slice_bytes, tail_offset);
  if (box) {
    const u32 bpp = FormatBitsPerPixel(LoadU32(texture + 0x20));
    address += ((bpp * u32(box[0])) >> 3) + u32(box[1]) * row_pitch + u32(box[4]) * slice_bytes;
  }
  if (locked_box) {
    locked_box[0] = row_pitch;
    locked_box[1] = slice_bytes;
    locked_box[2] = address;
  }
}

[[maybe_unused]] u32 LockResource_unused_hook(u32 resource, u32 , u32 type, u32 mip_lock, u32 base_address,
                                              u32 mip_address, u32 address, u32 size, u32 flags, u32 cache_flags) {
  return LockResource_hook(resource, type, mip_lock, base_address, mip_address, address, size, flags, cache_flags);
}
[[maybe_unused]] void D3D_LockSurface_unused_hook(u32 texture, u32 , u32 slice, u32 level, u32 flags,
                                                  mapped_u32 address, mapped_u32 row_pitch, mapped_u32 slice_bytes,
                                                  mapped_u32 tail_offset) {
  D3D_LockSurface_hook(texture, slice, level, flags, address, row_pitch, slice_bytes, tail_offset);
}
[[maybe_unused]] void D3D_Lock2DSurface_unused_hook(u32 texture, u32 , u32 slice, u32 level,
                                                    mapped_u32 locked_rect, mapped_u32 rect, u32 flags) {
  D3D_Lock2DSurface_hook(texture, slice, level, locked_rect, rect, flags);
}

void D3DArrayTexture_LockRect_hook(u32 texture, u32 slice, u32 level, mapped_u32 locked_rect,
                                   mapped_u32 rect, u32 flags) {
  D3D_Lock2DSurface_hook(texture, slice, level, locked_rect, rect, flags);
}
void D3DLineTexture_LockRect_hook(u32 texture, u32 level, mapped_u32 locked_rect, mapped_u32 rect,
                                  u32 flags) {
  D3D_Lock2DSurface_hook(texture, 0, level, locked_rect, rect, flags);
}
void D3DSurface_LockRect_hook(u32 surface, mapped_u32 locked_rect, mapped_u32 rect,
                              u32 flags) {
  const u32 info = LoadU32(surface + 0x1C);
  D3D_Lock2DSurface_hook(LoadU32(surface + 0x18), native::Extract(info, 22, 6), info >> 28,
                         locked_rect, rect, flags);
}
void D3DVolume_LockBox_hook(u32 volume, mapped_u32 locked_box, mapped_u32 box,
                            u32 flags) {
  D3D_Lock3DSurface_hook(LoadU32(volume + 0x18), LoadU32(volume + 0x1C) >> 28, locked_box, box,
                         flags);
}

void D3D_UnlockResource_hook(u32 resource, u32 , u32 mip_address) {
  const u32 old = AtomicAddGuest(resource, ~0xFFu);
  if ((old & 0xF00) == 0x100) {
    if (LoadU32(resource + 0x14) != 0xFFFF0000u)
      StoreU32(resource + 0x14, 0xFFFF0000u);
    if (mip_address && LoadU32(resource + 0x18) != 0xFFFF0000u)
      StoreU32(resource + 0x18, 0xFFFF0000u);
  }
  const auto *r = GuestPtr<const be_u32>(resource);
  const u32 type = r ? u32(r[0]) & 0xF : 0u;
  NoteTextureUnlocked(resource, type == 3 || type == 4);
}

void D3DVertexBuffer_Unlock_hook(u32 buffer) {
  D3D_UnlockResource_hook(buffer, LoadU32(buffer + 0x18) & ~3u, 0);
}

void D3DSurface_UnlockRect_hook(u32 surface) {
  const u32 texture = LoadU32(surface + 0x18);
  D3D_UnlockResource_hook(texture, LoadU32(texture + 0x20) & ~0xFFFu,
                          LoadU32(texture + 0x30) & ~0xFFFu);
}

void DestroyGuestResource(u32 resource) {
  auto *r = GuestPtr<be_u32>(resource);
  if (!r)
    return;
  const bool owned = OwnsHeader(resource);
  auto free_data = [owned](u32 va) {
    if (!va)
      return;
    if (owned)
      FreePhysical(va);
    else
      GameXMemFree(va, kAllocPhysical);
  };
  const u32 common = r[0];
  auto wait = [&] {
    if (const u32 fence = r[2])
      native::BlockOnFence(native::GlobalDevice(), fence);
  };
  switch (common & 0xF) {
  case 1:
    wait();
    free_data(u32(r[6]) & ~3u);
    break;
  case 2:
  case 7:
  case 8:
    wait();
    free_data(r[6]);
    break;
  case 3:
    wait();
    free_data(u32(r[8]) & ~0xFFFu);
    free_data(u32(r[12]) & ~0xFFFu);
    break;
  case 4:
    if (!(common & 0x40000000u)) {
      if (common & 0x80000000u)
        FreeEdram(u32(r[7]) & 0xFFF, u32(r[11]) / 0x1400);
      if (u32(r[8]) & 1)
        StoreU32(kHiZOwnerVa, 0);
    }
    break;
  case 6:
    wait();
    free_data(r[8]);
    break;
  case 9:
    wait();
    if (u32(r[0x98 / 4]) && !(u32(r[0x6C / 4]) & 0x10000))
      free_data(r[0x98 / 4]);
    break;
  default:
    break;
  }
  if (owned)
    FreeHeader(resource);
  else
    GameXMemFree(resource, kAllocHeader);
}

void D3DResource_Destroy_hook(u32 resource) {
  if (UnleashedCensusOn())
    ForgetHookResource(resource);
  RecordKind kind;
  if (!records::Lookup(resource, &kind)) {
    ReleaseCommandBuffer(resource);
    render_thread::Queue([resource] {
      ReleaseHostSurfaceLocked(resource);
      ReleaseHostTextureLocked(resource);
      ReleaseGuestShaderLocked(resource);
    });
    ForgetInPlaceShader(resource);
    DestroyGuestResource(resource);
    return;
  }
  switch (kind) {
  case RecordKind::VertexShader:
  case RecordKind::PixelShader:
    if (auto *shader = FindRecord<ShaderRecord>(resource, kind))
      render_thread::QueueUnlocked([shader] { DestroyShaderRecord(shader); });
    break;
  case RecordKind::VertexDeclaration:
    if (auto *declaration = FindRecord<VertexDeclarationRecord>(resource, kind))
      render_thread::QueueUnlocked([declaration] { DestroyVertexDeclarationRecord(declaration); });
    break;
  case RecordKind::Surface:
    if (auto *surface = FindRecord<SurfaceRecord>(resource, kind)) {
      auto *s = reinterpret_cast<be_u32 *>(&surface->x360);
      const u32 common = s[0];
      if (common & 0x80000000u)
        FreeEdram(u32(s[7]) & 0xFFF, u32(s[11]) / 0x1400);
      if (u32(s[8]) & 1)
        StoreU32(kHiZOwnerVa, 0);
      render_thread::Queue([resource] { ReleaseHostSurfaceLocked(resource); });
      render_thread::QueueUnlocked([surface] { DestroyRecord(surface); });
    }
    break;
  default:
    break;
  }
}

u32 D3DDevice_CreateSurface_hook(u32 width, u32 height, u32 format, u32 multisample,
                                 u32 parameters) {
  return native::CreateSurface(width, height, format, multisample, parameters);
}

constexpr u32 kCommonTextureLevel = 0x40000000u;

u32 Slw(u32 value, u32 amount) {
  amount &= 63;
  return amount >= 32 ? 0 : value << amount;
}

bool IsTextureLevel(u32 common) {
  return (common & 0xF) == 4 && (common & kCommonTextureLevel);
}

u32 AddRef(u32 resource) {
  if (!GuestPtr<u8>(resource))
    return 0;
  const u32 count = AtomicAddGuest(resource + 4, 1) + 1;
  if (count == 1 && IsTextureLevel(LoadU32(resource)))
    AddRef(LoadU32(resource + 0x18));
  return count;
}

u32 Release(u32 resource) {
  if (!GuestPtr<u8>(resource))
    return 0;
  const u32 count = AtomicAddGuest(resource + 4, ~0u) - 1;
  if (count)
    return count;
  if (IsTextureLevel(LoadU32(resource)))
    Release(LoadU32(resource + 0x18));
  D3DResource_Destroy_hook(resource);
  return 0;
}

u32 ResourceType(u32 resource) {
  const u32 common = LoadU32(resource);
  const u32 type = common & 0xF;
  if (type == 3) {
    switch (native::Extract(LoadU32(resource + 0x30), 9, 2)) {
      case 3: return 0x12;
      case 2: return 0x11;
      case 0: return 0x14;
      default: return (LoadU32(resource + 0x20) & 0x400) ? 0x13 : 3;
    }
  }
  if (type == 4 && (common & kCommonTextureLevel) &&
      (LoadU32(LoadU32(resource + 0x18) + 0x30) & 0x600) == 0x400)
    return 0x10;
  return type;
}

void TextureDimensions(u32 texture, u32 &width, u32 &height, u32 &depth) {
  const u32 size = LoadU32(texture + 0x24);
  const u32 add = ((LoadU32(texture + 0x28) >> 31) << 1) + 1;
  switch (native::Extract(LoadU32(texture + 0x30), 9, 2)) {
    case 0:
      width = (size & 0xFFFFFF) + add;
      height = depth = 1;
      break;
    case 2:
      width = (size & 0x7FF) + add;
      height = ((size >> 11) & 0x7FF) + add;
      depth = (size >> 22) + add;
      break;
    default:
      width = (size & 0x1FFF) + add;
      height = ((size >> 13) & 0x1FFF) + add;
      depth = 1;
      break;
  }
}

void GpuTextureDimensions(u32 fetch, u32 &width, u32 &height, u32 &depth) {
  const u32 size = LoadU32(fetch + 8);
  const u32 add = ((LoadU32(fetch + 0xC) >> 31) << 1) + 1;
  switch (native::Extract(LoadU32(fetch + 0x14), 9, 2)) {
    case 0:
      width = (size & 0xFFFFFF) + add;
      height = depth = 1;
      break;
    case 2:
      width = (size & 0x7FF) + add;
      height = ((size >> 11) & 0x7FF) + add;
      depth = (size >> 22) + add;
      break;
    default:
      width = (size & 0x1FFF) + add;
      height = ((size >> 13) & 0x1FFF) + add;
      depth = (size >> 26) + 1;
      break;
  }
}

struct LevelSize {
  u32 width = 0, height = 0, depth = 0, pitch = 0, size = 0;
};

LevelSize LevelLayout(u32 texture, u32 level) {
  LevelSize out;
  const auto *t = GuestPtr<const be_u32>(texture);
  if (!t)
    return out;
  const u32 dword0 = t[7], dword1 = t[8], dword3 = t[10], dword4 = t[11], dword5 = t[12];
  const u32 format = dword1 & 0x3F;
  const u32 bpp = FormatBitsPerPixel(dword1);
  const u32 type = ResourceType(texture);
  const u32 dimension = native::Extract(dword5, 9, 2);
  const bool tiled = (dword0 >> 31) != 0;
  u32 width, height, depth;
  TextureDimensions(texture, width, height, depth);
  u32 aw, ah, ad, pitch;
  auto header_pitch = [&] { return ((native::Extract(dword0, 22, 9) * bpp) & 0x07FFFFFFu) << 2; };
  if (type == 4) {
    aw = width, ah = height, ad = depth;
    AlignTextureDimensions(aw, ah, ad, bpp, format, dimension, tiled);
    pitch = header_pitch();
  } else {
    const u32 border = dword3 >> 31;
    const u32 b2 = border * 2;
    auto pow2 = [border](u32 v) { return Slw(1, border + 32 - CountLeadingZeros(v - 1)); };
    const u32 pow2_width = pow2(width - b2);
    const u32 pow2_height = pow2(height - b2);
    const u32 pow2_depth = dimension == 2 ? pow2(depth - b2) : 1;
    if (level == 0) {
      if ((pow2_width <= 16 || pow2_height <= 16) && (dword5 & 0x800)) {
        aw = pow2_width, ah = pow2_height, ad = pow2_depth;
      } else {
        aw = width, ah = height, ad = depth;
      }
      AlignTextureDimensions(aw, ah, ad, bpp, format, dimension, tiled);
      if (!tiled && !(dword1 & 0x400) && !(dword5 & 0x800) && dimension == 1 && !(dword4 & 0x3C0) &&
          !border) {
        u32 block_width, block_height;
        BlockSize(format, block_width, block_height);
        ah = (block_height + height - 1) & ~(block_height - 1);
      }
      pitch = header_pitch();
    } else {
      const u32 level_width = std::max(Shr(width - b2, level), 1u) + b2;
      const u32 level_height = std::max(Shr(height - b2, level), 1u) + b2;
      const u32 level_depth = dimension == 2 ? std::max(Shr(depth - b2, level), 1u) + b2 : 1;
      if (dword5 & 0x800) {
        const i32 log_width = i32(border + 32 - CountLeadingZeros(width - b2 - 1));
        const i32 log_height = i32(border + 32 - CountLeadingZeros(height - b2 - 1));
        const i32 tail = std::max(std::min(log_width, log_height) - 4, 0);
        if (level >= u32(tail))
          level = u32(tail);
      }
      width = level_width, height = level_height, depth = level_depth;
      aw = std::max(Shr(pow2_width, level), 1u);
      ah = std::max(Shr(pow2_height, level), 1u);
      ad = std::max(Shr(pow2_depth, level), 1u);
      AlignTextureDimensions(aw, ah, ad, bpp, format, dimension, tiled);
      pitch = (aw * bpp) >> 3;
    }
  }
  out.width = width;
  out.height = height;
  out.depth = depth;
  out.pitch = pitch;
  out.size = pitch * ah;
  if (!(!tiled && level <= 1 && (type == 3 || type == 0x14)) && dimension != 2)
    out.size = (out.size + 0xFFF) & ~0xFFFu;
  return out;
}

u32 HeaderFormat(u32 texture) {
  const u32 dword0 = LoadU32(texture + 0x1C), dword1 = LoadU32(texture + 0x20);
  const u32 dword3 = LoadU32(texture + 0x28);
  u32 swizzle = (((dword3 >> 10) & 7) << 3) | ((dword3 >> 7) & 7);
  swizzle = (swizzle << 3) | ((dword3 >> 4) & 7);
  swizzle = (swizzle << 3) | ((dword3 >> 1) & 7);
  u32 f = (swizzle << 1) | (dword3 & 1);
  f = (f << 2) | ((dword0 >> 8) & 3);
  f = (f << 2) | ((dword0 >> 6) & 3);
  f = (f << 2) | ((dword0 >> 4) & 3);
  f = (f << 2) | ((dword0 >> 2) & 3);
  f = (f << 1) | (dword0 >> 31);
  f = (f << 2) | ((dword1 >> 6) & 3);
  return (f << 6) | (dword1 & 0x3F);
}

void Get2DSurfaceDesc(u32 texture, u32 level, mapped_u32 desc) {
  if (!desc)
    return;
  const LevelSize layout = LevelLayout(texture, level);
  desc[0] = HeaderFormat(texture);
  desc[1] = ResourceType(texture);
  desc[2] = 0u;
  desc[3] = 0u;
  desc[5] = 0u;
  desc[6] = layout.width;
  desc[7] = layout.height;
  desc[4] = 0u;
}

void Get3DSurfaceDesc(u32 texture, u32 level, mapped_u32 desc) {
  if (!desc)
    return;
  const LevelSize layout = LevelLayout(texture, level);
  desc[0] = HeaderFormat(texture);
  desc[1] = ResourceType(texture);
  desc[2] = 0u;
  desc[3] = 0u;
  desc[4] = layout.width;
  desc[5] = layout.height;
  desc[6] = layout.depth;
}

void D3DSurface_GetDesc_hook(u32 surface, mapped_u32 desc) {
  if (!desc)
    return;
  const u32 common = LoadU32(surface);
  if (common & kCommonTextureLevel) {
    Get2DSurfaceDesc(LoadU32(surface + 0x18), LoadU32(surface + 0x1C) >> 28, desc);
  } else {
    const u32 size = LoadU32(surface + 0x24);
    desc[2] = 0u;
    desc[3] = 0u;
    desc[5] = 0u;
    desc[0] = LoadU32(surface + 0x28);
    desc[6] = (size >> 18) + 1;
    desc[7] = native::Extract(size, 3, 15) + 1;
    desc[4] = (LoadU32(surface + 0x18) >> 16) & 3;
  }
  desc[1] = 4u;
}

void D3DVolume_GetDesc_hook(u32 volume, mapped_u32 desc) {
  if (!desc)
    return;
  Get3DSurfaceDesc(LoadU32(volume + 0x18), LoadU32(volume + 0x1C) >> 28, desc);
  desc[1] = 0x10u;
}

u32 D3DBaseTexture_GetLevelCount_hook(u32 texture) {
  return native::Extract(LoadU32(texture + 0x2C), 6, 4) + 1;
}

u32 D3DArrayTexture_GetArraySize_hook(u32 texture) {
  return (LoadU32(texture + 0x24) >> 26) + 1;
}

u32 LevelHeader(u32 texture, u32 size, u32 info) {
  if (!GuestPtr<u8>(texture))
    return 0;
  const u32 header = AllocHeader(size);
  if (!header)
    return 0;
  auto *h = GuestPtr<be_u32>(header);
  h[0] = 0x40100004u | (LoadU32(texture) & 0x200000u);
  h[1] = 1u;
  h[5] = 0xFFFF0000u;
  h[6] = texture;
  h[7] = info;
  AddRef(texture);
  return header;
}

u32 D3DTexture_GetSurfaceLevel_hook(u32 texture, u32 level) {
  return LevelHeader(texture, 0x30, level << 28);
}

u32 D3DCubeTexture_GetCubeMapSurface_hook(u32 texture, u32 face, u32 level) {
  return LevelHeader(texture, 0x30, (level << 28) | ((face & 0x3F) << 22));
}

u32 D3DVolumeTexture_GetVolumeLevel_hook(u32 texture, u32 level) {
  return LevelHeader(texture, 0x20, level << 28);
}

void D3DArrayTexture_UnlockRect_hook(u32 texture) {
  D3D_UnlockResource_hook(texture, LoadU32(texture + 0x20) & ~0xFFFu,
                          LoadU32(texture + 0x30) & ~0xFFFu);
}

void D3DConstantBuffer_Unlock_hook(u32 buffer) {
  D3D_UnlockResource_hook(buffer, LoadU32(buffer + 0x18), 0);
}

u32 BufferAttributes(u32 usage) {
  return 0x82800000u | ((usage & 4) ? 0x20000000u : 0x30000000u);
}

u32 D3DDevice_CreateVertexBuffer_hook(u32 length, u32 usage, u32 ) {
  const u32 header = AllocHeader(0x20);
  if (!header)
    return 0;
  u32 common = (usage & 4) ? 0x300001u : 0x100001u;
  if (usage & 0x200)
    common |= 0x400000u;
  const u32 data = AllocPhysical(length, BufferAttributes(usage));
  if (!data) {
    FreeHeader(header);
    return 0;
  }
  auto *h = GuestPtr<be_u32>(header);
  h[0] = common;
  h[6] = data | 3;
  h[1] = 1u;
  h[5] = 0xFFFF0000u;
  h[7] = (length & 0x03FFFFFCu) | (u32(h[7]) & 0x08000000u) | 0x10000002u;
  if (UnleashedCensusOn())
    NoteHookResource(header, 1);
  return header;
}

u32 D3DDevice_CreateIndexBuffer_hook(u32 length, u32 usage, u32 format) {
  const u32 header = AllocHeader(0x20);
  if (!header)
    return 0;
  u32 common = (format << 29) | 0x100002u;
  if (usage & 4)
    common |= 0x200000u;
  if (usage & 0x200)
    common |= 0x400000u;
  const u32 data = AllocPhysical(length, BufferAttributes(usage));
  if (!data) {
    FreeHeader(header);
    return 0;
  }
  auto *h = GuestPtr<be_u32>(header);
  h[7] = length;
  h[0] = common;
  h[1] = 1u;
  h[5] = 0xFFFF0000u;
  h[6] = data;
  if (UnleashedCensusOn())
    NoteHookResource(header, 2);
  return header;
}

u32 GetMaxMipLevels(u32 width, u32 height, u32 depth, u32 border) {
  const u32 b2 = border * 2;
  const u32 d = depth - b2;
  const u32 dm = i32(d) > 1 ? d : 1;
  const u32 h = height - b2;
  const u32 hm = h > dm ? h : dm;
  const u32 w = width - b2;
  return 32 - CountLeadingZeros(w > hm ? w : hm);
}

u32 FindTextureSize(u32 width, u32 height, u32 depth, u32 levels, u32 format, u32 dimension,
                    bool tiled, bool packed, u32 border, u32 pitch, u32 &out_width,
                    u32 &out_base, u32 &out_mips) {
  const bool array = dimension == 1 && depth > 1;
  const bool slices = array || dimension == 3;
  const u32 base_depth = slices ? 1 : depth;
  const u32 bpp = FormatBitsPerPixel(format);
  const u32 b2 = border * 2;
  const u32 inner_width = width - b2, inner_height = height - b2;
  u32 log_width = border + 32 - CountLeadingZeros(inner_width - 1);
  u32 log_height = border + 32 - CountLeadingZeros(inner_height - 1);
  u32 inner_depth = 1, log_depth = 0;
  if (dimension == 2) {
    inner_depth = base_depth - b2;
    log_depth = border + 32 - CountLeadingZeros(inner_depth - 1);
  }
  u32 aw = Slw(1, log_width), ah = Slw(1, log_height), ad = Slw(1, log_depth);
  if (!((aw <= 16 || ah <= 16) && packed)) {
    aw = pitch && bpp ? (pitch * 8) / bpp : width;
    ah = height;
    ad = base_depth;
  }
  AlignTextureDimensions(aw, ah, ad, bpp, format, dimension, tiled);
  out_width = aw;
  if (!pitch)
    pitch = (aw * bpp) >> 3;
  u32 base;
  u32 mips = 0;
  bool linear_2d = false;
  if (dimension == 2) {
    base = (pitch * ad * ah + 0xFFF) & ~0xFFFu;
  } else if (!tiled && !slices) {
    if (dimension == 1 && levels == 1 && !packed && !border) {
      u32 block_width, block_height;
      BlockSize(format, block_width, block_height);
      base = ((block_height + height - 1) & ~(block_height - 1)) * pitch;
      linear_2d = true;
    } else {
      base = pitch * ad * ah;
    }
  } else {
    base = ((pitch * ah + 0xFFF) & ~0xFFFu) * ad;
  }
  if (!linear_2d) {
    if (slices)
      base *= depth;
    if (levels > 1 || levels == 0) {
      const u32 hd = inner_height > inner_depth ? inner_height : inner_depth;
      const u32 largest = inner_width > hd ? inner_width : hd;
      if (!levels)
        levels = 32 - CountLeadingZeros(largest);
      u32 level_depth = base_depth;
      for (u32 n = levels - 1; n; --n) {
        if (packed && (log_width <= 4 || log_height <= 4))
          break;
        if (log_width)
          --log_width;
        if (log_height)
          --log_height;
        if (level_depth > 1)
          level_depth >>= 1;
        u32 mw = Slw(1, log_width), mh = Slw(1, log_height), md = level_depth;
        mips += AlignTextureDimensions(mw, mh, md, bpp, format, dimension, tiled);
      }
      if (slices) {
        const u32 align = array ? 4 : 1;
        mips *= (depth + align - 1) & ~(align - 1);
      }
    }
  }
  out_base = base;
  out_mips = mips;
  return levels;
}

void SetTextureHeader(u32 type, u32 width, u32 height, u32 depth, u32 levels, u32 usage,
                      u32 format, u32 packing, u32 border, u32 exp_adjust, u32 pitch,
                      u32 header_va, u32 &base_size, u32 &mip_size) {
  auto *t = GuestPtr<be_u32>(header_va);
  if (!t)
    return;
  const u32 add = border * 2 + 1;
  u32 dimension = 1, max_depth = 1;
  switch (type) {
    case 0x11: dimension = 2; max_depth = depth; break;
    case 0x12: dimension = 3; break;
    case 0x14: dimension = 0; packing = 0; break;
    default: dimension = 1; break;
  }
  if (!levels)
    levels = GetMaxMipLevels(width, height, max_depth, border);
  const u32 packed = packing == 2 ? (levels > 1 ? 1u : 0u) : packing;
  u32 aligned_width = 0, base = 0, mips = 0;
  FindTextureSize(width, height, depth, levels, format & 0x3F, dimension, (format >> 8) & 1,
                  packed != 0, border, pitch, aligned_width, base, mips);

  u32 common = (usage & 4) ? 0x300003u : 0x100003u;
  if (usage & 0x200)
    common |= 0x400000u;
  t[5] = 0xFFFF0000u;
  u32 dword5 = native::Insert(t[12], dimension, 9, 2);
  t[0] = common;
  t[1] = 1u;
  t[6] = 0xFFFF0000u;
  t[2] = 0u;
  t[12] = dword5;
  if (dimension == 0) {
    t[9] = (u32(t[9]) & 0xFF000000u) | ((width - add) & 0x00FFFFFFu);
  } else if (dimension == 1) {
    const u32 size = (u32(t[9]) & 0xFFFFE000u) | ((width - add) & 0x1FFF);
    t[9] = (((height - add) & 0x1FFF) << 13) | ((depth - 1) << 26) | (size & 0x1FFF);
  } else if (dimension == 2) {
    const u32 size = (u32(t[9]) & 0xFFFFF800u) | ((width - add) & 0x7FF);
    t[9] = (((height - add) & 0x7FF) << 11) | ((depth - add) << 22) | (size & 0x7FF);
  } else {
    t[9] = native::Insert(native::Insert(width - add, height - add, 13, 13), depth - 1, 26, 6);
  }
  using native::Insert;
  const i32 f = i32(format);
  u32 r9 = u32(f >> 15), r8 = aligned_width, r7 = u32(f >> 13), r6 = t[7], r5 = u32(f >> 11);
  const u32 r4 = t[8];
  u32 r3 = u32(f >> 9);
  const u32 r30 = t[10];
  u32 r29 = u32(f >> 8), r28 = t[11], r27 = u32(f >> 6), r24 = u32(f >> 27) & 7;
  u32 r20 = border << 21;
  r7 = Insert(r7, r9, 2, 2);
  r24 |= r20;
  u32 is_array = CountLeadingZeros(type - 0x13);
  r8 = Insert(r8, r29, 14, 18);
  r7 &= 0xF;
  r20 = u32(f >> 24);
  r24 = Insert(r24, exp_adjust, 3, 6);
  r5 = Insert(r5, r7, 2, 30);
  r6 = (r6 & 0x003FFFFFu) | (std::rotl(r8, 17) & 0xFFC00000u);
  is_array = (is_array >> 5) & 1;
  r29 = u32(f >> 21);
  r20 = Insert(r20, r24, 3, 29);
  r27 = Insert(r27, is_array, 4, 1);
  r3 = Insert(r3, r5, 2, 30);
  r7 = r6;
  r8 = u32(f >> 18);
  r29 = Insert(r29, r20, 3, 29);
  u32 dword1 = r4 & ~0x3Fu;
  r8 = Insert(r8, r29, 3, 29);
  r6 = r3 << 2;
  r7 &= ~0x3FFu;
  r5 = u32(f >> 17);
  dword1 |= format & 0x3F;
  r7 |= r6;
  r5 = Insert(r5, r8, 1, 31);
  dword1 = Insert(dword1, r27, 6, 2);
  r8 = r30 & 0x7FF80000u;
  r7 |= 2;
  r28 = Insert(r28, levels - 1, 6, 4);
  dword1 = (dword1 & ~0x400u) | (std::rotl(r27, 6) & 0x400u);
  t[7] = r7;
  dword5 = Insert(dword5, packed, 11, 1);
  t[11] = r28;
  t[8] = dword1;
  t[12] = dword5;
  t[10] = r8 | r5;
  base_size = base;
  mip_size = mips;
}

u32 D3DDevice_CreateTexture_hook(u32 width, u32 height, u32 depth, u32 levels, u32 usage,
                                 u32 format, u32 , u32 type) {
  const u32 header = AllocHeader(0x34);
  if (!header)
    return 0;
  u32 base_size = 0, mip_size = 0;
  SetTextureHeader(type, width, height, depth, levels, usage, format, 2, 0, 0, 0, header, base_size,
                   mip_size);
  const u32 attributes = 0x8C800000u | ((((~usage >> 2) & 1) | 2) << 28);
  const u32 base = AllocPhysical(base_size, attributes);
  if (!base) {
    FreeHeader(header);
    return 0;
  }
  u32 mips = 0;
  if (mip_size) {
    mips = AllocPhysical(mip_size, attributes);
    if (!mips) {
      FreeHeader(header);
      FreePhysical(base);
      return 0;
    }
  }
  auto *t = GuestPtr<be_u32>(header);
  t[8] = (u32(t[8]) & 0xFFFu) | (base & ~0xFFFu);
  t[12] = (mips & ~0xFFFu) | (u32(t[12]) & 0xFFFu);
  if (UnleashedCensusOn())
    NoteHookResource(header, 3);
  return header;
}

void GetTextureDimensions_hook(u32 texture, mapped_u32 width, mapped_u32 height,
                               mapped_u32 depth) {
  u32 w, h, d;
  TextureDimensions(texture, w, h, d);
  if (width)
    *width = w;
  if (height)
    *height = h;
  if (depth)
    *depth = d;
}

void GetGpuTextureDimensions_hook(u32 fetch, mapped_u32 width, mapped_u32 height,
                                  mapped_u32 depth) {
  u32 w, h, d;
  GpuTextureDimensions(fetch, w, h, d);
  if (width)
    *width = w;
  if (height)
    *height = h;
  if (depth)
    *depth = d;
}

void BlockSizeOfGpuFormat_hook(u32 format, mapped_u32 width, mapped_u32 height) {
  u32 w, h;
  BlockSize(format, w, h);
  if (width)
    *width = w;
  if (height)
    *height = h;
}

u32 AlignTextureDimensions_hook(mapped_u32 width, mapped_u32 height, mapped_u32 depth, u32 bpp,
                                u32 format, u32 dimension, u32 tiled) {
  u32 w = width ? u32(*width) : 0, h = height ? u32(*height) : 0, d = depth ? u32(*depth) : 0;
  const u32 size = AlignTextureDimensions(w, h, d, bpp, format, dimension, tiled != 0);
  if (width)
    *width = w;
  if (height)
    *height = h;
  if (depth)
    *depth = d;
  return size;
}

u32 GetMipTailLevelOffsetCoords_hook(u32 level, u32 width, u32 height, u32 depth, u32 row_pitch,
                                     u32 slice_pitch, u32 format, mapped_u32 x, mapped_u32 y,
                                     mapped_u32 z) {
  u32 bx, by, bz;
  const u32 offset =
      MipTailOffset(level, width, height, depth, row_pitch, slice_pitch, format, bx, by, bz);
  if (x)
    *x = bx;
  if (y)
    *y = by;
  if (z)
    *z = bz;
  return offset;
}

u32 FindTextureSize_hook(u32 width, u32 height, u32 depth, u32 levels, u32 format, u32 dimension,
                         u32 tiled, u32 packed, u32 border, u32 , u32 pitch,
                         mapped_u32 out_width, mapped_u32 out_base, mapped_u32 out_mips) {
  u32 w = 0, b = 0, m = 0;
  const u32 result = FindTextureSize(width, height, depth, levels, format, dimension, tiled != 0,
                                     packed != 0, border, pitch, w, b, m);
  if (out_width)
    *out_width = w;
  if (out_base)
    *out_base = b;
  if (out_mips)
    *out_mips = m;
  return result;
}

void SetTextureHeader_hook(u32 type, u32 width, u32 height, u32 depth, u32 levels, u32 usage,
                           u32 format, u32 packing, u32 border, u32 exp_adjust, u32 pitch,
                           u32 texture, mapped_u32 base_size, mapped_u32 mip_size) {
  if (UnleashedCensusOn())
    NoteHookResource(texture, 4);
  u32 b = 0, m = 0;
  SetTextureHeader(type, width, height, depth, levels, usage, format, packing, border, exp_adjust,
                   pitch, texture, b, m);
  if (base_size)
    *base_size = b;
  if (mip_size)
    *mip_size = m;
}

u32 GetMaxMipLevels_hook(u32 width, u32 height, u32 depth, u32 border) {
  return GetMaxMipLevels(width, height, depth, border);
}

void SubresourceLayout_hook(u32 texture, u32 slice, u32 level, mapped_u32 row_pitch,
                            mapped_u32 slice_bytes, mapped_u32 level_bytes, mapped_u32 tail_offset,
                            mapped_u32 width, mapped_u32 height, mapped_u32 depth,
                            mapped_u32 address) {
  const Subresource s = SubresourceLayout(texture, slice, level);
  if (row_pitch)
    *row_pitch = s.row_pitch;
  if (slice_bytes)
    *slice_bytes = s.slice_bytes;
  if (level_bytes)
    *level_bytes = s.level_bytes;
  if (tail_offset)
    *tail_offset = s.tail_offset;
  if (width)
    *width = s.width;
  if (height)
    *height = s.height;
  if (depth)
    *depth = s.depth;
  if (address)
    *address = s.address;
}

void LevelLayout_hook(u32 texture, u32 level, mapped_u32 width, mapped_u32 height, mapped_u32 depth,
                      mapped_u32 pitch, mapped_u32 size) {
  const LevelSize l = LevelLayout(texture, level);
  if (width)
    *width = l.width;
  if (height)
    *height = l.height;
  if (depth)
    *depth = l.depth;
  if (pitch)
    *pitch = l.pitch;
  if (size)
    *size = l.size;
}

u32 D3DResource_AddRef_hook(u32 resource) {
  return AddRef(resource);
}
u32 D3DResource_Release_hook(u32 resource) {
  return Release(resource);
}
u32 D3DResource_GetType_hook(u32 resource) {
  return ResourceType(resource);
}

}

namespace renut::gpu::native {

u32 AddRefResource(u32 resource) {
  return AddRef(resource);
}

}

BANJO_RENUT_HOOK(sub_821E19A8, D3DDevice_CreateSurface_hook);
BANJO_RENUT_HOOK(sub_821E44E8, D3DResource_Destroy_hook);
BANJO_RENUT_HOOK(sub_821E4978, D3D_UnlockResource_hook);
BANJO_RENUT_HOOK(sub_821E4D40, D3DVertexBuffer_Unlock_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_824D0700, D3DSurface_UnlockRect_hook);
BANJO_RENUT_HOOK(sub_821E46E8, LockResource_hook);
BANJO_RENUT_HOOK(sub_821E4CF0, D3DVertexBuffer_Lock_hook);
BANJO_RENUT_HOOK(sub_821E4E00, D3DIndexBuffer_Lock_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_824D1918, D3D_LockSurface_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_824D19E0, D3D_Lock2DSurface_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_824D1A70, D3D_Lock3DSurface_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_8263E958, D3DArrayTexture_LockRect_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_824D2148, D3DLineTexture_LockRect_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_824D25B8, D3DSurface_LockRect_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_824D2620, D3DVolume_LockBox_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_8263EA48, D3D_Lock3DSurface_hook);
BANJO_RENUT_HOOK(sub_821E4AA0, D3DResource_AddRef_hook);
BANJO_RENUT_HOOK(sub_821E4B18, D3DResource_Release_hook);
BANJO_RENUT_HOOK(sub_821E4B98, D3DResource_GetType_hook);
BANJO_RENUT_HOOK(sub_821E1B10, D3DSurface_GetDesc_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_824D25D8, D3DVolume_GetDesc_hook);
BANJO_RENUT_HOOK(sub_821E0DA0, Get2DSurfaceDesc);
BANJO_RENUT_UNHOOKED_HOOK(sub_8263E970, Get2DSurfaceDesc);
BANJO_RENUT_UNHOOKED_HOOK(sub_824D1358, Get3DSurfaceDesc);
BANJO_RENUT_UNHOOKED_HOOK(sub_8263E978, Get3DSurfaceDesc);
BANJO_RENUT_HOOK(sub_821E09D8, LevelLayout_hook);
BANJO_RENUT_HOOK(sub_821E0EA0, SubresourceLayout_hook);
BANJO_RENUT_HOOK(sub_821E1878, D3DBaseTexture_GetLevelCount_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_8263E960, D3DArrayTexture_GetArraySize_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_824D06E8, D3DArrayTexture_UnlockRect_hook);
BANJO_RENUT_HOOK(sub_821E4E48, D3DConstantBuffer_Unlock_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_824D2090, D3DTexture_GetSurfaceLevel_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_824D2160, D3DCubeTexture_GetCubeMapSurface_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_824D2228, D3DVolumeTexture_GetVolumeLevel_hook);
BANJO_RENUT_HOOK(sub_821E4C28, D3DDevice_CreateVertexBuffer_hook);
BANJO_RENUT_HOOK(sub_821E4D50, D3DDevice_CreateIndexBuffer_hook);
BANJO_RENUT_HOOK(sub_821E1888, D3DDevice_CreateTexture_hook);
BANJO_RENUT_HOOK(sub_821E1310, SetTextureHeader_hook);
BANJO_RENUT_HOOK(sub_821E0478, FindTextureSize_hook);
BANJO_RENUT_HOOK(sub_821E02D0, GetMaxMipLevels_hook);
BANJO_RENUT_HOOK(sub_821E07E8, GetTextureDimensions_hook);
BANJO_RENUT_UNHOOKED_HOOK(sub_8263DCA8, GetGpuTextureDimensions_hook);
BANJO_RENUT_HOOK(sub_821E0238, BlockSizeOfGpuFormat_hook);
BANJO_RENUT_HOOK(sub_821E0358, AlignTextureDimensions_hook);
BANJO_RENUT_HOOK(sub_821E0880, GetMipTailLevelOffsetCoords_hook);
