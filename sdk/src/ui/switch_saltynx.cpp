#include "rex/ui/switch_saltynx.h"

#if REX_PLATFORM_SWITCH

#include <switch.h>

#include <atomic>
#include <cstring>

#include <cstdio>

#ifndef REX_REVERSENX_SAVED_MODE
#define REX_REVERSENX_SAVED_MODE 1
#endif

namespace rex::ui::switch_saltynx {
namespace {

constexpr uint32_t kMagicFps = 0x465053;
constexpr uint32_t kMagicReverseNx = 0x5452584E;
constexpr size_t kSharedSize = 0x1000;

struct ResolutionCalls {
  uint16_t width;
  uint16_t height;
  uint16_t calls;
} __attribute__((packed));

struct BlockFps {
  uint32_t magic;
  uint8_t fps;
  float fps_average;
  bool plugin_active;
  uint8_t fps_blocked;
  uint8_t fps_mode;
  uint8_t zero_sync;
  uint8_t applied_patch;
  uint8_t api;
  uint32_t ticks[10];
  uint8_t buffers;
  uint8_t buffers_set;
  uint8_t buffers_active;
  uint8_t buffers_active_set;
  uint8_t display_sync;
  ResolutionCalls render[8];
  ResolutionCalls viewport[8];
  bool force_refresh_original;
  bool no_force_60_in_base;
  bool force_suspension;
  uint8_t refresh_current;
  float read_per_second;
  uint8_t fps_blocked_base;
  uint64_t frame_number;
  int8_t buffers_expected;
} __attribute__((packed));

static_assert(sizeof(BlockFps) == 174, "the overlay expects 174 bytes");

struct BlockReverseNx {
  uint32_t magic;
  bool in_base;
  bool by_default;
  bool plugin_active;
  uint8_t resolutions;
  bool usage_ddr;
} __attribute__((packed));

static_assert(sizeof(BlockReverseNx) == 9, "ReverseNX-RT uses 9 bytes");

constexpr uint8_t kApiVulkan = 3;

void Warning(const char* text) { std::fprintf(stderr, "%s\n", text); }
void WarningNum(const char* text, long long number) {
  std::fprintf(stderr, "%s 0x%llX (%lld)\n", text, (unsigned long long)number, number);
}
void WarningTwo(const char* text, long long a, long long b) {
  std::fprintf(stderr, "%s %lld / %lld\n", text, a, b);
}

SharedMemory g_memory{};
bool g_mapped = false;
uint8_t* g_base = nullptr;
size_t g_bytes = 0;
std::atomic<BlockFps*> g_fps{nullptr};
uint64_t g_tick_previous = 0;
unsigned g_tick_pos = 0;
uint64_t g_frames = 0;
std::atomic<BlockReverseNx*> g_reverse{nullptr};
std::atomic<bool> g_reverse_in_base{false};
std::atomic<bool> g_reverse_active{false};
std::atomic<int> g_enabled{1};
int g_attempts = 0;

uint8_t g_last_fps = 0;
float g_last_average = 0.0f;
uint16_t g_last_width = 0;
uint16_t g_last_height = 0;
uint64_t g_last_frames = 0;

uint64_t g_tick_first_attempt = 0;
bool g_warned_published = false;
bool g_warned_connection = false;
bool g_warned_block = false;
bool g_warned_no_site = false;
bool g_warned_reverse = false;
bool g_warned_no_memory = false;

Result ReserveMemory(Service* s, uint64_t size, uint64_t* displacement) {
  return serviceDispatchInOut(s, 6, size, *displacement, .in_send_pid = true);
}

Result RequestHandler(Service* s, Handle* output) {
  return serviceDispatch(s, 7, .in_send_pid = true,
                         .out_handle_attrs = {SfOutHandleAttr_HipcCopy}, .out_handles = output);
}

Result Finish(Service* s) {
  const uint64_t zero = 0;
  return serviceDispatchIn(s, 0, zero, .in_send_pid = true);
}

void* SearchMarkIn(uint8_t* base, size_t bytes, uint32_t mark) {
  if (!base) {
    return nullptr;
  }
  for (size_t offset = 0; offset + sizeof(uint32_t) <= bytes; offset += 4) {
    uint32_t read = 0;
    std::memcpy(&read, base + offset, sizeof(read));
    if (read == mark) {
      return base + offset;
    }
  }
  return nullptr;
}

void* SearchMark(uint32_t mark) { return SearchMarkIn(g_base, g_bytes, mark); }

const BlockFps* g_cleaned_fps = nullptr;
const BlockReverseNx* g_cleaned_reverse = nullptr;

void ClearFrom(uint64_t offset) {
  if (!g_base || offset >= g_bytes) {
    return;
  }
  std::memset(g_base + offset, 0, g_bytes - size_t(offset));
  WarningNum("[saltynx] shared memory zeroed from SaltySD's offset", (long long)offset);
}

BlockFps* AdoptFps(BlockFps* block) {
  if (block && block != g_cleaned_fps) {
    std::memset(block, 0, sizeof(*block));
    block->magic = kMagicFps;
    g_cleaned_fps = block;
  }
  return block;
}

constexpr int kSavedUnread = -2;
std::atomic<int> g_saved_mode{kSavedUnread};

int SavedMode() {
  int mode = g_saved_mode.load(std::memory_order_acquire);
  if (mode != kSavedUnread) {
    return mode;
  }
  mode = -1;
  u64 title = 0;
  if (REX_REVERSENX_SAVED_MODE && R_SUCCEEDED(svcGetInfo(&title, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0))) {
    char path[64];
    std::snprintf(path, sizeof(path), "sdmc:/SaltySD/plugins/ReverseNX-RT/%016llX.dat", (unsigned long long)title);
    if (FILE* file = std::fopen(path, "rb")) {
      uint8_t data[8] = {};
      const size_t read = std::fread(data, 1, sizeof(data), file);
      std::fclose(file);
      if (read >= 6 && std::memcmp(data, "NXRT", 4) == 0 && data[4] >= 1 && data[5] <= 1) {
        mode = data[5] ? 1 : 0;
        std::fprintf(stderr, "[saltynx] Reverse-NX saved mode: %s (%s)\n", mode ? "docked" : "handheld", path);
      }
    }
  }
  g_saved_mode.store(mode, std::memory_order_release);
  return mode;
}

BlockReverseNx* AdoptReverse(BlockReverseNx* reverse) {
  if (reverse && reverse != g_cleaned_reverse) {
    std::memset(reverse, 0, sizeof(*reverse));
    reverse->magic = kMagicReverseNx;
    const int saved = SavedMode();
    reverse->by_default = saved < 0;
    reverse->in_base = saved > 0;
    g_cleaned_reverse = reverse;
  }
  return reverse;
}

bool ValidBlock(const BlockFps* block) { return block != nullptr && block->magic == kMagicFps; }

void FillEmptyTicks(BlockFps* block, uint32_t value) {
  for (unsigned i = 0; i < 10; ++i) {
    if (block->ticks[i] == 0) {
      block->ticks[i] = value;
    }
  }
}

void SeedBlock(BlockFps* block) {
  block->plugin_active = true;
  block->api = kApiVulkan;
  block->fps = g_last_fps;
  block->fps_average = g_last_average;
  block->frame_number = g_last_frames;
  if (g_last_width && g_last_height) {
    const uint16_t how_many = g_last_fps ? uint16_t(g_last_fps) : uint16_t(1);
    const ResolutionCalls r = {g_last_width, g_last_height, how_many};
    block->render[0] = r;
    block->viewport[0] = r;
  }
  FillEmptyTicks(block, uint32_t(armGetSystemTickFreq() / (g_last_fps ? g_last_fps : 1)));
}

void WarnPublished(const BlockFps* block) {
  if (g_warned_published) {
    return;
  }
  g_warned_published = true;
  const uint64_t freq = armGetSystemTickFreq();
  const double seconds =
      freq ? double(armGetSystemTick() - g_tick_first_attempt) / double(freq) : 0.0;
  const unsigned displacement =
      g_base ? unsigned(reinterpret_cast<const uint8_t*>(block) - static_cast<const uint8_t*>(g_base)) : 0u;
  std::fprintf(stderr,
               "[saltynx] PUBLISHED %.2f s after startup: FPS=%u and RES=%ux%u at offset 0x%X\n",
               seconds, unsigned(g_last_fps), unsigned(g_last_width), unsigned(g_last_height),
               displacement);
}

bool Hook() {
  auto* block = AdoptFps(static_cast<BlockFps*>(SearchMark(kMagicFps)));
  if (block) {
    g_fps.store(block, std::memory_order_release);
    SeedBlock(block);
    WarnPublished(block);
  }
  if (!g_reverse.load(std::memory_order_acquire)) {
    if (auto* reverse = AdoptReverse(static_cast<BlockReverseNx*>(SearchMark(kMagicReverseNx)))) {
      g_reverse.store(reverse, std::memory_order_release);
    }
  }
  return block != nullptr;
}

bool SearchSharedOwnMemory() {
  uint64_t address = 0;
  for (int regions = 0; regions < 4096; ++regions) {
    MemoryInfo info{};
    u32 pages = 0;
    if (R_FAILED(svcQueryMemory(&info, &pages, address))) {
      return false;
    }
    if (info.size == 0) {
      return false;
    }
    if (info.type == MemType_SharedMem && (info.perm & Perm_Rw) == Perm_Rw && info.size >= kSharedSize) {
      auto* base = reinterpret_cast<uint8_t*>(uintptr_t(info.addr));
      const size_t bytes = size_t(info.size) < 0x10000 ? size_t(info.size) : 0x10000;
      if (SearchMarkIn(base, bytes, kMagicFps) || SearchMarkIn(base, bytes, kMagicReverseNx)) {
        g_base = base;
        g_bytes = bytes;
        return true;
      }
    }
    const uint64_t next = info.addr + info.size;
    if (next <= address) {
      return false;
    }
    address = next;
  }
  return false;
}

void Diagnostic(Result rc_saltysd) {
  if (rc_saltysd == 0) {
    Warning("[saltynx] not even attempted: the process has no room for another port session");
  } else {
    WarningNum("[saltynx] cannot connect to the SaltyNX ports. Last error", rc_saltysd);
  }

  u64 title = 0;
  if (R_SUCCEEDED(svcGetInfo(&title, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0))) {
    std::fprintf(stderr, "[saltynx] our TID: %016llX (SaltyNX accepts <= 01FFFFFFFFFFFFFF and without 0x1F00)\n",
                 (unsigned long long)title);
  }

  static const char* const kTwoPorts[2] = {"InjectServ", "SaltySD"};
  for (const char* p : kTwoPorts) {
    Handle h = INVALID_HANDLE;
    const Result rc = svcConnectToNamedPort(&h, p);
    if (R_SUCCEEDED(rc)) {
      svcCloseHandle(h);
      Warning(p[0] == 'I' ? "[saltynx] InjectServ port: connects OK" : "[saltynx] SaltySD port: connects OK");
    } else {
      WarningNum(p[0] == 'I' ? "[saltynx] InjectServ port: error" : "[saltynx] SaltySD port: error", rc);
    }
  }

  Handle control = INVALID_HANDLE;
  const Result rc_sm = svcConnectToNamedPort(&control, "sm:");
  if (R_SUCCEEDED(rc_sm)) {
    svcCloseHandle(control);
    Warning("[saltynx] control: 'sm:' DOES give a new session, so the limit is on the SaltyNX port");
  } else {
    WarningNum("[saltynx] control: 'sm:' does not give a session either, so the limit is OURS. Error", rc_sm);
  }

  u64 raw = 0;
  Result rc_lim = svcGetInfo(&raw, InfoType_ResourceLimit, INVALID_HANDLE, 0);
  if (R_FAILED(rc_lim)) {
    rc_lim = svcGetInfo(&raw, InfoType_ResourceLimit, CUR_PROCESS_HANDLE, 0);
  }
  if (R_FAILED(rc_lim)) {
    WarningNum("[saltynx] cannot read the process limits. Error", rc_lim);
    return;
  }
  const Handle limit = static_cast<Handle>(raw);
  struct Resource {
    const char* name;
    LimitableResource which;
  };
  const Resource kResources[] = {
      {"[saltynx] sessions used / cap:", LimitableResource_Sessions},
      {"[saltynx] events used / cap:", LimitableResource_Events},
      {"[saltynx] threads used / cap:", LimitableResource_Threads},
      {"[saltynx] transfer memories used / cap:", LimitableResource_TransferMemories},
  };
  for (const Resource& r : kResources) {
    s64 now = 0;
    s64 cap = 0;
    if (R_SUCCEEDED(svcGetResourceLimitCurrentValue(&now, limit, r.which)) &&
        R_SUCCEEDED(svcGetResourceLimitLimitValue(&cap, limit, r.which))) {
      WarningTwo(r.name, (long long)now, (long long)cap);
    }
  }
  svcCloseHandle(limit);
}

Handle OpenLimitOfResources() {
  u64 raw = 0;
  if (R_SUCCEEDED(svcGetInfo(&raw, InfoType_ResourceLimit, INVALID_HANDLE, 0))) {
    return static_cast<Handle>(raw);
  }
  if (R_SUCCEEDED(svcGetInfo(&raw, InfoType_ResourceLimit, CUR_PROCESS_HANDLE, 0))) {
    return static_cast<Handle>(raw);
  }
  return INVALID_HANDLE;
}

bool HasSiteForASession(Handle limit) {
  s64 now = 0;
  s64 cap = 0;
  if (R_FAILED(svcGetResourceLimitCurrentValue(&now, limit, LimitableResource_Sessions)) ||
      R_FAILED(svcGetResourceLimitLimitValue(&cap, limit, LimitableResource_Sessions))) {
    return true;
  }
  return now < cap;
}

bool MakeSite(bool* sm_closed, bool allow_drop_sm) {
  *sm_closed = false;
  const Handle limit = OpenLimitOfResources();
  if (limit == INVALID_HANDLE) {
    return true;
  }
  bool site = HasSiteForASession(limit);

  if (!site) {
    if (envIsSyscallHinted(0x7E)) {
      s64 cap = 0;
      svcGetResourceLimitLimitValue(&cap, limit, LimitableResource_Sessions);
      const Result rc = svcSetResourceLimitLimitValue(limit, LimitableResource_Sessions,
                                                      static_cast<u64>(cap + 4));
      if (R_SUCCEEDED(rc)) {
        site = HasSiteForASession(limit);
        WarningTwo("[saltynx] raised the process session cap:", (long long)cap, (long long)(cap + 4));
      } else {
        WarningNum("[saltynx] raising the session cap is not allowed. Error", rc);
      }
    } else {
      Warning("[saltynx] the loader does not allow svcSetResourceLimitLimitValue (SVC 0x7E)");
    }
  }

  if (!site && allow_drop_sm) {
    smExit();
    if (HasSiteForASession(limit)) {
      *sm_closed = true;
      site = true;
      Warning("[saltynx] released 'sm:' for a moment to make room");
    } else {
      smInitialize();
      Warning("[saltynx] even releasing 'sm:' there is no room for a session");
    }
  }

  svcCloseHandle(limit);
  return site;
}

struct ReturnSm {
  bool active = false;
  ~ReturnSm() {
    if (active) {
      smInitialize();
    }
  }
};

}

void Start() {
  if (!g_enabled.load(std::memory_order_relaxed)) {
    return;
  }
  if (g_tick_first_attempt == 0) {
    g_tick_first_attempt = armGetSystemTick();
  }

  BlockFps* previous_block = g_fps.load(std::memory_order_acquire);
  if (!ValidBlock(previous_block)) {
    g_fps.store(nullptr, std::memory_order_release);
  } else if (g_reverse.load(std::memory_order_acquire) != nullptr) {
    return;
  }

  if (g_mapped && Hook()) {
    return;
  }

  ReturnSm return_value;
  const bool drop_sm = g_attempts >= 3 && (g_attempts < 15 || (g_attempts % 60) == 0);
  const bool with_site = MakeSite(&return_value.active, drop_sm);
  const int laps = return_value.active ? 1 : (g_attempts == 0 ? 20 : 2);
  bool ready = false;

  static const char* const kPorts[2] = {"SaltySD", "InjectServ"};

  uint64_t displacement = 0;
  bool reserved = false;
  uint64_t nx_displacement = 0;
  bool reserved_nx = false;
  Result rc_port = 0;
  Result rc_handler = 0;
  const char* name = nullptr;

  for (int i = 0; i < laps && !ready && with_site; ++i) {
    for (const char* candidate : kPorts) {
      Handle port = INVALID_HANDLE;
      rc_port = svcConnectToNamedPort(&port, candidate);
      if (R_FAILED(rc_port)) {
        continue;
      }
      Service service{};
      service.session = port;

      bool have_page = g_mapped;
      if (!have_page) {
        Handle memory = INVALID_HANDLE;
        rc_handler = RequestHandler(&service, &memory);
        if (R_SUCCEEDED(rc_handler)) {
          shmemLoadRemote(&g_memory, memory, kSharedSize, Perm_Rw);
          if (R_SUCCEEDED(shmemMap(&g_memory))) {
            g_base = static_cast<uint8_t*>(shmemGetAddr(&g_memory));
            g_bytes = kSharedSize;
            g_mapped = true;
            have_page = true;
          }
        }
      }
      if (have_page) {
        ready = true;
        name = candidate;
        if (!SearchMark(kMagicFps)) {
          reserved = R_SUCCEEDED(ReserveMemory(&service, sizeof(BlockFps), &displacement)) &&
                     displacement + sizeof(BlockFps) <= g_bytes;
        }
        if (!SearchMark(kMagicReverseNx)) {
          reserved_nx = R_SUCCEEDED(ReserveMemory(&service, sizeof(BlockReverseNx), &nx_displacement)) &&
                        nx_displacement + sizeof(BlockReverseNx) <= g_bytes;
        }
      }

      Finish(&service);
      svcCloseHandle(port);
      if (ready) {
        break;
      }
    }
    if (!ready) {
      svcSleepThread(10 * 1000 * 1000);
    }
  }

  if (return_value.active) {
    smInitialize();
    return_value.active = false;
  }

  if (reserved || reserved_nx) {
    ClearFrom(reserved && reserved_nx ? (displacement < nx_displacement ? displacement : nx_displacement)
                                      : (reserved ? displacement : nx_displacement));
  }

  if (name && !g_warned_connection) {
    g_warned_connection = true;
    Warning(name[0] == 'S' ? "[saltynx] connected through SaltySD" : "[saltynx] connected through InjectServ");
  }
  if (!g_mapped) {
    if (R_FAILED(rc_handler) && !g_warned_no_memory) {
      g_warned_no_memory = true;
      WarningNum("[saltynx] some port connects but does not give the shared memory; error", rc_handler);
    }
    if (!SearchSharedOwnMemory()) {
      ++g_attempts;
      if (g_attempts == 5 || g_attempts == 30) {
        Diagnostic(rc_port);
      } else if (g_attempts % 600 == 0) {
        WarningNum("[saltynx] still retrying without success. Error", rc_port);
      }
      return;
    }
    g_mapped = true;
    Warning("[saltynx] no session on the ports, but their shared memory was already mapped here");
  }

  auto* existing = AdoptFps(static_cast<BlockFps*>(SearchMark(kMagicFps)));
  if (existing) {
    g_fps.store(existing, std::memory_order_release);
    if (!g_warned_block) {
      g_warned_block = true;
      Warning("[saltynx] FPS block already present: writing over it");
    }
  } else if (reserved) {
    auto* block = AdoptFps(reinterpret_cast<BlockFps*>(g_base + displacement));
    g_fps.store(block, std::memory_order_release);
    WarningNum("[saltynx] FPS block created at offset", (long long)displacement);
  } else if (!g_warned_no_site) {
    g_warned_no_site = true;
    Warning("[saltynx] no room for the FPS block; retrying once per second");
  }
  if (BlockFps* block = g_fps.load(std::memory_order_acquire)) {
    SeedBlock(block);
    WarnPublished(block);
    g_attempts = 0;
  } else {
    ++g_attempts;
  }

  auto* reverse = AdoptReverse(static_cast<BlockReverseNx*>(SearchMark(kMagicReverseNx)));
  if (!reverse && reserved_nx) {
    reverse = AdoptReverse(reinterpret_cast<BlockReverseNx*>(g_base + nx_displacement));
    WarningNum("[saltynx] Reverse-NX block created at offset", (long long)nx_displacement);
  } else if (!g_warned_reverse) {
    g_warned_reverse = true;
    Warning(reverse ? "[saltynx] Reverse-NX block already present" : "[saltynx] no room for the Reverse-NX block");
  }
  if (reverse) {
    g_reverse.store(reverse, std::memory_order_release);
  }
}

void Update(double fps_second, double fps_average, uint32_t width, uint32_t height, uint64_t frames) {
  const double cap = fps_second < 0.0 ? 0.0 : (fps_second > 255.0 ? 255.0 : fps_second);
  g_last_fps = uint8_t(cap + 0.5);
  g_last_average = float(fps_average);
  if (width && height) {
    g_last_width = uint16_t(width);
    g_last_height = uint16_t(height);
  }
  g_last_frames = frames;

  BlockFps* block = g_fps.load(std::memory_order_acquire);
  if (!g_enabled.load(std::memory_order_relaxed)) {
    if (block) {
      block->plugin_active = false;
      g_fps.store(nullptr, std::memory_order_release);
    }
    return;
  }
  if (!ValidBlock(block)) {
    Start();
    block = g_fps.load(std::memory_order_acquire);
  }
  if (block) {
    SeedBlock(block);
  }
  if (BlockReverseNx* reverse = g_reverse.load(std::memory_order_acquire)) {
    g_reverse_active.store(!reverse->by_default, std::memory_order_relaxed);
    g_reverse_in_base.store(reverse->in_base, std::memory_order_relaxed);
  }
}

void Beat(uint32_t width, uint32_t height) {
  BlockFps* block = g_fps.load(std::memory_order_acquire);
  if (!ValidBlock(block)) {
    if (block) {
      g_fps.store(nullptr, std::memory_order_release);
    }
    return;
  }
  block->plugin_active = true;
  block->api = kApiVulkan;

  static const BlockFps* last_seen = nullptr;
  if (last_seen != block) {
    last_seen = block;
    g_tick_previous = 0;
  }

  const uint64_t now = armGetSystemTick();
  if (g_tick_previous != 0) {
    const uint64_t jump = now - g_tick_previous;
    const uint32_t ticks = uint32_t(jump > 0xFFFFFFFFull ? 0xFFFFFFFFull : (jump ? jump : 1));
    block->ticks[g_tick_pos] = ticks;
    FillEmptyTicks(block, ticks);
    g_tick_pos = (g_tick_pos + 1) % 10;
    ++g_frames;
    block->frame_number = g_frames;
  }
  g_tick_previous = now;

  if (width && height) {
    const uint16_t how_many = block->fps ? block->fps : uint16_t(1);
    const ResolutionCalls r = {uint16_t(width), uint16_t(height), how_many};
    block->render[0] = r;
    block->viewport[0] = r;
  }
}

void Enable(bool enabled) { g_enabled.store(enabled ? 1 : 0, std::memory_order_relaxed); }

bool BaseMode(bool real) {
  BlockReverseNx* reverse = g_reverse.load(std::memory_order_acquire);
  if (!reverse) {
    const int saved = SavedMode();
    return saved < 0 ? real : saved > 0;
  }
  reverse->plugin_active = true;
  if (reverse->by_default) {
    reverse->in_base = real;
    return real;
  }
  return reverse->in_base;
}

ReverseStateNx ReverseState() {
  const BlockReverseNx* reverse = g_reverse.load(std::memory_order_acquire);
  if (!reverse) {
    return {false, false, false, false};
  }
  return {true, reverse->in_base, reverse->by_default, reverse->plugin_active};
}

}

extern "C" void RexSwitchSaltyNxEnable(int enabled) {
  rex::ui::switch_saltynx::Enable(enabled != 0);
}

#endif
