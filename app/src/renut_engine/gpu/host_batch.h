#pragma once

#include <atomic>
#include <cstdint>
#include <string>

#include "renut_engine/gpu/banjo_renut_tuning.h"

namespace renut::gpu::host_batch {

enum Item : uint32_t {
  kSkipUnused,
  kInheritByChunk,
  kWholeRepeat,
  kCleanerPriority,
  kInheritWords,
  kPipelineTwoWay,
  kRemoved17,
  kProvisionalKey,
  kWakeBatchAll,
  kViewportMemo,
  kMeshGenWhole,
  kItemCount
};
constexpr int kAbBase = 230;

struct Switches {
  bool on[kItemCount] = {};
};
extern Switches g_switches;
extern std::atomic<bool> g_ready;
[[gnu::cold, gnu::noinline]] void LatchSwitches();

[[gnu::always_inline]] inline bool On(Item i) {
  if (!g_ready.load(std::memory_order_relaxed)) [[unlikely]]
    LatchSwitches();
  return g_switches.on[i] && banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) != kAbBase + int(i);
}
[[gnu::always_inline]] inline bool KeyOn(Item i) {
  if (!g_ready.load(std::memory_order_relaxed)) [[unlikely]]
    LatchSwitches();
  return g_switches.on[i];
}

int CleanerPriority();
void SetThisThreadPriority(int priority);
int BackgroundPriority();

enum Count : uint32_t {
  kRestoreOps,
  kRestoreBytesAll,
  kRestoreBytesChunk,
  kWholeTries,
  kWholeRepeats,
  kTextureSetCalls,
  kTextureSetSame,
  kTextureSetSeen,
  kResolveCalls,
  kResolveTicksDest,
  kResolveTicksWork,
  kUploadCalls,
  kUploadBytes,
  kFenceWaits,
  kFenceWaitTicks,
  kFenceWaitsKicked,
  kConvertWholeBytes,
  kConvertRangeBytes,
  kConvertUpBytes,
  kFastDraws,
  kFastDrawsNoFields,
  kOpGrowths,
  kOps,
  kOpsStackHeaders,
  kWakesDraw,
  kWakesOther,
  kWakeTicks,
  kRecordLockWaits,
  kRecordLockTicks,
  kImmediateDraws,
  kImmediateTicks,
  kSetterCalls,
  kCountCount
};
extern std::atomic<uint64_t> g_count[kCountCount];
#if defined(RENUT_DIAG_CENSUS_OFF)
constexpr bool CensusOn() { return false; }
#else
bool CensusOn();
#endif
bool VerifyOn();
void VerifyDiffer(const char *what);
[[gnu::always_inline]] inline void Add(Count c, uint64_t v = 1) {
  g_count[c].store(g_count[c].load(std::memory_order_relaxed) + v, std::memory_order_relaxed);
}
uint64_t Ticks();
void NoteUpload(uint32_t guest_va, uint32_t width, uint32_t height, uint32_t format, uint64_t bytes);
std::string Report(double seconds);

}
