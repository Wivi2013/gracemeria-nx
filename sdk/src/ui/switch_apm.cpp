#include "rex/ui/switch_apm.h"
#include "rex/ui/switch_sysclk.h"

#if REX_PLATFORM_SWITCH

#include <switch.h>

#include <atomic>
#include <cstdio>

namespace {

std::atomic<int> g_request{0};
std::atomic<bool> g_done{false};

constexpr u64 kProbeStepNs = 150000000ULL;
constexpr int kProbeSteps = 10;
constexpr u32 kMarginHz = 20000000u;

bool ReadClocks(u32& gpu_hz, u32& emc_hz) {
  gpu_hz = 0;
  emc_hz = 0;
  if (R_FAILED(clkrstInitialize())) {
    return false;
  }
  bool ok = true;
  ClkrstSession gpu_session{};
  ClkrstSession emc_session{};
  if (R_SUCCEEDED(clkrstOpenSession(&gpu_session, PcvModuleId_GPU, 3))) {
    if (R_FAILED(clkrstGetClockRate(&gpu_session, &gpu_hz))) ok = false;
    clkrstCloseSession(&gpu_session);
  } else {
    ok = false;
  }
  if (R_SUCCEEDED(clkrstOpenSession(&emc_session, PcvModuleId_EMC, 3))) {
    if (R_FAILED(clkrstGetClockRate(&emc_session, &emc_hz))) ok = false;
    clkrstCloseSession(&emc_session);
  } else {
    ok = false;
  }
  clkrstExit();
  return ok;
}

bool MemoryStillFor(u32 emc0, u32& gpu, u32& emc) {
  for (int i = 0; i < kProbeSteps; ++i) {
    svcSleepThread(kProbeStepNs);
    if (!ReadClocks(gpu, emc)) {
      return false;
    }
    if ((emc > emc0 ? emc - emc0 : emc0 - emc) > kMarginHz) {
      return false;
    }
  }
  return true;
}

std::atomic<u32> g_cpu_request_hz{0};
std::atomic<bool> g_running{false};
std::atomic<bool> g_docked_warned{false};
std::atomic<int> g_apm_ticks{0};

struct Candidate {
  int mhz;
  uint32_t config;
  int emc;
};

constexpr Candidate kCandidates[] = {
    {460, 0x92220008u, 1331},
    {460, 0x92220007u, 1600},
    {384, 0x00020004u, 1331},
    {384, 0x00010000u, 1600},
};

}

extern "C" void RexSwitchApmRequestGpuMhz(int mhz) {
  g_request.store(mhz, std::memory_order_relaxed);
}

extern "C" void RexSwitchApmRequestCpuMhz(int mhz) {
  g_cpu_request_hz.store(mhz > 0 ? u32(mhz) * 1000000u : 0u, std::memory_order_relaxed);
}

namespace {

void ApplyGpu(ApmPerformanceMode mode, int mhz) {
  uint32_t config_original = 0;
  const bool has_original = R_SUCCEEDED(apmGetPerformanceConfiguration(mode, &config_original));

  u32 gpu0 = 0, emc0 = 0;
  if (!ReadClocks(gpu0, emc0)) {
    std::fprintf(stderr,
                 "[apm] the real clocks can't be read (clkrst): nothing is changed, because without "
                 "checking there's no way to make sure the memory is left alone\n");
    return;
  }
  std::fprintf(stderr, "[apm] starting point: config 0x%08X, GPU %.1f MHz, memory %.1f MHz\n",
               has_original ? config_original : 0u, double(gpu0) / 1e6, double(emc0) / 1e6);

  const u32 target_gpu_hz = u32(mhz) * 1000000u;
  if (gpu0 + kMarginHz >= target_gpu_hz) {
    std::fprintf(stderr, "[apm] GPU already at %.1f MHz (target %d): nothing is requested\n", double(gpu0) / 1e6,
                 mhz);
    return;
  }

  bool any = false;
  for (const Candidate& c : kCandidates) {
    const u32 table_emc_hz = u32(c.emc) * 1000000u;
    if (c.mhz != mhz || (table_emc_hz > emc0 ? table_emc_hz - emc0 : emc0 - table_emc_hz) > kMarginHz) {
      continue;
    }
    any = true;
    if (R_FAILED(apmSetPerformanceConfiguration(mode, c.config))) {
      continue;
    }
    u32 gpu1 = 0, emc1 = 0;
    const bool memory_still = MemoryStillFor(emc0, gpu1, emc1);
    const bool gpu_rose = gpu1 + kMarginHz >= target_gpu_hz;
    if (gpu_rose && memory_still) {
      std::fprintf(stderr,
                   "[apm] SET configuration 0x%08X (table: GPU %d, EMC %d): GPU %.1f MHz (was %.1f), "
                   "memory untouched at %.1f MHz, checked for %.1f s in a row\n",
                   c.config, c.mhz, c.emc, double(gpu1) / 1e6, double(gpu0) / 1e6, double(emc1) / 1e6,
                   double(kProbeStepNs) * kProbeSteps / 1e9);
      return;
    }
    std::fprintf(stderr, "[apm] rejected 0x%08X: GPU %.1f MHz, memory %.1f MHz (%s)\n", c.config,
                 double(gpu1) / 1e6, double(emc1) / 1e6,
                 !gpu_rose ? "the GPU does not reach the request" : "IT MOVES THE MEMORY");
  }

  if (!any) {
    std::fprintf(stderr,
                 "[apm] no %d MHz configuration keeps the memory at its current %.1f MHz: the GPU is not "
                 "requested, the memory stays as the user set it\n",
                 mhz, double(emc0) / 1e6);
    return;
  }

  if (has_original && R_SUCCEEDED(apmSetPerformanceConfiguration(mode, config_original))) {
    u32 gpu2 = 0, emc2 = 0;
    MemoryStillFor(emc0, gpu2, emc2);
    std::fprintf(stderr,
                 "[apm] this firmware has NO %d MHz configuration that keeps the memory at %.1f MHz; "
                 "back to the original 0x%08X (GPU %.1f MHz, memory %.1f MHz)\n",
                 mhz, double(emc0) / 1e6, config_original, double(gpu2) / 1e6, double(emc2) / 1e6);
  } else {
    std::fprintf(stderr, "[apm] no %d MHz configuration worked and the original could NOT be restored: "
                         "check the clocks in the overlay\n",
                 mhz);
  }
}

}

extern "C" void RexSwitchApmApply(void) {
  const int mhz = g_request.load(std::memory_order_relaxed);
  if ((mhz <= 0 && g_cpu_request_hz.load(std::memory_order_relaxed) == 0) ||
      g_done.load(std::memory_order_relaxed) || g_running.exchange(true)) {
    return;
  }
  if (g_done.load(std::memory_order_relaxed)) {
    g_running.store(false);
    return;
  }
  ApmPerformanceMode mode = ApmPerformanceMode_Invalid;
  if (R_FAILED(apmGetPerformanceMode(&mode))) {
    std::fprintf(stderr, "[apm] could not read the performance mode; nothing is touched\n");
    g_done.store(true, std::memory_order_relaxed);
    g_running.store(false);
    return;
  }
  if (mode != ApmPerformanceMode_Normal) {
    if (!g_docked_warned.exchange(true)) {
      std::fprintf(stderr, "[apm] the console is docked (mode %d): nothing is requested until it goes "
                           "handheld\n",
                   int(mode));
    }
    g_running.store(false);
    return;
  }
  g_done.store(true, std::memory_order_relaxed);
  const u32 cpu_hz = g_cpu_request_hz.load(std::memory_order_relaxed);

  const u32 gpu_hz = mhz == 460 ? 460800000u : u32(mhz > 0 ? mhz : 0) * 1000000u;
  const bool gpu_by_sysmodule = mhz > 0 && rex::ui::switch_sysclk::RequestInitialGpu(gpu_hz);
  const bool gpu_by_apm = mhz > 0 && !gpu_by_sysmodule;
  const u32 cpu_before_apm = cpu_hz && gpu_by_apm ? rex::ui::switch_sysclk::ReadCurrentCpu() : 0;
  if (gpu_by_apm) {
    ApplyGpu(mode, mhz);
  }
  rex::ui::switch_sysclk::RequestInitialCpu(cpu_hz, cpu_before_apm);
  g_running.store(false);
}

extern "C" void RexSwitchApmWatch(void) {
  if (!g_done.load(std::memory_order_relaxed) &&
      (g_request.load(std::memory_order_relaxed) > 0 || g_cpu_request_hz.load(std::memory_order_relaxed) > 0) &&
      g_apm_ticks.fetch_add(1, std::memory_order_relaxed) % 5 == 0) {
    RexSwitchApmApply();
  }
}

extern "C" void RexSwitchApmCpuBoost(int mode) {
  if (mode <= 0) return;
  const Result rc = appletSetCpuBoostMode(ApmCpuBoostMode(mode));
  std::fprintf(stderr, "[apm] appletSetCpuBoostMode(%d) -> 0x%X\n", mode, unsigned(rc));
}

#else
extern "C" void RexSwitchApmRequestGpuMhz(int) {}
extern "C" void RexSwitchApmRequestCpuMhz(int) {}
extern "C" void RexSwitchApmCpuBoost(int) {}
extern "C" void RexSwitchApmApply(void) {}
extern "C" void RexSwitchApmWatch(void) {}
#endif
