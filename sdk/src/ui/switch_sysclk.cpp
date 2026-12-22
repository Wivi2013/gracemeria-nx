#include "rex/ui/switch_sysclk.h"

#if REX_PLATFORM_SWITCH

#include <switch.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>

namespace rex::ui::switch_sysclk {
namespace {

constexpr unsigned kModules = 3;
constexpr unsigned kProfiles = 5;
constexpr unsigned kDockedProfile = 4;
constexpr unsigned kHandheldProfile = 0;
constexpr unsigned kChargingProfile = 1;
constexpr unsigned kUsbProfile = 2;
constexpr unsigned kOfficialProfile = 3;

constexpr uint32_t kHandheldOfSeriesHz[kModules] = {0u, 307200000u, 0u};
constexpr uint64_t kGlobalProfile = 0xA111111111111111ull;

constexpr uint32_t kOrderProfiles = 5;
constexpr uint32_t kOrderOverride = 8;

struct ProfilesList {
  uint32_t mhz[kProfiles][kModules];
};

struct ArgsOverride {
  uint32_t shader_module;
  uint32_t hz;
};

void Warning(const char* text) { std::fprintf(stderr, "%s\n", text); }
void WarningNum(const char* text, long long number) {
  std::fprintf(stderr, "%s 0x%llX (%lld)\n", text, (unsigned long long)number, number);
}

Service g_service{};
bool g_open = false;
int g_attempts = 0;
bool g_applied = false;
bool g_applied_docked = false;
bool g_set[kModules] = {false, false, false};
std::atomic<int> g_enabled{0};
Mutex g_lock;
bool g_cpu_initial = false;
uint32_t g_cpu_previous_hz = 0;
bool g_gpu_initial = false;
bool g_exit_locked = false;
bool g_finishing = false;
struct Lock {
  Lock() { mutexLock(&g_lock); }
  ~Lock() { mutexUnlock(&g_lock); }
};

Result RequestProfiles(uint64_t tid, ProfilesList* output) {
  return serviceDispatchIn(&g_service, kOrderProfiles, tid,
                           .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_Out},
                           .buffers = {{output, sizeof(*output)}});
}

Result RequestVersionApi(uint32_t* output) {
  return serviceDispatchOut(&g_service, 0, *output);
}

Result RequestVersionText(char* output, size_t bytes) {
  return serviceDispatch(&g_service, 1,
                         .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_Out},
                         .buffers = {{output, bytes}});
}

template <unsigned N>
Result RequestContextFor(unsigned char* output) {
  struct Block {
    unsigned char b[N];
  };
  Block tmp{};
  const Result rc = serviceDispatchOut(&g_service, 2, tmp);
  if (R_SUCCEEDED(rc)) {
    std::memcpy(output, tmp.b, N);
  }
  return rc;
}

void Dump(const unsigned char* buf, unsigned size) {
  char line[340];
  int n = std::snprintf(line, sizeof(line), "[clocks] context (%u bytes):", size);
  for (unsigned i = 0; i < size && n > 0 && unsigned(n) + 4 < sizeof(line); ++i) {
    n += std::snprintf(line + n, sizeof(line) - unsigned(n), " %02X", buf[i]);
  }
  Warning(line);
}

void DumpContext() {
  unsigned char buf[80];
  std::memset(buf, 0, sizeof(buf));
  if (R_SUCCEEDED(RequestContextFor<28>(buf))) { Dump(buf, 28); return; }
  if (R_SUCCEEDED(RequestContextFor<32>(buf))) { Dump(buf, 32); return; }
  if (R_SUCCEEDED(RequestContextFor<36>(buf))) { Dump(buf, 36); return; }
  if (R_SUCCEEDED(RequestContextFor<40>(buf))) { Dump(buf, 40); return; }
  if (R_SUCCEEDED(RequestContextFor<44>(buf))) { Dump(buf, 44); return; }
  if (R_SUCCEEDED(RequestContextFor<48>(buf))) { Dump(buf, 48); return; }
  if (R_SUCCEEDED(RequestContextFor<52>(buf))) { Dump(buf, 52); return; }
  if (R_SUCCEEDED(RequestContextFor<56>(buf))) { Dump(buf, 56); return; }
  if (R_SUCCEEDED(RequestContextFor<64>(buf))) { Dump(buf, 64); return; }
  if (R_SUCCEEDED(RequestContextFor<72>(buf))) { Dump(buf, 72); return; }
  Warning("[clocks] GetCurrentContext is not accepted with any of the sizes tried");
}

Result PutOverride(uint32_t shader_module, uint32_t hz) {
  const ArgsOverride args{shader_module, hz};
  return serviceDispatchIn(&g_service, kOrderOverride, args);
}

Result AccessCpuClkrst(uint32_t hz, uint32_t* previous = nullptr) {
  Result rc = clkrstInitialize();
  if (R_FAILED(rc)) {
    return rc;
  }
  ClkrstSession session{};
  rc = clkrstOpenSession(&session, PcvModuleId_CpuBus, 3);
  if (R_SUCCEEDED(rc)) {
    if (previous) {
      rc = clkrstGetClockRate(&session, previous);
      if (R_SUCCEEDED(rc) && *previous == 0) {
        rc = MAKERESULT(Module_Libnx, LibnxError_BadInput);
      }
    }
    if (R_SUCCEEDED(rc) && hz != 0) {
      rc = clkrstSetClockRate(&session, hz);
    }
    clkrstCloseSession(&session);
  }
  clkrstExit();
  return rc;
}

uint32_t ReadGpuClkrst() {
  uint32_t hz = 0;
  if (R_SUCCEEDED(clkrstInitialize())) {
    ClkrstSession session{};
    if (R_SUCCEEDED(clkrstOpenSession(&session, PcvModuleId_GPU, 3))) {
      if (R_FAILED(clkrstGetClockRate(&session, &hz))) hz = 0;
      clkrstCloseSession(&session);
    }
    clkrstExit();
  }
  return hz;
}

bool LockExitOnce(const char* what) {
  if (g_exit_locked) {
    return true;
  }
  const Result rc = appletLockExit();
  if (R_FAILED(rc)) {
    std::fprintf(stderr, "[clocks] appletLockExit failed (0x%X); no %s override\n", unsigned(rc), what);
    return false;
  }
  g_exit_locked = true;
  return true;
}

void UnlockExitIfIdle() {
  if (g_exit_locked && !g_cpu_initial && g_cpu_previous_hz == 0 && !g_gpu_initial) {
    appletUnlockExit();
    g_exit_locked = false;
  }
}

bool HasService(const char* name) {
  const SmServiceName encoded = smEncodeName(name);
  bool has = false;
  if (hosversionAtLeast(12, 0, 0)) {
    TipcService* sm = smGetServiceSessionTipc();
    if (!sm || R_FAILED(tipcDispatchInOut(sm, 65100, encoded, has))) {
      return false;
    }
  } else {
    Service* sm = smGetServiceSession();
    if (!sm || R_FAILED(serviceDispatchInOut(sm, 65100, encoded, has))) {
      return false;
    }
  }
  return has;
}

bool Open() {
  if (g_open) {
    return true;
  }
  if (g_attempts >= 5) {
    return false;
  }
  ++g_attempts;
  static const char* const kNames[] = {"sys:clk",  "hoc:clk", "hocclk",
                                         "sysclk",   "clk:sys", "sys:oc"};
  const char* chosen = nullptr;
  char found[160];
  found[0] = '\0';
  for (const char* name : kNames) {
    if (!HasService(name)) {
      continue;
    }
    if (found[0]) {
      std::strncat(found, ", ", sizeof(found) - std::strlen(found) - 1);
    }
    std::strncat(found, name, sizeof(found) - std::strlen(found) - 1);
    if (!chosen) {
      chosen = name;
    }
  }
  if (!chosen) {
    if (g_attempts == 1) {
      Warning("[clocks] no known clock sysmodule found (tried: sys:clk, hoc:clk, "
            "hocclk, sysclk, clk:sys, sys:oc): there is nobody to ask");
    }
    g_attempts = 5;
    return false;
  }
  const Result rc = smGetService(&g_service, chosen);
  if (R_FAILED(rc)) {
    if (g_attempts == 1) {
      std::fprintf(stderr, "[clocks] '%s' exists but could not be opened. Error 0x%X\n", chosen,
                   (unsigned)rc);
    }
    return false;
  }
  uint32_t version = 0;
  if (R_FAILED(RequestVersionApi(&version))) {
    std::fprintf(stderr,
                 "[clocks] '%s' opened but does not answer GetApiVersion: it is not the sys-clk "
                 "interface, nothing is touched (services found: %s)\n",
                 chosen, found);
    serviceClose(&g_service);
    g_attempts = 5;
    return false;
  }
  char version_text[64];
  std::memset(version_text, 0, sizeof(version_text));
  if (R_SUCCEEDED(RequestVersionText(version_text, sizeof(version_text)))) {
    version_text[sizeof(version_text) - 1] = 0;
    char line[160];
    std::snprintf(line, sizeof(line), "[clocks] sysmodule version: %s", version_text);
    Warning(line);
  } else {
    Warning("[clocks] the sysmodule does not answer GetVersionString (command 1)");
  }
  DumpContext();
  std::fprintf(stderr, "[clocks] sysmodule '%s', API %u (services found: %s)\n", chosen,
               (unsigned)version, found);
  g_open = true;
  Warning("[clocks] ready: the clocks can follow Reverse-NX");
  return true;
}

uint32_t MhzFromProfile(const ProfilesList& list, unsigned profile, unsigned module) {
  const uint32_t specific = list.mhz[profile][module];
  if (specific || (profile != kUsbProfile && profile != kOfficialProfile)) {
    return specific;
  }
  const uint32_t charging = list.mhz[kChargingProfile][module];
  return charging ? charging : list.mhz[kHandheldProfile][module];
}

unsigned CurrentHandheldProfile() {
  PsmChargerType charger = PsmChargerType_Unconnected;
  if (R_SUCCEEDED(psmInitialize())) {
    psmGetChargerType(&charger);
    psmExit();
  }
  if (charger == PsmChargerType_EnoughPower) {
    return kOfficialProfile;
  }
  if (charger == PsmChargerType_LowPower) {
    return kUsbProfile;
  }
  return kHandheldProfile;
}

void ReadProfile(unsigned profile, uint32_t output[kModules]) {
  std::memset(output, 0, sizeof(uint32_t) * kModules);

  uint64_t tid = 0;
  svcGetInfo(&tid, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0);

  ProfilesList list{};
  if (tid && R_SUCCEEDED(RequestProfiles(tid, &list))) {
    for (unsigned m = 0; m < kModules; ++m) {
      output[m] = MhzFromProfile(list, profile, m);
    }
  }
  bool missing = false;
  for (unsigned m = 0; m < kModules; ++m) {
    if (!output[m]) {
      missing = true;
    }
  }
  if (!missing) {
    return;
  }
  ProfilesList global{};
  if (R_SUCCEEDED(RequestProfiles(kGlobalProfile, &global))) {
    for (unsigned m = 0; m < kModules; ++m) {
      if (!output[m]) {
        output[m] = MhzFromProfile(global, profile, m);
      }
    }
  }
}

void Apply(bool a_docked) {
  g_applied = true;
  uint32_t mhz[kModules] = {0, 0, 0};
  ReadProfile(a_docked ? kDockedProfile : kHandheldProfile, mhz);
  uint32_t hz[kModules] = {0, 0, 0};
  for (unsigned m = 0; m < kModules; ++m) {
    hz[m] = mhz[m] * 1000000u;
  }
  if (!a_docked) {
    for (unsigned m = 0; m < kModules; ++m) {
      if (!hz[m]) {
        hz[m] = kHandheldOfSeriesHz[m];
      }
    }
  }
  hz[2] = 0;
  if (g_cpu_initial || g_cpu_previous_hz != 0) {
    hz[0] = 0;
  }
  if (g_gpu_initial) {
    hz[1] = 0;
  }
  if (!hz[0] && !hz[1] && !hz[2]) {
    Warning("[clocks] nothing is set in that column: nothing is touched");
    return;
  }
  for (unsigned m = 0; m < kModules; ++m) {
    if (hz[m] && R_SUCCEEDED(PutOverride(m, hz[m]))) {
      g_set[m] = true;
    }
  }
  std::fprintf(stderr,
               "[clocks] %s by Reverse-NX: CPU %u kHz, GPU %u kHz, memory untouched (0 = as it was)\n",
               a_docked ? "docked" : "handheld", hz[0] / 1000u, hz[1] / 1000u);
}

void Drop() {
  g_applied = false;
  bool any = false;
  for (unsigned m = 0; m < kModules; ++m) {
    if (g_set[m]) {
      PutOverride(m, 0);
      g_set[m] = false;
      any = true;
    }
  }
  if (any) {
    Warning("[clocks] released: the sysmodule sets them back");
  }
}

void DropOnExit(bool fatal) {
  g_finishing = true;
  const bool cpu_held = g_cpu_initial || g_cpu_previous_hz != 0;
  if (g_gpu_initial) {
    const Result rc = PutOverride(1, 0);
    if (!fatal) {
      std::fprintf(stderr, "[clocks] GPU on exit: %s (0x%X)\n", R_SUCCEEDED(rc) ? "released" : "error",
                   unsigned(rc));
    }
    g_gpu_initial = false;
  }
  if (cpu_held) {
    Result rc = 0;
    if (g_cpu_initial) {
      rc = PutOverride(0, 0);
    } else {
      ApmPerformanceMode mode = ApmPerformanceMode_Invalid;
      if (R_SUCCEEDED(apmGetPerformanceMode(&mode)) && mode == ApmPerformanceMode_Normal) {
        rc = AccessCpuClkrst(g_cpu_previous_hz);
      }
    }
    if (!fatal) {
      std::fprintf(stderr, "[clocks] CPU on exit: %s (0x%X)\n", R_SUCCEEDED(rc) ? "released" : "error",
                   unsigned(rc));
    }
    g_cpu_initial = false;
    g_cpu_previous_hz = 0;
  }
  if (!fatal && g_open) {
    Drop();
  }
  if (g_exit_locked) {
    appletUnlockExit();
    g_exit_locked = false;
  }
}

}

void FollowMode(bool effective_docked, bool docked_real) {
  Lock lock;
  if (g_finishing) {
    return;
  }
  const bool want =
      g_enabled.load(std::memory_order_relaxed) != 0 && effective_docked != docked_real;
  if (want == g_applied && (!want || effective_docked == g_applied_docked)) {
    return;
  }
  if (!Open()) {
    return;
  }
  if (want) {
    if (g_applied && effective_docked != g_applied_docked) {
      Drop();
    }
    g_applied_docked = effective_docked;
    Apply(effective_docked);
  } else {
    Drop();
  }
}

void Enable(bool enabled) {
  g_enabled.store(enabled ? 1 : 0, std::memory_order_relaxed);
  Lock lock;
  if (!enabled && g_applied) {
    Drop();
  }
}

uint32_t ReadCurrentCpu() {
  uint32_t current = 0;
  return R_SUCCEEDED(AccessCpuClkrst(0, &current)) ? current : 0;
}

void RequestInitialCpu(uint32_t hz, uint32_t before_apm) {
  Lock lock;
  if (!hz || g_finishing || g_cpu_initial || g_cpu_previous_hz != 0) {
    return;
  }
  ApmPerformanceMode mode = ApmPerformanceMode_Invalid;
  if (R_FAILED(apmGetPerformanceMode(&mode)) || mode != ApmPerformanceMode_Normal) {
    return;
  }
  const uint32_t current = std::max(before_apm, ReadCurrentCpu());
  if (!current || current >= hz) {
    std::fprintf(stderr, "[clocks] initial CPU: reading %u kHz, target %u kHz; the request is skipped\n",
                 current / 1000u, hz / 1000u);
    return;
  }
  const bool sysmodule = Open();
  if (sysmodule) {
    uint32_t profile[kModules]{};
    ReadProfile(CurrentHandheldProfile(), profile);
    if (uint64_t(profile[0]) * 1000000u >= hz) {
      std::fprintf(stderr, "[clocks] initial CPU: profile %u MHz, target %u kHz; the profile is kept\n",
                   profile[0], hz / 1000u);
      return;
    }
  }
  if (!LockExitOnce("CPU")) {
    return;
  }
  uint32_t previous = 0;
  const Result rc = sysmodule ? PutOverride(0, hz) : AccessCpuClkrst(hz, &previous);
  if (R_FAILED(rc)) {
    std::fprintf(stderr, "[clocks] initial CPU request refused (0x%X)\n", unsigned(rc));
    UnlockExitIfIdle();
    return;
  }
  if (sysmodule) {
    g_cpu_initial = true;
    g_set[0] = false;
  } else {
    g_cpu_previous_hz = previous;
  }
  std::fprintf(stderr, "[clocks] initial CPU: %u MHz requested once through %s\n", hz / 1000000u,
               sysmodule ? "the sysmodule" : "clkrst");
}

bool RequestInitialGpu(uint32_t hz) {
  Lock lock;
  if (!hz || g_finishing || g_gpu_initial) {
    return true;
  }
  if (!Open()) {
    return false;
  }
  uint32_t profile[kModules]{};
  ReadProfile(CurrentHandheldProfile(), profile);
  const uint64_t profile_hz = uint64_t(profile[1]) * 1000000u;
  const uint32_t current = ReadGpuClkrst();
  const uint32_t floor_hz = hz - 1000000u;
  if (profile_hz >= floor_hz || current >= floor_hz) {
    std::fprintf(stderr,
                 "[clocks] initial GPU: profile %u MHz, reading %u kHz, target %u kHz; the request is skipped\n",
                 profile[1], current / 1000u, hz / 1000u);
    return true;
  }
  if (!LockExitOnce("GPU")) {
    return true;
  }
  const Result rc = PutOverride(1, hz);
  if (R_FAILED(rc)) {
    std::fprintf(stderr, "[clocks] initial GPU request refused (0x%X)\n", unsigned(rc));
    UnlockExitIfIdle();
    return true;
  }
  g_gpu_initial = true;
  g_set[1] = false;
  std::fprintf(stderr, "[clocks] initial GPU: %u kHz requested once through the sysmodule (profile %u MHz, "
               "reading %u kHz); memory untouched\n",
               hz / 1000u, profile[1], current / 1000u);
  return true;
}

}

extern "C" void RexSwitchClocksOnExit(void) {
  using namespace rex::ui::switch_sysclk;
  Lock lock;
  DropOnExit(false);
}

extern "C" void RexSwitchClocksOnFatal(void) {
  using namespace rex::ui::switch_sysclk;
  if (mutexTryLock(&g_lock)) {
    DropOnExit(true);
    mutexUnlock(&g_lock);
  }
}

extern "C" void RexSwitchClocksReverseEnable(int enabled) {
  rex::ui::switch_sysclk::Enable(enabled != 0);
}

#endif
