#include <rex/sys_counters.h>
#include <rex/perf/report_interval.h>
#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include <switch.h>

#include "rex/ui/switch_apm.h"

extern "C" int RexSwitchSystemCore(void);
extern "C" int RexSwitchApplyNamedPriority(unsigned handle, const char* name);
extern "C" int RexSwitchSystemCoreMode(void);
extern "C" unsigned RexSwitchAppCoreMask(void);
extern "C" unsigned RexSwitchProcessCoreMask(void);
extern "C" unsigned RexSwitchSystemCoreThread(void);
extern "C" void RexSwitchForgetSystemCoreThread(unsigned handle);
extern "C" bool RexSwitchCoreIdleSample(int core, unsigned long long* idle_ticks, unsigned long long* at_ticks);
#include "rex/ui/switch_saltynx.h"
#include "rex/ui/switch_sysclk.h"

extern "C" {
void _start(void);
const char* RexSwitchLogDir(void);
size_t RexGmCommittedBytes(void);
size_t RexGmMappedBytes(void);
int RexGmProtectionMode(void);
Result __real_threadCreate(Thread* t, ThreadFunc entry, void* arg, void* stack_mem,
                           size_t stack_sz, int prio, int cpuid);
Result __real_threadClose(Thread* t);
Result __real_svcSetThreadCoreMask(Handle handle, s32 preferred_core, u32 affinity_mask);
Result __real_nvFenceWait(NvFence* f, s32 timeout_us);
Result __real_nvGpuChannelKickoff(NvGpuChannel* c);
Result __real_nvMapCreate(NvMap* m, void* cpu_addr, u32 size, u32 align, NvKind kind, bool is_cpu_cacheable);
Result __real_nvAddressSpaceAllocFixed(NvAddressSpace* a, bool sparse, u64 size, iova_t iova);
Result __real_nvioctlNvhostAsGpu_MapBufferEx(u32 fd, u32 flags, u32 kind, u32 nvmap_handle, u32 page_size,
                                             u64 buffer_offset, u64 mapping_size, u64 input_offset, u64* offset);
void __real_armDCacheClean(void* addr, size_t size);
Result __real_nwindowQueueBuffer(NWindow* nw, s32 slot, const NvMultiFence* fence);
Result __real_nwindowDequeueBuffer(NWindow* nw, s32* out_slot, NvMultiFence* out_fence);
Result __real_bqDequeueBuffer(Binder* b, bool async, u32 width, u32 height, s32 format, u32 usage, s32* buf,
                              NvMultiFence* fence);
void __real_svcSleepThread(s64 nano);
}

namespace rex::syscount {
std::atomic<bool> g_switch_counting{true};
}

namespace rex::cvar {
std::string GetFlagByName(std::string_view name);
}

namespace {

constexpr size_t kMaxThreads = 160;
constexpr u64 kSampleIntervalNs = 1000000ULL;
constexpr u64 kSecondNs = 1000000000ULL;

std::atomic<uint32_t> g_resolution{(1280u << 16) | 720u};
constexpr u64 kPassiveIntervalNs = 100000000ULL;
std::string FindStackProfileFlag() {
  const std::string log_dir = RexSwitchLogDir();
  std::string nro_dir;
  constexpr const char kSuffix[] = "logs/rex/";
  if (log_dir.size() > sizeof(kSuffix) - 1 &&
      log_dir.compare(log_dir.size() - (sizeof(kSuffix) - 1),
                      sizeof(kSuffix) - 1, kSuffix) == 0) {
    nro_dir = log_dir.substr(0, log_dir.size() - (sizeof(kSuffix) - 1));
  }
  const std::string candidates[] = {
      log_dir + "perfil_pilas.flag",
      log_dir + "stacks_profile.flag",
      nro_dir.empty() ? std::string() : nro_dir + "perfil_pilas.flag",
      nro_dir.empty() ? std::string() : nro_dir + "stacks_profile.flag",
  };
  for (const std::string &path : candidates) {
    if (path.empty())
      continue;
    if (FILE *flag = std::fopen(path.c_str(), "r")) {
      std::fclose(flag);
      return path;
    }
  }
  return {};
}
std::atomic<bool> g_stacks_active{false};
constexpr u64 kReportSeconds = 10;
constexpr u64 kStartDelayNs = 8000000000ULL;
constexpr size_t kMaxSamples = 1 << 15;
constexpr size_t kFrames = 10;
constexpr unsigned kCounterCount = 64;
}
extern "C" const char* RexAppBuildStamp(void);
extern "C" void RexReadCensusDump(FILE* f);
extern "C" void RexSpecLoadReport(FILE* f);
extern "C" uint32_t g_rex_read_census;
extern "C" uint8_t* RexGmBase(void);
namespace {
bool g_write_reports = true;
std::atomic<bool>& g_perf_add_on = rex::syscount::g_switch_counting;

std::string ReportPath() {
  return std::string(RexSwitchLogDir()) + "rex_profile.log";
}

struct Slot {
  std::atomic<u32> handle{0};
  char name[32]{};
  u32 seen = 0;
  u64 last_ticks = 0;
  bool busy = true;
  double cpu = 0.0;
  std::atomic<u64> stack_deepest{0};
  std::atomic<u64> yields{0}, sleeps{0}, sleep_ticks{0}, long_sleeps{0};
  u64 last_yields = 0, last_sleeps = 0, last_sleep_ticks = 0, last_long = 0;
  double yields_s = 0.0, sleeps_s = 0.0, sleep_ms = 0.0, long_s = 0.0;
};
Slot g_slots[kMaxThreads];
std::atomic<u64> g_stack_deepest_all{0};
std::atomic<int> g_exclusive_core{-1};
std::atomic<bool> g_light_core{false};
std::atomic<bool> g_core_render{false};

struct Sample {
  u64 pc;
  u64 lr;
  u64 frames[kFrames];
  u16 slot;
  u8 ea_kind;
  u8 ea_size;
  u8 ea_class;
  u64 tick;
  u64 ea;
};

bool g_addr_census = false;
enum : u8 { kAccNone = 0, kAccLoad = 1, kAccStore = 2, kAccPrefetch = 3 };
constexpr unsigned kAddrClasses = 12;
const char* const kAddrClassNames[kAddrClasses] = {
    "?",          "guest 0-1 MB (cards)", "guest 00-3F",     "guest 40-7F", "guest image 80-9F", "guest A0 (64 KB)",
    "guest C0 (16 MB)", "guest E0 (4 KB)", "window over 4 GB", "host stack",  "host module",       "host other"};

u64 CtxReg(const ThreadContext& c, unsigned n, bool sp31) {
  if (n < 29) return c.cpu_gprs[n].x;
  if (n == 29) return c.fp;
  if (n == 30) return c.lr;
  return sp31 ? c.sp : 0;
}

u64 SignExtend(u64 v, unsigned bits) {
  const u64 m = u64(1) << (bits - 1);
  v &= (u64(1) << bits) - 1;
  return (v ^ m) - m;
}

u8 DecodeAccess(u32 i, u64 pc, const ThreadContext& c, u64& ea, u8& size) {
  ea = 0;
  size = 0;
  if ((i & 0x0A000000u) != 0x08000000u) return kAccNone;
  const u64 xn = CtxReg(c, (i >> 5) & 31, true);
  const bool v = (i >> 26) & 1;
  if ((i & 0x3F000000u) == 0x08000000u) {
    ea = xn;
    size = u8(1u << (i >> 30));
    if ((i >> 21) & 1) size = u8(size * 2);
    return ((i >> 22) & 1) ? kAccLoad : kAccStore;
  }
  if ((i & 0x3B000000u) == 0x18000000u) {
    ea = pc + (SignExtend((i >> 5) & 0x7FFFF, 19) << 2);
    const unsigned opc = i >> 30;
    if (!v && opc == 3) return kAccPrefetch;
    size = v ? u8(4u << opc) : u8(opc == 1 ? 8 : 4);
    return kAccLoad;
  }
  if ((i & 0xBE000000u) == 0x0C000000u) {
    ea = xn;
    return ((i >> 22) & 1) ? kAccLoad : kAccStore;
  }
  if ((i & 0x38000000u) == 0x28000000u) {
    const unsigned opc = i >> 30;
    const unsigned scale = v ? 2 + opc : (opc == 2 ? 3 : 2);
    const unsigned mode = (i >> 23) & 3;
    ea = mode == 1 ? xn : xn + (SignExtend((i >> 15) & 0x7F, 7) << scale);
    size = u8(2u << scale);
    return ((i >> 22) & 1) ? kAccLoad : kAccStore;
  }
  if ((i & 0x38000000u) == 0x38000000u) {
    const unsigned sz = i >> 30, opc = (i >> 22) & 3;
    const unsigned scale = (v && (opc & 2)) ? 4 : sz;
    u8 kind;
    if (!v && sz == 3 && opc == 2) {
      kind = kAccPrefetch;
    } else if (v) {
      kind = (opc & 1) ? kAccLoad : kAccStore;
    } else {
      kind = opc == 0 ? kAccStore : kAccLoad;
    }
    if ((i >> 24) & 1) {
      ea = xn + (u64((i >> 10) & 0xFFF) << scale);
    } else if (!((i >> 21) & 1)) {
      ea = ((i >> 10) & 3) == 1 ? xn : xn + SignExtend((i >> 12) & 0x1FF, 9);
    } else if (((i >> 10) & 3) == 2) {
      u64 m = CtxReg(c, (i >> 16) & 31, false);
      const unsigned option = (i >> 13) & 7;
      if (option == 2) {
        m = u32(m);
      } else if (option == 6) {
        m = u64(s64(s32(u32(m))));
      }
      ea = xn + (m << (((i >> 12) & 1) ? scale : 0));
    } else {
      return kAccNone;
    }
    size = u8(1u << scale);
    return kind;
  }
  return kAccNone;
}

u8 AddrClass(u64 ea, u64 sp, u64 gm, u64 image) {
  if (gm && ea >= gm && ea - gm < 0x100000000ull) {
    const u64 g = ea - gm;
    if (g < 0x100000) return 1;
    if (g < 0x40000000) return 2;
    if (g < 0x80000000) return 3;
    if (g < 0xA0000000) return 4;
    if (g < 0xC0000000) return 5;
    if (g < 0xE0000000) return 6;
    return 7;
  }
  if (gm && ea >= gm + 0x100000000ull && ea < gm + 0x130000000ull) return 8;
  if (ea + 0x10000 >= sp && ea < sp + 0x100000) return 9;
  if (ea >= image && ea < image + 0x10000000) return 10;
  return 11;
}

constexpr size_t kMaxHitches = 256;
struct WindowHitch {
  u64 start;
  u64 end;
};
WindowHitch g_hitches[kMaxHitches];
std::atomic<u32> g_num_hitches{0};
Sample g_samples[kMaxSamples];
size_t g_sample_count = 0;

constexpr unsigned kCounterShards = 8;
struct alignas(64) CounterShard {
  std::atomic<u64> c[kCounterCount];
};
CounterShard g_counter_shards[kCounterShards];

inline std::atomic<u64>& CounterOf(unsigned id) {
  const uintptr_t tls = reinterpret_cast<uintptr_t>(armGetTls());
  return g_counter_shards[(tls >> 9) % kCounterShards].c[id];
}

u64 CounterRead(unsigned id) {
  u64 sum = 0;
  for (const CounterShard& shard : g_counter_shards) {
    sum += shard.c[id].load(std::memory_order_relaxed);
  }
  return sum;
}

enum : unsigned {
  kFenceQuery,
  kFenceWait,
  kKickoff,
  kNvMapCached,
  kNvMapNoCache,
  kReserveAddress,
  kMappingGpu,
  kCacheClean,
  kQueueBuffer,
  kDequeueBuffer,
  kSleep0,
  kSleepYield,
  kSleepShort,
  kSleepLong,
  kCallsCount,
};
struct Calls {
  std::atomic<u64> n{0};
  std::atomic<u64> ticks{0};
  std::atomic<u64> bytes{0};
};
constexpr unsigned kCallShards = 8;
struct alignas(64) CallShard {
  Calls calls[kCallsCount];
};
CallShard g_call_shards[kCallShards];

inline Calls& CallsOf(unsigned id) {
  const uintptr_t tls = reinterpret_cast<uintptr_t>(armGetTls());
  return g_call_shards[(tls >> 9) % kCallShards].calls[id];
}

std::atomic<bool> g_count_calls{true};

inline void Note(unsigned id, u64 from, u64 bytes = 0) {
  if (!g_count_calls.load(std::memory_order_relaxed)) return;
  const u64 ticks = armGetSystemTick() - from;
  Calls& l = CallsOf(id);
  l.n.fetch_add(1, std::memory_order_relaxed);
  l.ticks.fetch_add(ticks, std::memory_order_relaxed);
  if (bytes) {
    l.bytes.fetch_add(bytes, std::memory_order_relaxed);
  }
}

struct Mode {
  u32 mask;
  const char* name;
};
constexpr Mode kModes[] = {
    {0, "normal"},
    {1, "no draws"},
    {2, "no transfers"},
    {4, "no resolves"},
    {8, "no texture loads"},
    {16, "no presentation effect"},
    {32, "no tile dispatch"},
    {63, "nothing"},
};
constexpr size_t kModeCount = sizeof(kModes) / sizeof(kModes[0]);

std::atomic<bool> g_ab_active{false};
std::atomic<u32> g_skip_mask{0};

extern "C" void RexSwitchPerfToggleAb(void) {
  const bool new_value = !g_ab_active.load(std::memory_order_relaxed);
  g_ab_active.store(new_value, std::memory_order_relaxed);
  if (!new_value) {
    g_skip_mask.store(0, std::memory_order_relaxed);
  }
}

void LimitOfMapping(u64* used_mb, u64* cap_mb, u64* process_mb, u64* total_mb) {
  *used_mb = *cap_mb = *process_mb = *total_mb = 0;
  u64 v = 0;
  if (R_SUCCEEDED(svcGetInfo(&v, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0))) {
    *process_mb = v >> 20;
  }
  if (R_SUCCEEDED(svcGetInfo(&v, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0))) {
    *total_mb = v >> 20;
  }
  Handle reslimit = INVALID_HANDLE;
  if (R_FAILED(svcGetInfo(&v, InfoType_ResourceLimit, CUR_PROCESS_HANDLE, 0))) {
    return;
  }
  reslimit = static_cast<Handle>(v);
  s64 actual = 0, cap = 0;
  if (R_SUCCEEDED(svcGetResourceLimitCurrentValue(&actual, reslimit, LimitableResource_Memory))) {
    *used_mb = static_cast<u64>(actual) >> 20;
  }
  if (R_SUCCEEDED(svcGetResourceLimitLimitValue(&cap, reslimit, LimitableResource_Memory))) {
    *cap_mb = static_cast<u64>(cap) >> 20;
  }
  svcCloseHandle(reslimit);
}

u64 g_base = 0, g_text_lo = 0, g_text_hi = 0;
Thread g_thread;

void Register(Handle h) {
  if (!h) {
    return;
  }
  for (auto& s : g_slots) {
    u32 expected = 0;
    if (s.handle.compare_exchange_strong(expected, h)) {
      s.name[0] = 0;
      s.stack_deepest.store(0, std::memory_order_relaxed);
      s.last_yields = s.yields.load(std::memory_order_relaxed);
      s.last_sleeps = s.sleeps.load(std::memory_order_relaxed);
      s.last_sleep_ticks = s.sleep_ticks.load(std::memory_order_relaxed);
      s.last_long = s.long_sleeps.load(std::memory_order_relaxed);
      return;
    }
  }
}

void Unregister(Handle h) {
  if (!h) {
    return;
  }
  for (auto& s : g_slots) {
    u32 expected = h;
    if (s.handle.compare_exchange_strong(expected, 0)) {
      return;
    }
  }
}

bool InText(u64 addr) { return addr >= g_text_lo && addr < g_text_hi; }

void PrintAddr(FILE* f, u64 addr) {
  if (InText(addr)) {
    std::fprintf(f, "image+0x%" PRIx64, addr - g_base);
  } else {
    std::fprintf(f, "0x%016" PRIx64, addr);
  }
}

bool AfterSvc(u64 pc) {
  if (!InText(pc) || pc < g_text_lo + 4) {
    return false;
  }
  auto is_svc = [](u32 insn) { return (insn & 0xFFE0001Fu) == 0xD4000001u; };
  return is_svc(*reinterpret_cast<const u32*>(pc - 4)) ||
         (InText(pc + 4) && is_svc(*reinterpret_cast<const u32*>(pc)));
}

struct Count {
  u64 addr;
  u32 n;
};

std::vector<Count> Histogram(std::vector<u64>& addrs) {
  std::sort(addrs.begin(), addrs.end());
  std::vector<Count> out;
  for (u64 a : addrs) {
    if (out.empty() || out.back().addr != a) {
      out.push_back({a, 1});
    } else {
      ++out.back().n;
    }
  }
  std::sort(out.begin(), out.end(), [](const Count& x, const Count& y) { return x.n > y.n; });
  return out;
}

static bool GuestThreadName(const char* n) {
  return std::strncmp(n, "XThread", 7) == 0 || std::strncmp(n, "XT@", 3) == 0 ||
         std::strncmp(n, "Main XThread", 12) == 0;
}

void ApplyExclusiveCore(FILE* f, const std::vector<size_t>& order) {
  static u32 pinned = 0;
  const int k = g_exclusive_core.load(std::memory_order_relaxed);
  if (k < 0 || k > 2) return;
  const u64 bit = 1ull << k;
  if (!pinned) {
    for (size_t i : order) {
      const Slot& s = g_slots[i];
      if (!GuestThreadName(s.name)) continue;
      if (s.cpu < 60.0) break;
      if (R_SUCCEEDED(svcSetThreadCoreMask(s.handle.load(), k, bit))) {
        pinned = s.handle.load();
        std::fprintf(f, "-- exclusive core %d for \"%s\" (CPU %.1f%%)\n", k, s.name, s.cpu);
      }
      break;
    }
    if (!pinned) return;
  }
  static u32 raised = 0;
  if (g_core_render.load(std::memory_order_relaxed) && !raised) {
    for (size_t i : order) {
      const Slot& s = g_slots[i];
      if (s.handle.load() == pinned || !GuestThreadName(s.name)) continue;
      if (s.cpu < 35.0) break;
      if (R_SUCCEEDED(svcSetThreadPriority(s.handle.load(), 0x2B))) {
        raised = s.handle.load();
        std::fprintf(f, "-- priority 0x2B for \"%s\" (CPU %.1f%%)\n", s.name, s.cpu);
      }
      break;
    }
  }
  const bool light = g_light_core.load(std::memory_order_relaxed);
  for (size_t i = 0; i < kMaxThreads; ++i) {
    const u32 h = g_slots[i].handle.load();
    if (!h || h == pinned) continue;
    s32 preferred = -1;
    u64 mask = 0;
    if (R_FAILED(svcGetThreadCoreMask(&preferred, &mask, h))) continue;
    if (light && GuestThreadName(g_slots[i].name) && g_slots[i].cpu < 35.0) {
      if (mask == 0x6 || mask == 0x5 || mask == 0x3) svcSetThreadCoreMask(h, -3, mask | bit);
      continue;
    }
    if (!(mask & bit) || mask == bit) continue;
    const u64 new_entry = mask & ~bit;
    if (preferred == k || (preferred >= 0 && !(new_entry & (1ull << preferred)))) preferred = -1;
    svcSetThreadCoreMask(h, preferred, new_entry);
  }
}

void AddressCensus(FILE* f, const std::vector<Sample>& samples, const std::vector<size_t>& order) {
  const u64 gm = reinterpret_cast<u64>(RexGmBase());
  bool header = false;
  for (size_t i : order) {
    u32 running = 0, mem = 0, crossing = 0;
    u32 kinds[4]{}, cls[kAddrClasses]{};
    std::vector<u32> regions(256, 0);
    std::vector<u32> sets(256, 0);
    std::vector<u64> pages, blocks;
    std::vector<const Sample*> mems;
    for (const Sample& m : samples) {
      if (m.slot != i || AfterSvc(m.pc)) continue;
      ++running;
      if (!m.ea_kind) continue;
      ++mem;
      mems.push_back(&m);
      ++kinds[m.ea_kind & 3];
      ++cls[m.ea_class < kAddrClasses ? m.ea_class : 0];
      if (m.ea_size && (m.ea & 63) + m.ea_size > 64) ++crossing;
      if (m.ea_class >= 1 && m.ea_class <= 7) ++regions[u32((m.ea - gm) >> 24) & 255];
      ++sets[(m.ea >> 6) & 255];
      pages.push_back(m.ea >> 12);
      blocks.push_back(m.ea >> 21);
    }
    if (mem < 50) continue;
    if (!header) {
      std::fprintf(f, "\n== addresses at the sampled loads and stores (switch_profile_addresses) ==\n");
      header = true;
    }
    std::sort(pages.begin(), pages.end());
    std::sort(blocks.begin(), blocks.end());
    const size_t npages = size_t(std::unique(pages.begin(), pages.end()) - pages.begin());
    const size_t nblocks = size_t(std::unique(blocks.begin(), blocks.end()) - blocks.begin());
    const Slot& s = g_slots[i];
    std::fprintf(f,
                 "-- thread \"%s\": %u samples running, %u at a load or store (%u loads, %u stores, %u prefetches), %u "
                 "crossing a 64-byte line; %zu distinct 4 KB pages, %zu distinct 2 MB blocks\n",
                 s.name[0] ? s.name : "?", running, mem, kinds[kAccLoad], kinds[kAccStore], kinds[kAccPrefetch],
                 crossing, npages, nblocks);
    std::fprintf(f, "   where:");
    for (unsigned c = 1; c < kAddrClasses; ++c) {
      if (cls[c]) std::fprintf(f, " %s %.1f%% (%u);", kAddrClassNames[c], double(cls[c]) * 100.0 / double(mem), cls[c]);
    }
    if (cls[0]) std::fprintf(f, " ? %u;", cls[0]);
    std::fputc('\n', f);
    std::vector<std::pair<u32, u32>> top;
    for (u32 r = 0; r < 256; ++r) {
      if (regions[r]) top.push_back({regions[r], r});
    }
    std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::fprintf(f, "   guest 16 MB regions (%zu):", top.size());
    for (size_t k = 0; k < top.size() && k < 16; ++k) {
      std::fprintf(f, " %08X %.1f%%", top[k].second << 24, double(top[k].first) * 100.0 / double(mem));
    }
    std::fputc('\n', f);
    top.clear();
    for (u32 r = 0; r < 256; ++r) {
      if (sets[r]) top.push_back({sets[r], r});
    }
    std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::fprintf(f, "   L1 sets used %zu of 256; the most in one set:", top.size());
    for (size_t k = 0; k < top.size() && k < 8; ++k) {
      std::fprintf(f, " %u (set %02X)", top[k].first, top[k].second);
    }
    std::fputc('\n', f);
    {
      std::vector<std::pair<u64, u32>> lines;
      for (const Sample* m : mems) {
        if (m->ea_class != 10) continue;
        const u64 line = (m->ea - g_base) >> 6;
        auto it = std::find_if(lines.begin(), lines.end(), [line](const auto& p) { return p.first == line; });
        if (it != lines.end()) {
          ++it->second;
        } else if (lines.size() < 512) {
          lines.push_back({line, 1});
        }
      }
      std::sort(lines.begin(), lines.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
      std::fprintf(f, "   module lines (%zu):", lines.size());
      for (size_t k = 0; k < lines.size() && k < 16; ++k) {
        std::fprintf(f, " %u image+0x%" PRIx64 ";", lines[k].second, lines[k].first << 6);
      }
      std::fputc('\n', f);
    }
    {
      struct Region {
        u64 addr, size;
        u32 type, attr, perm, samples, loads;
      };
      std::vector<Region> regs;
      u32 rest = 0;
      for (const Sample* m : mems) {
        if (m->ea_class != 11) continue;
        ++rest;
        auto it = std::find_if(regs.begin(), regs.end(),
                               [m](const Region& r) { return m->ea >= r.addr && m->ea - r.addr < r.size; });
        if (it == regs.end()) {
          MemoryInfo mi{};
          u32 pi = 0;
          if (regs.size() >= 256 || R_FAILED(svcQueryMemory(&mi, &pi, m->ea)) || mi.size == 0) continue;
          regs.push_back({mi.addr, mi.size, mi.type, mi.attr, mi.perm, 0, 0});
          it = regs.end() - 1;
        }
        ++it->samples;
        if ((m->ea_kind & 3) == kAccLoad) ++it->loads;
      }
      std::sort(regs.begin(), regs.end(), [](const Region& a, const Region& b) { return a.samples > b.samples; });
      u32 uncached = 0, device = 0;
      for (const Region& r : regs) {
        if (r.attr & MemAttr_IsUncached) uncached += r.samples;
        if (r.attr & MemAttr_IsDeviceMapped) device += r.samples;
      }
      std::fprintf(f, "   the rest by region (%zu regions, %u samples; uncached %u, device-mapped %u):", regs.size(),
                   rest, uncached, device);
      for (size_t k = 0; k < regs.size() && k < 8; ++k) {
        const Region& r = regs[k];
        std::fprintf(f, " %u (%u loads) 0x%" PRIx64 "+%" PRIu64 " KB type %u attr %X perm %X;", r.samples, r.loads,
                     r.addr, r.size >> 10, r.type, r.attr, r.perm);
      }
      std::fputc('\n', f);
    }
    for (size_t k = 0; k < top.size() && k < 3; ++k) {
      std::vector<std::pair<u64, u32>> lines;
      u8 line_class[16]{};
      for (const Sample* m : mems) {
        if (((m->ea >> 6) & 255) != top[k].second) continue;
        const u64 line = m->ea >> 6;
        auto it = std::find_if(lines.begin(), lines.end(), [line](const auto& p) { return p.first == line; });
        if (it != lines.end()) {
          ++it->second;
        } else if (lines.size() < 16) {
          line_class[lines.size()] = m->ea_class;
          lines.push_back({line, 1});
        }
      }
      std::fprintf(f, "   set %02X: %zu lines:", top[k].second, lines.size());
      for (size_t j = 0; j < lines.size() && j < 8; ++j) {
        const u64 a = lines[j].first << 6;
        const u8 c = line_class[j];
        if (c >= 1 && c <= 7) {
          std::fprintf(f, " %u guest %08X;", lines[j].second, u32(a - gm));
        } else if (c == 10) {
          std::fprintf(f, " %u image+0x%" PRIx64 ";", lines[j].second, a - g_base);
        } else {
          std::fprintf(f, " %u %s 0x%" PRIx64 ";", lines[j].second, c < kAddrClasses ? kAddrClassNames[c] : "?", a);
        }
      }
      std::fputc('\n', f);
    }
  }
}

rex::perf::ReportInterval g_report_interval;
bool g_report_exact_interval = true;

void Report(u64 elapsed_ticks, u64 tick_freq, u64 counters_last[kCounterCount],
            const char* mode) {
  elapsed_ticks = g_report_interval.Take(elapsed_ticks, armGetSystemTick(), g_report_exact_interval);
  const double seconds = double(elapsed_ticks) / double(tick_freq);

  u64 counters_now[kCounterCount];
  for (unsigned i = 0; i < kCounterCount; ++i) {
    counters_now[i] = CounterRead(i);
  }

  std::vector<size_t> order;
  for (size_t i = 0; i < kMaxThreads; ++i) {
    Slot& s = g_slots[i];
    const u32 h = s.handle.load();
    if (!h) {
      s.seen = 0;
      continue;
    }
    u64 ticks = 0;
    if (R_FAILED(svcGetInfo(&ticks, InfoType_ThreadTickCount, h, UINT64_MAX))) {
      continue;
    }
    if (s.seen != h) {
      s.seen = h;
      s.last_ticks = ticks;
      s.busy = true;
      s.cpu = 0.0;
      continue;
    }
    s.cpu = double(ticks - s.last_ticks) * 100.0 / double(elapsed_ticks);
    s.last_ticks = ticks;
    {
      const double seconds = double(elapsed_ticks) / double(armGetSystemTickFreq());
      const u64 y = s.yields.load(std::memory_order_relaxed), n = s.sleeps.load(std::memory_order_relaxed);
      const u64 t = s.sleep_ticks.load(std::memory_order_relaxed), l = s.long_sleeps.load(std::memory_order_relaxed);
      s.yields_s = double(y - s.last_yields) / seconds;
      s.sleeps_s = double(n - s.last_sleeps) / seconds;
      s.sleep_ms = n != s.last_sleeps ? double(t - s.last_sleep_ticks) * 1000.0 / double(armGetSystemTickFreq()) /
                                            double(n - s.last_sleeps)
                                      : 0.0;
      s.long_s = double(l - s.last_long) / seconds;
      s.last_yields = y;
      s.last_sleeps = n;
      s.last_sleep_ticks = t;
      s.last_long = l;
    }
    s.busy = true;
    order.push_back(i);
  }
  std::sort(order.begin(), order.end(),
            [](size_t a, size_t b) { return g_slots[a].cpu > g_slots[b].cpu; });

  FILE* f = g_write_reports ? std::fopen(ReportPath().c_str(), "a") : nullptr;
  if (!f) {
    g_sample_count = 0;
    return;
  }

  ApplyExclusiveCore(f, order);

  u64 lim_used = 0, lim_cap = 0, proc_used = 0, proc_total = 0;
  LimitOfMapping(&lim_used, &lim_cap, &proc_used, &proc_total);

  double total_cpu = 0.0;
  for (size_t i : order) {
    total_cpu += g_slots[i].cpu;
  }
  std::fprintf(f,
               "==== %.1f s | mode: %s | game %.1f fps | CPU total %.0f%% (400%% = 4 cores) | faults/s: "
               "emulated read %.0f, SDK handler %.0f, emulated retry %.0f, SEH %.0f, "
               "physical committed %.0f, views %.0f | guest %zu/%zu MB (backing/mapped) | "
               "mapping limit %llu/%llu MB, process %llu/%llu MB | "
               "samples %zu | watching: %s | samplers: %.0f new/s, %.0f stalls/s\n",
               seconds, mode, double(counters_now[0] - counters_last[0]) / seconds, total_cpu,
               double(counters_now[1] - counters_last[1]) / seconds,
               double(counters_now[2] - counters_last[2]) / seconds,
               double(counters_now[3] - counters_last[3]) / seconds,
               double(counters_now[4] - counters_last[4]) / seconds,
               double(counters_now[17] - counters_last[17]) / seconds,
               double(counters_now[18] - counters_last[18]) / seconds,
               RexGmCommittedBytes() >> 20, RexGmMappedBytes() >> 20,
               (u64)lim_used, (u64)lim_cap, (u64)proc_used, (u64)proc_total, g_sample_count,
                (RexGmProtectionMode() == 1   ? "permissions (readable pages)"
                 : RexGmProtectionMode() == 2 ? "unmapping (every read faults)"
                                              : "untested"),
                double(counters_now[20] - counters_last[20]) / seconds,
                double(counters_now[19] - counters_last[19]) / seconds);
  RexSpecLoadReport(f);
  RexReadCensusDump(f);
  const auto delta = [&](unsigned id) { return double(counters_now[id] - counters_last[id]); };
  const double frames = delta(0);
  const u64 audio_peak = g_counter_shards[0].c[23].exchange(0, std::memory_order_relaxed);
  std::fprintf(f,
               "     audio: %.0f client blocks mixed, %.0f requests without data, "
               "%.0f silent gaps inside sound in the game's own blocks (%.0f blocks, up to 256 ms each), "
               "%.0f/%.0f audout buffers with non-zero PCM, %.0f saturated samples (above 1.0 before clipping), "
               "%.0f non-finite, %.0f buffers with a peak of 0.98 or more, maximum peak %.3f | audout played %.0f samples (%.0f Hz), "
               "%.0f wakes with every buffer released | console in %s mode\n",
               delta(24), delta(25), delta(34), delta(33), delta(26), delta(27), delta(21), delta(59), delta(22),
               double(audio_peak) / 10000.0, delta(57), delta(57) / seconds, delta(58),
               rex::ui::switch_saltynx::BaseMode(appletGetOperationMode() == AppletOperationMode_Console)
                   ? "docked"
                   : "handheld");
  {
    const auto reverse = rex::ui::switch_saltynx::ReverseState();
    const bool real = appletGetOperationMode() == AppletOperationMode_Console;
    if (!reverse.has) {
      std::fprintf(f, "     Reverse-NX: no block (console %s, it rules)\n",
                   real ? "docked" : "in hand");
    } else {
      std::fprintf(f,
                   "     Reverse-NX: says %s, rules %s (Controlled by system %s), the game has asked: %s; "
                   "real console %s -> obeying %s\n",
                   reverse.in_base ? "docked" : "handheld", reverse.by_default ? "the console" : "Reverse-NX",
                   reverse.by_default ? "Yes" : "No", reverse.plugin_active ? "yes" : "no",
                   real ? "docked" : "in hand",
                   rex::ui::switch_saltynx::BaseMode(real) ? "docked" : "handheld");
    }
  }
  {
    static bool started = false;
    static u64 cores_mask = 0;
    if (!started) {
      started = true;
      if (R_FAILED(svcGetInfo(&cores_mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0))) {
        cores_mask = 0;
      }
    }
    unsigned cores = 0;
    for (unsigned i = 0; i < 64; ++i) {
      cores += unsigned((cores_mask >> i) & 1);
    }
    static bool ts_started = false;
    static bool has_ts = false;
    static TsSession ts_soc{}, ts_board{};
    if (!ts_started) {
      ts_started = true;
      if (R_SUCCEEDED(tsInitialize())) {
        has_ts = R_SUCCEEDED(tsOpenSession(&ts_soc, TsDeviceCode_LocationExternal)) &&
                 R_SUCCEEDED(tsOpenSession(&ts_board, TsDeviceCode_LocationInternal));
      }
    }
    float degrees_soc = 0.0f, degrees_board = 0.0f;
    if (has_ts) {
      tsSessionGetTemperature(&ts_soc, &degrees_soc);
      tsSessionGetTemperature(&ts_board, &degrees_board);
    }
    std::fprintf(f,
                 "     process cores %u (mask 0x%llX) | SoC %.1f C, board %.1f C%s\n", cores,
                 (unsigned long long)cores_mask, double(degrees_soc), double(degrees_board),
                 has_ts ? "" : " (ts not available)");
    const int system_core = RexSwitchSystemCore();
    if (system_core >= 0) {
      static unsigned long long last_idle = 0, last_at = 0;
      unsigned long long idle = 0, at = 0;
      if (RexSwitchCoreIdleSample(system_core, &idle, &at)) {
        if (last_at != 0 && at > last_at) {
          std::fprintf(f, "     system core %d: idle %.1f%% (banjo_system_core %d; game threads on 0x%X)\n",
                       system_core, 100.0 * double(idle - last_idle) / double(at - last_at),
                       RexSwitchSystemCoreMode(), RexSwitchAppCoreMask());
        }
        last_idle = idle;
        last_at = at;
      }
    }
  }
  {
    static u64 last[kCallsCount][3];
    double n[kCallsCount], ms[kCallsCount], mb[kCallsCount];
    for (unsigned i = 0; i < kCallsCount; ++i) {
      u64 vn = 0, vt = 0, vb = 0;
      for (const CallShard& shard : g_call_shards) {
        vn += shard.calls[i].n.load(std::memory_order_relaxed);
        vt += shard.calls[i].ticks.load(std::memory_order_relaxed);
        vb += shard.calls[i].bytes.load(std::memory_order_relaxed);
      }
      n[i] = double(vn - last[i][0]) / seconds;
      ms[i] = double(vt - last[i][1]) * 1000.0 / double(tick_freq) / seconds;
      mb[i] = double(vb - last[i][2]) / 1048576.0 / seconds;
      last[i][0] = vn;
      last[i][1] = vt;
      last[i][2] = vb;
    }
    std::fprintf(f,
                 "     libnx per second (calls and ms inside): fences queried %.0f (%.1f ms), waited %.0f "
                 "(%.1f ms) | kickoff %.0f (%.1f ms) | NvMap new %.1f cached (%.1f MB) and %.1f uncached "
                 "(%.1f MB), %.1f ms | GPU addresses %.1f (%.1f ms), mappings %.1f (%.1f MB, %.1f ms) | "
                 "armDCacheClean %.0f (%.1f MB, %.1f ms) | window queue %.1f (%.1f ms), dequeue buffer %.1f "
                 "(%.1f ms) | svcSleepThread: 0 %.0f, yield %.0f, up to 1 ms %.0f (%.1f ms), more %.0f\n",
                 n[kFenceQuery], ms[kFenceQuery], n[kFenceWait], ms[kFenceWait], n[kKickoff],
                 ms[kKickoff], n[kNvMapCached], mb[kNvMapCached], n[kNvMapNoCache], mb[kNvMapNoCache],
                 ms[kNvMapCached] + ms[kNvMapNoCache], n[kReserveAddress], ms[kReserveAddress],
                 n[kMappingGpu], mb[kMappingGpu], ms[kMappingGpu], n[kCacheClean], mb[kCacheClean], ms[kCacheClean],
                 n[kQueueBuffer], ms[kQueueBuffer], n[kDequeueBuffer], ms[kDequeueBuffer], n[kSleep0],
                 n[kSleepYield], n[kSleepShort], ms[kSleepShort], n[kSleepLong]);
  }
  std::fprintf(f,
               "     system per second: alertable waits: %.0f poll-slice wakes, %.0f woken by APC hint | "
               "WaitMultiple: %.0f parked, %.0f woken by signal, %.0f safety re-polls, %.0f legacy 1 ms polls | "
               "timestamp timer ticks %.0f | UpdateGuestClock %.0f calls, %.0f contended | ObjectTable lookups "
               "%.0f, %.0f contended | VolumeChangeMask %.0f | vblank thread wakes %.0f | native audio DSP calls "
               "%.0f, %.0f mismatches | critical-section host waits %.0f | signals with nobody blocked (no wake "
               "syscall, thread_signal_skip_idle) %.0f | in the window (port 405): event releases taken by a thread "
               "that began waiting after them %.0f (thread_event_pulse_exact's case), PulseEvent %.0f, "
               "SignalObjectAndWait on an event %.0f\n",
               delta(40) / seconds, delta(41) / seconds, delta(42) / seconds, delta(43) / seconds,
               delta(44) / seconds, delta(45) / seconds, delta(46) / seconds, delta(47) / seconds,
               delta(48) / seconds, delta(49) / seconds, delta(50) / seconds, delta(51) / seconds,
               delta(52) / seconds, delta(53) / seconds, delta(54) / seconds, delta(55) / seconds,
               delta(56) / seconds, delta(60), delta(61), delta(62));
  if (frames > 0) {
    std::fprintf(f,
                 "     per frame: %.0f draws | scissor %.1f screens | %.1f submits | "
                 "%.1f resolves (%.2f screens) | transfers: %.1f calls, %.1f render "
                 "targets, %.1f draws | %.1f textures loaded | %.2f MB of shared "
                 "memory uploaded | pipelines created in the interval: %.0f\n",
                 delta(5) / frames, delta(6) / frames / 921600.0, delta(7) / frames,
                 delta(9) / frames, delta(10) / frames / 921600.0, delta(11) / frames,
                 delta(12) / frames, delta(13) / frames, delta(14) / frames,
                 delta(15) / frames / 1048576.0, delta(16));
    std::fprintf(f,
                 "     draws by surface width: 1600+ %.0f | 1280-1599 %.0f | "
                 "640-1279 %.0f | 256-639 %.0f | under 256 %.0f\n",
                 delta(28) / frames, delta(29) / frames, delta(30) / frames, delta(31) / frames,
                 delta(32) / frames);
  }

  for (unsigned i = 0; i < kCounterCount; ++i) {
    counters_last[i] = counters_now[i];
  }

  std::vector<Sample> samples(g_samples, g_samples + g_sample_count);
  g_sample_count = 0;
  std::sort(samples.begin(), samples.end(),
            [](const Sample& a, const Sample& b) { return a.slot < b.slot; });

  {
    const u32 nt = std::min<u32>(g_num_hitches.exchange(0), kMaxHitches);
    if (nt && !samples.empty()) {
      std::vector<WindowHitch> v(g_hitches, g_hitches + nt);
      std::sort(v.begin(), v.end(), [](const WindowHitch& a, const WindowHitch& b) { return a.start < b.start; });
      double ms_total = 0.0;
      for (const WindowHitch& w : v) {
        ms_total += double(w.end - w.start) * 1000.0 / double(tick_freq);
      }
      const auto inside = [&v](u64 t) {
        auto it = std::upper_bound(v.begin(), v.end(), t, [](u64 x, const WindowHitch& w) { return x < w.start; });
        return it != v.begin() && t <= (it - 1)->end;
      };
      std::fprintf(f, "\n== during the hitches: %u frames over 45 ms (%.0f ms in total) ==\n", nt, ms_total);
      for (size_t i : order) {
        std::vector<u64> pcs;
        std::vector<const Sample*> all;
        size_t inside_svc = 0;
        for (const Sample& m : samples) {
          if (m.slot != i || !inside(m.tick)) {
            continue;
          }
          all.push_back(&m);
          if (AfterSvc(m.pc)) {
            ++inside_svc;
          } else {
            pcs.push_back(m.pc);
          }
        }
        if (all.size() < 5) {
          continue;
        }
        const Slot& s = g_slots[i];
        std::fprintf(f, "-- thread \"%s\": %zu samples during the hitches, %.0f%% waiting in the kernel\n",
                     s.name[0] ? s.name : "?", all.size(), double(inside_svc) * 100.0 / double(all.size()));
        const auto h = Histogram(pcs);
        for (size_t k = 0; k < h.size() && k < 25; ++k) {
          std::fprintf(f, "   %5.1f%%  pc ", double(h[k].n) * 100.0 / double(all.size()));
          PrintAddr(f, h[k].addr);
          std::fputc('\n', f);
        }
        std::sort(all.begin(), all.end(), [](const Sample* a, const Sample* b) {
          return std::memcmp(a->frames, b->frames, sizeof(a->frames)) < 0;
        });
        std::vector<std::pair<const Sample*, u32>> stack_groups;
        for (const Sample* m : all) {
          if (stack_groups.empty() || std::memcmp(stack_groups.back().first->frames, m->frames, sizeof(m->frames)) != 0) {
            stack_groups.push_back({m, 1});
          } else {
            ++stack_groups.back().second;
          }
        }
        std::sort(stack_groups.begin(), stack_groups.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        for (size_t k = 0; k < stack_groups.size() && k < 10; ++k) {
          std::fprintf(f, "   %5.1f%%  stack", double(stack_groups[k].second) * 100.0 / double(all.size()));
          for (size_t j = 0; j < kFrames && stack_groups[k].first->frames[j]; ++j) {
            std::fputs(j == 0 ? " " : " <- ", f);
            PrintAddr(f, stack_groups[k].first->frames[j]);
          }
          std::fputc('\n', f);
        }
      }
    }
  }

  if (g_addr_census) AddressCensus(f, samples, order);

  for (size_t i : order) {
    const Slot& s = g_slots[i];
    const bool active = s.cpu >= 1.0;
    u64 tid = 0;
    svcGetThreadId(&tid, s.handle.load());
    s32 priority = -1;
    s32 preferred = -1;
    u64 mask = 0;
    svcGetThreadPriority(&priority, s.handle.load());
    svcGetThreadCoreMask(&preferred, &mask, s.handle.load());
    std::fprintf(f,
                 "\n-- thread %" PRIu64 " \"%s\": CPU %.1f%% | priority 0x%X, preferred core %d, "
                 "mask 0x%llX | stack %llu KB deepest sampled (all threads %llu KB) | per second: yields %.0f, "
                 "sleeps up to 1 ms %.0f (%.2f ms each), longer sleeps %.1f\n",
                 tid, s.name[0] ? s.name : "?", s.cpu, static_cast<unsigned>(priority),
                 static_cast<int>(preferred), static_cast<unsigned long long>(mask),
                 static_cast<unsigned long long>(s.stack_deepest.load(std::memory_order_relaxed) >> 10),
                 static_cast<unsigned long long>(g_stack_deepest_all.load(std::memory_order_relaxed) >> 10),
                 s.yields_s, s.sleeps_s, s.sleep_ms, s.long_s);

    auto lo = std::lower_bound(samples.begin(), samples.end(), i,
                               [](const Sample& a, size_t v) { return a.slot < v; });
    auto hi = std::upper_bound(samples.begin(), samples.end(), i,
                               [](size_t v, const Sample& a) { return v < a.slot; });
    const size_t n = size_t(hi - lo);
    if (n == 0) {
      std::fprintf(f, "   no samples\n");
      continue;
    }
    std::vector<u64> pcs, lrs;
    size_t in_svc = 0;
    for (auto it = lo; it != hi; ++it) {
      if (AfterSvc(it->pc)) {
        ++in_svc;
        continue;
      }
      pcs.push_back(it->pc);
      lrs.push_back(it->lr);
    }
    std::fprintf(f, "   %zu samples, %.0f%% waiting in the kernel\n", n,
                 double(in_svc) * 100.0 / double(n));
    const auto pc_hist = Histogram(pcs);
    const size_t busy = pcs.size();
    for (size_t k = 0; k < pc_hist.size() && k < (active ? 100000u : 3u); ++k) {
      std::fprintf(f, "   %5.1f%%  pc ", double(pc_hist[k].n) * 100.0 / double(busy));
      PrintAddr(f, pc_hist[k].addr);
      std::fprintf(f, " x%u\n", unsigned(pc_hist[k].n));
    }
    const auto lr_hist = Histogram(lrs);
    for (size_t k = 0; k < lr_hist.size() && k < (active ? 40u : 3u); ++k) {
      std::fprintf(f, "   %5.1f%%  lr ", double(lr_hist[k].n) * 100.0 / double(busy));
      PrintAddr(f, lr_hist[k].addr);
      std::fputc('\n', f);
    }
    if (active) {
      static const u64 kLeaf[3] = {reinterpret_cast<u64>(&std::memcpy), reinterpret_cast<u64>(&std::memmove),
                                   reinterpret_cast<u64>(&std::memset)};
      std::vector<u64> leaf_lrs;
      for (auto it = lo; it != hi; ++it) {
        for (const u64 start : kLeaf) {
          if (it->pc - start < 0x800) {
            leaf_lrs.push_back(it->lr);
            break;
          }
        }
      }
      const auto leaf_hist = Histogram(leaf_lrs);
      for (size_t k = 0; k < leaf_hist.size() && k < 30u; ++k) {
        std::fprintf(f, "   %5.1f%%  lrleaf ", double(leaf_hist[k].n) * 100.0 / double(busy));
        PrintAddr(f, leaf_hist[k].addr);
        std::fprintf(f, " x%u\n", unsigned(leaf_hist[k].n));
      }
    }

    std::vector<const Sample*> by_stack;
    for (auto it = lo; it != hi; ++it) {
      by_stack.push_back(&*it);
    }
    std::sort(by_stack.begin(), by_stack.end(), [](const Sample* a, const Sample* b) {
      return std::memcmp(a->frames, b->frames, sizeof(a->frames)) < 0;
    });
    struct StackCount {
      const Sample* s;
      u32 n;
    };
    std::vector<StackCount> stacks;
    for (const Sample* s : by_stack) {
      if (stacks.empty() ||
          std::memcmp(stacks.back().s->frames, s->frames, sizeof(s->frames)) != 0) {
        stacks.push_back({s, 1});
      } else {
        ++stacks.back().n;
      }
    }
    std::sort(stacks.begin(), stacks.end(),
              [](const StackCount& a, const StackCount& b) { return a.n > b.n; });
    for (size_t k = 0; k < stacks.size() && k < (active ? 30u : 3u); ++k) {
      std::fprintf(f, "   %5.1f%%  stack", double(stacks[k].n) * 100.0 / double(n));
      for (size_t j = 0; j < kFrames && stacks[k].s->frames[j]; ++j) {
        std::fputs(j == 0 ? " " : " <- ", f);
        PrintAddr(f, stacks[k].s->frames[j]);
      }
      std::fputc('\n', f);
    }
    if (active && in_svc) {
      struct Wait {
        u64 frames[5];
        u32 n;
      };
      std::vector<Wait> waits;
      for (auto it = lo; it != hi; ++it) {
        if (!AfterSvc(it->pc)) continue;
        Wait e{};
        for (size_t j = 0; j < 5 && j < kFrames; ++j) e.frames[j] = it->frames[j];
        auto same = std::find_if(waits.begin(), waits.end(), [&](const Wait& o) {
          return std::memcmp(o.frames, e.frames, sizeof(e.frames)) == 0;
        });
        if (same == waits.end()) {
          e.n = 1;
          waits.push_back(e);
        } else {
          ++same->n;
        }
      }
      std::sort(waits.begin(), waits.end(), [](const Wait& a, const Wait& b) { return a.n > b.n; });
      for (size_t k = 0; k < waits.size() && k < 12; ++k) {
        std::fprintf(f, "   %5.1f%%  wait", double(waits[k].n) * 100.0 / double(n));
        for (size_t j = 0; j < 5 && waits[k].frames[j]; ++j) {
          std::fputs(j == 0 ? " " : " <- ", f);
          PrintAddr(f, waits[k].frames[j]);
        }
        std::fputc('\n', f);
      }
    }
  }
  std::fputc('\n', f);
  std::fclose(f);
}

struct TicOverlay {
  u64 tic = 0;
  u64 presented = 0;
  double media[10] = {};
  size_t pos = 0;

  void Boot(u64 now) {
    tic = now;
    presented = CounterRead(0);
    const uint32_t res = g_resolution.load(std::memory_order_relaxed);
    rex::ui::switch_saltynx::Update(0.0, 0.0, res >> 16, res & 0xFFFF, presented);
  }

  void Step(u64 now, u64 freq, bool with_clocks) {
    if (now - tic < freq) {
      return;
    }
    const double seconds = double(now - tic) / double(freq);
    const u64 presented_now = CounterRead(0);
    const double fps = seconds > 0.0 ? double(presented_now - presented) / seconds : 0.0;
    media[pos] = fps;
    pos = (pos + 1) % 10;
    double sum = 0.0;
    size_t how_many = 0;
    for (double v : media) {
      if (v > 0.0) {
        sum += v;
        ++how_many;
      }
    }
    const uint32_t res = g_resolution.load(std::memory_order_relaxed);
    rex::ui::switch_saltynx::Update(fps, how_many ? sum / double(how_many) : fps, res >> 16, res & 0xFFFF,
                                        presented_now);
    if (with_clocks) {
      const bool docked_real = appletGetOperationMode() == AppletOperationMode_Console;
      const bool docked = rex::ui::switch_saltynx::BaseMode(docked_real);
      rex::ui::switch_sysclk::FollowMode(docked, docked_real);
    }
    RexSwitchApmWatch();
    presented = presented_now;
    tic = now;
  }
};

struct FpcrCost {
  double read_ns, write_same_ns, write_toggle_ns;
  double fpsr_read_ns = 0, fpsr_clear_ns = 0;
  double llsc_relaxed_ns = 0, llsc_acqrel_ns = 0;
};
FpcrCost MeasureFpcrCost(u64 tick_freq) {
  constexpr int kCount = 200000;
  u64 saved;
  asm volatile("mrs %0, fpcr" : "=r"(saved));
  const auto loop = [&](int kind) {
    u64 best = ~u64(0);
    for (int run = 0; run < 5; ++run) {
      u64 v = saved;
      const u64 t0 = armGetSystemTick();
      for (int i = 0; i < kCount; ++i) {
        if (kind == 1) {
          asm volatile("mrs %0, fpcr" : "=r"(v));
        } else if (kind == 2) {
          asm volatile("msr fpcr, %0" : : "r"(v));
        } else if (kind == 3) {
          v ^= u64(1) << 24;
          asm volatile("msr fpcr, %0" : : "r"(v));
        } else if (kind == 4) {
          asm volatile("mrs %0, fpsr" : "=r"(v));
        } else if (kind == 5) {
          asm volatile("msr fpsr, %0" : : "r"(u64(0)));
        } else if (kind == 6 || kind == 7) {
          static u32 word = 0;
          u32 t, fail;
          if (kind == 6)
            asm volatile("1: ldxr %w0, [%2]\n add %w0, %w0, #1\n stxr %w1, %w0, [%2]\n cbnz %w1, 1b"
                         : "=&r"(t), "=&r"(fail) : "r"(&word) : "memory");
          else
            asm volatile("1: ldaxr %w0, [%2]\n add %w0, %w0, #1\n stlxr %w1, %w0, [%2]\n cbnz %w1, 1b"
                         : "=&r"(t), "=&r"(fail) : "r"(&word) : "memory");
        } else {
          asm volatile("" : "+r"(v));
        }
      }
      const u64 t = armGetSystemTick() - t0;
      if (t < best) best = t;
      asm volatile("msr fpcr, %0" : : "r"(saved));
    }
    return double(best) * 1e9 / double(tick_freq) / double(kCount);
  };
  const double empty = loop(0);
  u64 fpsr_saved;
  asm volatile("mrs %0, fpsr" : "=r"(fpsr_saved));
  FpcrCost out{loop(1) - empty, loop(2) - empty, loop(3) - empty};
  out.fpsr_read_ns = loop(4) - empty;
  out.fpsr_clear_ns = loop(5) - empty;
  out.llsc_relaxed_ns = loop(6) - empty;
  out.llsc_acqrel_ns = loop(7) - empty;
  asm volatile("msr fpsr, %0" : : "r"(fpsr_saved));
  return out;
}

TicOverlay g_overlay;
std::atomic<bool> g_overlay_own{false};
Thread g_overlay_thread;
constexpr u64 kOverlayGapPasses = 5;

u64 OverlayKey(const char* name, u64 fallback) {
  const std::string value = rex::cvar::GetFlagByName(name);
  if (value.empty()) return fallback;
  if (value == "true") return 1;
  if (value == "false") return 0;
  return u64(std::strtoull(value.c_str(), nullptr, 10));
}

void SystemCoreGap(u64 gap_ns) {
  const u32 heavy = RexSwitchSystemCoreThread();
  const int core = RexSwitchSystemCore();
  if (!heavy || core < 0) return;
  const u32 others = RexSwitchProcessCoreMask() & ~(1u << core);
  s32 preferred = -1;
  u64 mask = 0;
  if (!others || R_FAILED(svcGetThreadCoreMask(&preferred, &mask, heavy)) || (mask & (1ull << core)) == 0) return;
  if (R_FAILED(__real_svcSetThreadCoreMask(heavy, -1, others))) return;
  __real_svcSleepThread(s64(gap_ns));
  s32 preferred_now = -1;
  u64 mask_now = 0;
  if (RexSwitchSystemCoreThread() == heavy && R_SUCCEEDED(svcGetThreadCoreMask(&preferred_now, &mask_now, heavy)) &&
      mask_now == others) {
    if (preferred == core && mask != (1ull << core)) (void)__real_svcSetThreadCoreMask(heavy, core, 1u << core);
    (void)__real_svcSetThreadCoreMask(heavy, preferred, u32(mask));
  }
}

void OverlayMain(void*) {
  const u64 tick_freq = armGetSystemTickFreq();
  const u64 gap_ns = std::min<u64>(OverlayKey("switch_overlay_core_gap_ms", 20), 100) * 1000000ULL;
  for (u64 pass = 1;; ++pass) {
    __real_svcSleepThread(kPassiveIntervalNs);
    g_overlay.Step(armGetSystemTick(), tick_freq, true);
    if (gap_ns && pass % kOverlayGapPasses == 0) SystemCoreGap(gap_ns);
  }
}

void ProfilerMain(void*) {
  const u64 tick_freq = armGetSystemTickFreq();

  const u64 start = armGetSystemTick();
  g_overlay.Boot(start);
  const u64 warmup = (kStartDelayNs / 1000000ULL) * tick_freq / 1000ULL;
  while (armGetSystemTick() - start < warmup) {
    __real_svcSleepThread(kPassiveIntervalNs);
    g_overlay.Step(armGetSystemTick(), tick_freq, false);
  }
  if (OverlayKey("switch_overlay_own_thread", 0) &&
      R_SUCCEEDED(__real_threadCreate(&g_overlay_thread, OverlayMain, nullptr, nullptr, 0x10000, 0x2A, -2))) {
    g_overlay_own.store(true, std::memory_order_release);
    if (R_FAILED(threadStart(&g_overlay_thread))) {
      g_overlay_own.store(false, std::memory_order_release);
      threadClose(&g_overlay_thread);
    }
  }
  const auto overlay_here = [] { return !g_overlay_own.load(std::memory_order_acquire); };

  {
    const std::string value = rex::cvar::GetFlagByName("switch_perf_count_calls");
    if (value == "false" || value == "0") g_count_calls.store(false, std::memory_order_relaxed);
  }
  bool sample_stacks = false;
  const std::string flag_path = FindStackProfileFlag();
  if (!flag_path.empty()) {
    sample_stacks = true;
  }
  {
    const std::string value = rex::cvar::GetFlagByName("switch_profile_stacks");
    if (value == "true" || value == "1") sample_stacks = true;
  }
  g_stacks_active.store(sample_stacks, std::memory_order_relaxed);
  {
    const std::string value = rex::cvar::GetFlagByName("switch_profile_exact_interval");
    g_report_exact_interval = !(value == "false" || value == "0");
  }
  {
    const std::string value = rex::cvar::GetFlagByName("switch_profile_addresses");
    g_addr_census = sample_stacks && (value == "true" || value == "1");
  }
  {
    const std::string value = rex::cvar::GetFlagByName("switch_read_fault_census");
    if (value == "true" || value == "1") g_rex_read_census = 1;
  }
  u64 sample_interval_ns = kSampleIntervalNs;
  {
    const std::string value = rex::cvar::GetFlagByName("switch_profile_stacks_ms");
    const long ms = value.empty() ? 0 : std::strtol(value.c_str(), nullptr, 10);
    if (ms >= 1 && ms <= 100) sample_interval_ns = u64(ms) * 1000000ULL;
  }
  const std::string sample_thread = rex::cvar::GetFlagByName("switch_profile_stacks_thread");

  u64 counters_last[kCounterCount]{};
  for (unsigned i = 0; i < kCounterCount; ++i) {
    counters_last[i] = CounterRead(i);
  }
  g_write_reports = rex::cvar::GetFlagByName("log_level") != "off" || sample_stacks;
  g_perf_add_on.store(g_write_reports, std::memory_order_relaxed);
  if (g_write_reports) {
    const std::string prev = std::string(RexSwitchLogDir()) + "rex_profile.prev.log";
    std::remove(prev.c_str());
    if (std::rename(ReportPath().c_str(), prev.c_str()) != 0) std::remove(ReportPath().c_str());
  }
  if (FILE* f = g_write_reports ? std::fopen(ReportPath().c_str(), "w") : nullptr) {
    std::fprintf(f, "%s\n", RexAppBuildStamp());
    std::fprintf(f, "image 0x%016" PRIx64 ", code up to 0x%016" PRIx64 "\n\n", g_base,
                 g_text_hi);
    std::fprintf(f, "Stack sampling: %s (%u ms)\n", sample_stacks ? "active" : "disabled",
                 unsigned(sample_interval_ns / 1000000ULL));
    const FpcrCost fpcr = MeasureFpcrCost(tick_freq);
    std::fprintf(f,
                 "FPCR on this CPU (per access, loop overhead taken off): read %.1f ns, write of the same value "
                 "%.1f ns, write that toggles the flush mode %.1f ns (one cycle is 0.98 ns at 1020 MHz); FPSR: read "
                 "%.1f ns, write of zero %.1f ns; an exclusive increment: relaxed (ldxr/stxr) %.1f ns, acquire/release "
                 "(ldaxr/stlxr) %.1f ns\n",
                 fpcr.read_ns, fpcr.write_same_ns, fpcr.write_toggle_ns, fpcr.fpsr_read_ns, fpcr.fpsr_clear_ns,
                 fpcr.llsc_relaxed_ns, fpcr.llsc_acqrel_ns);
    std::fclose(f);
  }

  u64 report_start = armGetSystemTick();
  Report(1, tick_freq, counters_last, "startup");
  report_start = armGetSystemTick();

  size_t rr = 0;
  size_t mode_index = 0;
  while (true) {
    __real_svcSleepThread(sample_stacks ? sample_interval_ns : kPassiveIntervalNs);

    for (size_t tries = 0; sample_stacks && tries < kMaxThreads; ++tries) {
      const size_t idx = rr;
      rr = (rr + 1) % kMaxThreads;
      Slot& s = g_slots[idx];
      const u32 h = s.handle.load();
      if (!h || !s.busy) {
        continue;
      }
      if (!sample_thread.empty() && std::strncmp(s.name, sample_thread.c_str(), sample_thread.size()) != 0) {
        continue;
      }
      if (R_FAILED(svcSetThreadActivity(h, ThreadActivity_Paused))) {
        break;
      }
      ThreadContext ctx;
      const Result rc = svcGetThreadContext3(&ctx, h);
      if (R_SUCCEEDED(rc)) {
        MemoryInfo dmi;
        u32 dpi = 0;
        if (R_SUCCEEDED(svcQueryMemory(&dmi, &dpi, ctx.sp)) && (dmi.perm & Perm_R)) {
          const u64 top = dmi.addr + dmi.size;
          const u64 depth = top > ctx.sp ? top - ctx.sp : 0;
          if (depth > s.stack_deepest.load(std::memory_order_relaxed)) {
            s.stack_deepest.store(depth, std::memory_order_relaxed);
            if (depth > g_stack_deepest_all.load(std::memory_order_relaxed))
              g_stack_deepest_all.store(depth, std::memory_order_relaxed);
          }
        }
      }
      if (R_SUCCEEDED(rc) && g_sample_count < kMaxSamples) {
        Sample& out = g_samples[g_sample_count++];
        out = {};
        out.pc = ctx.pc.x;
        out.lr = ctx.lr;
        out.slot = static_cast<u16>(idx);
        out.tick = armGetSystemTick();
        if (g_addr_census && InText(out.pc) && (out.pc & 3) == 0) {
          out.ea_kind = DecodeAccess(*reinterpret_cast<const u32*>(out.pc), out.pc, ctx, out.ea, out.ea_size);
          if (out.ea_kind)
            out.ea_class = AddrClass(out.ea, ctx.sp, reinterpret_cast<u64>(RexGmBase()), g_base);
        }
        MemoryInfo smi;
        u32 spi = 0;
        if (R_SUCCEEDED(svcQueryMemory(&smi, &spi, ctx.sp)) && (smi.perm & Perm_R)) {
          const u64 lo = smi.addr, hi = smi.addr + smi.size;
          u64 fp = ctx.fp;
          for (size_t k = 0; k < kFrames && fp >= lo && fp < hi && hi - fp >= 16 && (fp & 7) == 0; ++k) {
            out.frames[k] = reinterpret_cast<const u64*>(fp)[1];
            const u64 next = reinterpret_cast<const u64*>(fp)[0];
            if (next <= fp) {
              break;
            }
            fp = next;
          }
        }
      }
      svcSetThreadActivity(h, ThreadActivity_Runnable);
      break;
    }

    const u64 now = armGetSystemTick();
    if (overlay_here()) g_overlay.Step(now, tick_freq, true);
    if (now - report_start >= kReportSeconds * tick_freq) {
      s32 report_core = -2;
      u64 report_mask = 0;
      const int system_core = RexSwitchSystemCore();
      const bool moved = system_core >= 0 &&
                         R_SUCCEEDED(svcGetThreadCoreMask(&report_core, &report_mask, CUR_THREAD_HANDLE)) &&
                         R_SUCCEEDED(svcSetThreadCoreMask(CUR_THREAD_HANDLE, system_core, 1ull << system_core));
      svcSetThreadPriority(CUR_THREAD_HANDLE, 0x3B);
      Report(now - report_start, tick_freq, counters_last, kModes[mode_index].name);
      if (moved) svcSetThreadCoreMask(CUR_THREAD_HANDLE, report_core, report_mask);
      svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2A);
      if (g_ab_active.load(std::memory_order_relaxed)) {
        mode_index = (mode_index + 1) % kModeCount;
        g_skip_mask.store(kModes[mode_index].mask, std::memory_order_relaxed);
        if (mode_index == 0) {
          g_ab_active.store(false, std::memory_order_relaxed);
        }
      }
      report_start = armGetSystemTick();
    }
  }
}

__attribute__((constructor(102))) void StartProfiler() {
  g_base = reinterpret_cast<u64>(&_start);
  MemoryInfo mi;
  u32 page_info = 0;
  if (R_SUCCEEDED(svcQueryMemory(&mi, &page_info, g_base))) {
    g_text_lo = mi.addr;
    g_text_hi = mi.addr + mi.size;
  }
  Register(envGetMainThreadHandle());
  std::strncpy(g_slots[0].name, "main (UI)", sizeof(g_slots[0].name) - 1);
  if (R_SUCCEEDED(__real_threadCreate(&g_thread, ProfilerMain, nullptr, nullptr, 0x10000, 0x2A,
                                      -2))) {
    threadStart(&g_thread);
  }
}

}

extern "C" {

void RexSwitchAppThreadCreated(u32 handle) __attribute__((weak));
void RexSwitchAppThreadNamed(u32 handle, const char* name) __attribute__((weak));
void RexSwitchAppThreadClosed(u32 handle) __attribute__((weak));

Result __wrap_threadCreate(Thread* t, ThreadFunc entry, void* arg, void* stack_mem,
                           size_t stack_sz, int prio, int cpuid) {
  const Result rc = __real_threadCreate(t, entry, arg, stack_mem, stack_sz, prio, cpuid);
  if (R_SUCCEEDED(rc) && t) {
    Register(t->handle);
    if (RexSwitchAppThreadCreated) {
      RexSwitchAppThreadCreated(t->handle);
    }
  }
  return rc;
}

Result __wrap_threadClose(Thread* t) {
  if (t) {
    Unregister(t->handle);
    RexSwitchForgetSystemCoreThread(t->handle);
    if (RexSwitchAppThreadClosed) {
      RexSwitchAppThreadClosed(t->handle);
    }
  }
  return __real_threadClose(t);
}

Result __wrap_nvFenceWait(NvFence* f, s32 timeout_us) {
  const u64 from = armGetSystemTick();
  const Result rc = __real_nvFenceWait(f, timeout_us);
  Note(timeout_us == 0 ? kFenceQuery : kFenceWait, from);
  return rc;
}

extern "C" __attribute__((weak)) void RexSwitchGpuKickoffFailed(NvGpuChannel* channel, uint32_t rc);

Result __wrap_nvGpuChannelKickoff(NvGpuChannel* c) {
  const u64 from = armGetSystemTick();
  const Result rc = __real_nvGpuChannelKickoff(c);
  Note(kKickoff, from);
  if (R_FAILED(rc) && RexSwitchGpuKickoffFailed)
    RexSwitchGpuKickoffFailed(c, rc);
  return rc;
}

void (*RexSwitchNvRetryLogHook)(const char* line) = nullptr;

struct RexNvFailure {
  u32 seq, which;
  u32 rc_first, rc_last;
  u32 calls, ok, ms;
  u32 flags_kind;
  u64 size, addr;
};
static std::atomic<u32> g_rex_nv_fail_seq{0};
static RexNvFailure g_rex_nv_last_fail{};
static std::atomic<s64> g_rex_nv_retry_ms{-1};

static u32 RexNvRetryBudgetMs(void) {
  s64 v = g_rex_nv_retry_ms.load(std::memory_order_relaxed);
  if (v < 0) {
    const std::string s = rex::cvar::GetFlagByName("switch_nv_map_retry_ms");
    v = s.empty() ? 10000 : std::strtol(s.c_str(), nullptr, 10);
    if (v < 0) v = 0;
    g_rex_nv_retry_ms.store(v, std::memory_order_relaxed);
  }
  return static_cast<u32>(v);
}

static std::atomic<s64> g_rex_nv_inject{-1};
static std::atomic<u32> g_rex_nv_inject_calls{0};
static bool RexNvInjectFailure(void) {
  s64 k = g_rex_nv_inject.load(std::memory_order_relaxed);
  if (k < 0) {
    const std::string s = rex::cvar::GetFlagByName("blur_nv_fail_inject");
    k = s.empty() ? 0 : std::strtol(s.c_str(), nullptr, 10);
    if (k < 0) k = 0;
    g_rex_nv_inject.store(k, std::memory_order_relaxed);
  }
  return k > 0 && (g_rex_nv_inject_calls.fetch_add(1, std::memory_order_relaxed) + 1) % static_cast<u32>(k) == 0;
}

static void RexCountMemoryRegions(u32& regions, u32& with_attr) {
  regions = with_attr = 0;
  MemoryInfo mi;
  u32 page_info = 0;
  u64 addr = 0;
  while (regions < 200000) {
    if (R_FAILED(svcQueryMemory(&mi, &page_info, addr)) || mi.size == 0) break;
    ++regions;
    if (mi.type != MemType_Unmapped && mi.attr != 0) ++with_attr;
    const u64 next = mi.addr + mi.size;
    if (next <= addr) break;
    addr = next;
  }
}

}
template <typename Call>
static Result RexNvRetry(u32 which, Result rc, u64 size, u64 addr, u32 flags_kind, Call&& call) {
  const u64 t0 = armGetSystemTick();
  const u32 budget = RexNvRetryBudgetMs();
  const Result first = rc;
  u32 calls = 1;
  u64 wait_ms = 1;
  while (R_FAILED(rc)) {
    const u64 spent = armTicksToNs(armGetSystemTick() - t0) / 1000000ULL;
    if (spent >= budget) break;
    __real_svcSleepThread(static_cast<s64>(std::min<u64>(wait_ms, budget - spent)) * 1000000LL);
    wait_ms = std::min<u64>(wait_ms * 2, 250);
    rc = call();
    ++calls;
  }
  RexNvFailure f{};
  f.seq = g_rex_nv_fail_seq.fetch_add(1, std::memory_order_relaxed) + 1;
  f.which = which;
  f.rc_first = first;
  f.rc_last = rc;
  f.calls = calls;
  f.ok = R_SUCCEEDED(rc) ? 1 : 0;
  f.ms = static_cast<u32>(armTicksToNs(armGetSystemTick() - t0) / 1000000ULL);
  f.flags_kind = flags_kind;
  f.size = size;
  f.addr = addr;
  g_rex_nv_last_fail = f;
  if (RexSwitchNvRetryLogHook) {
    u64 total = 0, used = 0;
    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    u32 regions = 0, with_attr = 0;
    RexCountMemoryRegions(regions, with_attr);
    char line[384];
    snprintf(line, sizeof(line),
             "nv failure %u: %s of %" PRIu64 " KiB (%s 0x%" PRIx64 ", 0x%X) failed with 0x%X (%04u-%04u): %s after "
             "%u calls in %u ms (the last 0x%X); process %" PRIu64 " MB unused, %u memory regions (%u with an attribute)",
             f.seq, which == 1 ? "nvMapCreate" : "the GPU mapping", size >> 10, which == 1 ? "at" : "nvmap handle",
             addr, flags_kind, first, 2000 + R_MODULE(first), R_DESCRIPTION(first),
             f.ok ? "made" : "STILL FAILING", calls, f.ms, rc, total > used ? (total - used) >> 20 : 0, regions,
             with_attr);
    RexSwitchNvRetryLogHook(line);
  }
  return rc;
}
extern "C" {

Result __wrap_nvMapCreate(NvMap* m, void* cpu_addr, u32 size, u32 align, NvKind kind, bool is_cpu_cacheable) {
  const u64 from = armGetSystemTick();
  Result rc = RexNvInjectFailure() ? MAKERESULT(Module_LibnxNvidia, LibnxNvidiaError_Timeout)
                                   : __real_nvMapCreate(m, cpu_addr, size, align, kind, is_cpu_cacheable);
  if (R_FAILED(rc)) {
    rc = RexNvRetry(1, rc, size, reinterpret_cast<u64>(cpu_addr),
                    static_cast<u32>(kind) | (is_cpu_cacheable ? 0x80000000u : 0u),
                    [&] { return __real_nvMapCreate(m, cpu_addr, size, align, kind, is_cpu_cacheable); });
  }
  Note(is_cpu_cacheable ? kNvMapCached : kNvMapNoCache, from, size);
  return rc;
}

void __real_diagAbortWithResult(Result res) NX_NORETURN;
void RexSwitchCrashLog(const char* reason, const ThreadExceptionDump* ctx, u64 stack, u64 pc);

static __attribute__((noinline)) void RexAbortReport(Result res, u64 frame, u64 pc) {
  if (R_MODULE(res) == Module_Libnx && (R_DESCRIPTION(res) == 101 || R_DESCRIPTION(res) == 103)) return;
  const RexNvFailure f = g_rex_nv_last_fail;
  char reason[320];
  if (f.seq) {
    snprintf(reason, sizeof(reason),
             "diagAbortWithResult(0x%X = %04u-%04u); the last nv failure (%u): %s of %" PRIu64 " KiB, 0x%" PRIx64
             ", 0x%X: 0x%X first, 0x%X last, %u calls, %u ms, %s",
             res, 2000 + R_MODULE(res), R_DESCRIPTION(res), f.seq, f.which == 1 ? "nvMapCreate" : "the GPU mapping",
             f.size >> 10, f.addr, f.flags_kind, f.rc_first, f.rc_last, f.calls, f.ms, f.ok ? "made" : "not made");
  } else {
    snprintf(reason, sizeof(reason), "diagAbortWithResult(0x%X = %04u-%04u); no nv failure before it", res,
             2000 + R_MODULE(res), R_DESCRIPTION(res));
  }
  RexSwitchCrashLog(reason, NULL, frame, pc);
}

NX_NORETURN void __wrap_diagAbortWithResult(Result res) {
  struct Record {
    char magic[8];
    u32 res;
    RexNvFailure nv;
    u8 crumb[0x44];
  };
  volatile Record r;
  const char magic[8] = {'R', 'X', 'A', 'B', 'O', 'R', 'T', '1'};
  for (int i = 0; i < 8; ++i) r.magic[i] = magic[i];
  r.res = res;
  const RexNvFailure f = g_rex_nv_last_fail;
  const u8* fb = reinterpret_cast<const u8*>(&f);
  volatile u8* rb = reinterpret_cast<volatile u8*>(&r.nv);
  for (size_t i = 0; i < sizeof(f); ++i) rb[i] = fb[i];
  const volatile u8* tls = static_cast<const volatile u8*>(armGetTls()) + 0x138;
  for (size_t i = 0; i < sizeof(r.crumb); ++i) r.crumb[i] = tls[i];
  RexAbortReport(res, reinterpret_cast<u64>(__builtin_frame_address(0)),
                 reinterpret_cast<u64>(__builtin_return_address(0)));
  __asm__ volatile("" : : "r"(&r) : "memory");
  __real_diagAbortWithResult(res);
}

Result __wrap_nvAddressSpaceAllocFixed(NvAddressSpace* a, bool sparse, u64 size, iova_t iova) {
  const u64 from = armGetSystemTick();
  const Result rc = __real_nvAddressSpaceAllocFixed(a, sparse, size, iova);
  Note(kReserveAddress, from, size);
  return rc;
}

Result __wrap_nvioctlNvhostAsGpu_MapBufferEx(u32 fd, u32 flags, u32 kind, u32 nvmap_handle, u32 page_size,
                                             u64 buffer_offset, u64 mapping_size, u64 input_offset, u64* offset) {
  const u64 from = armGetSystemTick();
  Result rc = RexNvInjectFailure() ? MAKERESULT(Module_LibnxNvidia, LibnxNvidiaError_Timeout)
                                   : __real_nvioctlNvhostAsGpu_MapBufferEx(fd, flags, kind, nvmap_handle, page_size,
                                                                           buffer_offset, mapping_size, input_offset,
                                                                           offset);
  if (R_FAILED(rc)) {
    rc = RexNvRetry(2, rc, mapping_size, nvmap_handle, (flags & 0xFFFF) | (kind << 16), [&] {
      return __real_nvioctlNvhostAsGpu_MapBufferEx(fd, flags, kind, nvmap_handle, page_size, buffer_offset,
                                                   mapping_size, input_offset, offset);
    });
  }
  Note(kMappingGpu, from, mapping_size);
  return rc;
}

void __wrap_armDCacheClean(void* addr, size_t size) {
  const u64 from = armGetSystemTick();
  __real_armDCacheClean(addr, size);
  Note(kCacheClean, from, size);
}

std::atomic<unsigned> g_interval_swap{0};

struct AsyncPresent {
  Mutex mutex = 0;
  CondVar work = 0, done = 0;
  Thread thread{};
  std::atomic<int> state{0};
  bool queue_pending = false;
  NWindow* nw = nullptr;
  s32 queue_slot = -1;
  bool queue_has_fence = false;
  NvMultiFence queue_fence{};
  bool held = false;
  Result held_rc = 0;
  s32 held_slot = -1;
  NvMultiFence held_fence{};
};
static AsyncPresent g_async;

static void AsyncPresentMain(void*) {
  AsyncPresent& a = g_async;
  mutexLock(&a.mutex);
  for (;;) {
    while (!a.queue_pending) condvarWait(&a.work, &a.mutex);
    NWindow* const nw = a.nw;
    const s32 slot = a.queue_slot;
    const bool has_fence = a.queue_has_fence;
    const NvMultiFence fence = a.queue_fence;
    mutexUnlock(&a.mutex);
    const u64 from = armGetSystemTick();
    __real_nwindowQueueBuffer(nw, slot, has_fence ? &fence : nullptr);
    Note(kQueueBuffer, from);
    s32 next = -1;
    NvMultiFence next_fence{};
    const Result rc = __real_nwindowDequeueBuffer(nw, &next, &next_fence);
    mutexLock(&a.mutex);
    a.held = true;
    a.held_rc = rc;
    a.held_slot = next;
    a.held_fence = next_fence;
    a.queue_pending = false;
    condvarWakeAll(&a.done);
  }
}

static bool AsyncPresentOn() {
  AsyncPresent& a = g_async;
  int state = a.state.load(std::memory_order_acquire);
  if (state == 0) [[unlikely]] {
    const std::string value = rex::cvar::GetFlagByName("banjo_async_present");
    state = -1;
    if (value == "true" || value == "1") {
      if (R_SUCCEEDED(threadCreate(&a.thread, AsyncPresentMain, nullptr, nullptr, 0x10000, 0x2C, 2))) {
        svcSetThreadCoreMask(a.thread.handle, 2, 0x5);
        if (R_SUCCEEDED(threadStart(&a.thread))) state = 1;
      }
    }
    a.state.store(state, std::memory_order_release);
  }
  return state > 0;
}

static bool AsyncPresentQueue(NWindow* nw, s32 slot, const NvMultiFence* fence) {
  AsyncPresent& a = g_async;
  mutexLock(&a.mutex);
  while (a.queue_pending) condvarWait(&a.done, &a.mutex);
  if (a.held) {
    mutexUnlock(&a.mutex);
    return false;
  }
  a.nw = nw;
  a.queue_slot = slot;
  a.queue_has_fence = fence != nullptr;
  if (fence) a.queue_fence = *fence;
  a.queue_pending = true;
  condvarWakeOne(&a.work);
  mutexUnlock(&a.mutex);
  return true;
}

Result __wrap_nwindowDequeueBuffer(NWindow* nw, s32* out_slot, NvMultiFence* out_fence) {
  AsyncPresent& a = g_async;
  if (a.state.load(std::memory_order_acquire) <= 0) return __real_nwindowDequeueBuffer(nw, out_slot, out_fence);
  mutexLock(&a.mutex);
  while (a.queue_pending) condvarWait(&a.done, &a.mutex);
  if (a.held && a.nw == nw) {
    a.held = false;
    const Result rc = a.held_rc;
    if (R_SUCCEEDED(rc)) {
      if (out_slot) *out_slot = a.held_slot;
      if (out_fence) *out_fence = a.held_fence;
    }
    mutexUnlock(&a.mutex);
    return rc;
  }
  mutexUnlock(&a.mutex);
  return __real_nwindowDequeueBuffer(nw, out_slot, out_fence);
}

void RexSwitchPerfPresentQuiesce(NWindow* nw) {
  AsyncPresent& a = g_async;
  if (a.state.load(std::memory_order_acquire) <= 0) return;
  mutexLock(&a.mutex);
  while (a.queue_pending) condvarWait(&a.done, &a.mutex);
  if (a.held && a.nw == nw) {
    a.held = false;
    if (R_SUCCEEDED(a.held_rc)) nwindowCancelBuffer(nw, a.held_slot, &a.held_fence);
  }
  mutexUnlock(&a.mutex);
}

Result __wrap_nwindowQueueBuffer(NWindow* nw, s32 slot, const NvMultiFence* fence) {
  const u64 from = armGetSystemTick();
  const unsigned request = g_interval_swap.load(std::memory_order_relaxed);
  if (request != 0 && nw != nullptr && nw->swap_interval != request) {
    nwindowSetSwapInterval(nw, request);
  }
  if (AsyncPresentOn() && AsyncPresentQueue(nw, slot, fence))
    return 0;
  const Result rc = __real_nwindowQueueBuffer(nw, slot, fence);
  Note(kQueueBuffer, from);
  return rc;
}

Result __wrap_bqDequeueBuffer(Binder* b, bool async, u32 width, u32 height, s32 format, u32 usage, s32* buf,
                              NvMultiFence* fence) {
  const u64 from = armGetSystemTick();
  const Result rc = __real_bqDequeueBuffer(b, async, width, height, format, usage, buf, fence);
  Note(kDequeueBuffer, from);
  return rc;
}

Slot* CurrentSlot() {
  thread_local size_t index = SIZE_MAX;
  if (index == SIZE_MAX) [[unlikely]] {
    const u32 h = threadGetCurHandle();
    index = kMaxThreads;
    for (size_t i = 0; i < kMaxThreads; ++i) {
      if (g_slots[i].handle.load(std::memory_order_relaxed) == h) {
        index = i;
        break;
      }
    }
  }
  return index < kMaxThreads ? &g_slots[index] : nullptr;
}

void AddOwn(std::atomic<u64>& counter, u64 value) {
  counter.store(counter.load(std::memory_order_relaxed) + value, std::memory_order_relaxed);
}

void __wrap_svcSleepThread(s64 nano) {
  if (!g_count_calls.load(std::memory_order_relaxed)) {
    __real_svcSleepThread(nano);
    return;
  }
  const u64 from = armGetSystemTick();
  __real_svcSleepThread(nano);
  Note(nano == 0 ? kSleep0 : nano < 0 ? kSleepYield : nano <= 1000000 ? kSleepShort : kSleepLong, from);
  if (Slot* slot = CurrentSlot()) {
    if (nano <= 0) {
      AddOwn(slot->yields, 1);
    } else if (nano <= 1000000) {
      AddOwn(slot->sleeps, 1);
      AddOwn(slot->sleep_ticks, armGetSystemTick() - from);
    } else {
      AddOwn(slot->long_sleeps, 1);
    }
  }
}

bool RexSwitchPerfStacksActive(void) {
  return g_stacks_active.load(std::memory_order_relaxed);
}

void RexSwitchPerfHitch(u64 start, u64 end) {
  const u32 i = g_num_hitches.fetch_add(1);
  if (i < kMaxHitches) {
    g_hitches[i] = {start, end};
  }
}

void RexSwitchPerfExclusiveCore(int core) {
  if (core < 0) return;
  g_core_render.store(core >= 20, std::memory_order_relaxed);
  g_light_core.store((core % 20) >= 10, std::memory_order_relaxed);
  g_exclusive_core.store(core % 10, std::memory_order_relaxed);
}

void RexSwitchPerfResolution(unsigned w, unsigned h) {
  g_resolution.store(((w & 0xFFFF) << 16) | (h & 0xFFFF), std::memory_order_relaxed);
}

void RexSwitchPerfIntervalSwap(unsigned vblanks) {
  g_interval_swap.store(vblanks, std::memory_order_relaxed);
}

void RexSwitchPerfCount(unsigned id) {
  if (id < kCounterCount) {
    CounterOf(id).fetch_add(1, std::memory_order_relaxed);
  }
  if (id == 0) {
    const uint32_t res = g_resolution.load(std::memory_order_relaxed);
    rex::ui::switch_saltynx::Beat(res >> 16, res & 0xFFFF);
  }
}

void RexSwitchPerfAdd(unsigned id, u64 value) {
  if (id < kCounterCount && g_perf_add_on.load(std::memory_order_relaxed)) {
    CounterOf(id).fetch_add(value, std::memory_order_relaxed);
  }
}

bool RexSwitchPerfAddOn(void) {
  return g_perf_add_on.load(std::memory_order_relaxed);
}

void RexSwitchPerfMax(unsigned id, u64 value) {
  if (id >= kCounterCount) {
    return;
  }
  std::atomic<u64>& max = g_counter_shards[0].c[id];
  u64 actual = max.load(std::memory_order_relaxed);
  while (value > actual && !max.compare_exchange_weak(actual, value, std::memory_order_relaxed)) {
  }
}

bool RexSwitchPerfSkip(unsigned bit) {
  return (g_skip_mask.load(std::memory_order_relaxed) & bit) != 0;
}

void RexSwitchPerfSetThreadName(u32 handle, const char* name) {
  if (!handle || !name) {
    return;
  }
  RexSwitchApplyNamedPriority(handle, name);
  if (RexSwitchAppThreadNamed) {
    RexSwitchAppThreadNamed(handle, name);
  }
  for (auto& s : g_slots) {
    if (s.handle.load() == handle) {
      char tmp[sizeof(s.name)]{};
      std::strncpy(tmp, name, sizeof(tmp) - 1);
      std::memcpy(s.name, tmp, sizeof(tmp));
      return;
    }
  }
}

}
