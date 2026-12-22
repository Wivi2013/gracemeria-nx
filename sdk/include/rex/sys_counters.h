#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace rex::syscount {

enum : unsigned {
  kAlertSlice = 40,
  kAlertWake = 41,
  kMultiBlock = 42,
  kMultiWake = 43,
  kMultiSafety = 44,
  kMultiPoll = 45,
  kTimestampTick = 46,
  kClockCall = 47,
  kClockBlocked = 48,
  kObjLookup = 49,
  kObjBlocked = 50,
  kVolumeMask = 51,
  kVblankTick = 52,
  kAudioNative = 53,
  kAudioMismatch = 54,
  kCritSecWait = 55,
  kSignalIdle = 56,
  kCount = 57,
  kCensusCritSecEnter = 57,
  kCensusCritSecRecursive = 58,
  kCensusEventSet = 59,
  kCensusSemRelease = 60,
  kCensusWait = 61,
  kCensusNativeObject = 62,
  kCensusTryEnter = 63,
  kCensusFlushWrite = 64,
  kCensusFlushSame = 65,
  kCensusNoteShaderLocked = 66,
  kCensusCritSecPcrOwner = 67,
  kCensusCritSecOwnerMismatch = 68,
  kCensusLogCall = 69,
  kCensusLookupHeap = 70,
  kCensusRetainRelease = 71,
  kCensusKernelState = 72,
  kCensusRoundNearest = 76,
  kCensusRoundZero = 77,
  kCensusRoundUpDown = 78,
  kCensusFpuRegions = 79,
  kCensusFpuDenormal = 80,
  kCensusWaitPoll = 81,
  kCensusWaitPollTimeout = 82,
  kCensusWaitSignalled = 83,
  kCensusMutantWait = 84,
  kCensusMutantRelease = 85,
  kCensusEventPulse = 86,
  kCensusSignalWaitEvent = 87,
  kCensusCount = 88,
};

inline constexpr unsigned kSwitchLateGrant = 60;
inline constexpr unsigned kSwitchEventPulse = 61;
inline constexpr unsigned kSwitchSignalWaitEvent = 62;

#if !defined(__SWITCH__)
void Census(unsigned id, uint64_t n);
uint64_t CensusRead(unsigned id);
void CensusSite(unsigned id);
void CensusSitesEnable(bool on);
size_t CensusSites(uint64_t* addresses, uint64_t* counts, size_t capacity);
void CensusDenormalSite(uint64_t address);
void CensusFpuRegionEnd(uint32_t csr);
size_t CensusDenormalSites(uint64_t* addresses, uint64_t* counts, size_t capacity);
std::atomic<uint64_t>* ExportCounter(const char* name);
size_t ExportCensus(const char** names, uint64_t* counts, size_t capacity);
#endif

}

#if defined(__SWITCH__)
extern "C" void RexSwitchPerfAdd(unsigned id, uint64_t value);
namespace rex::syscount {
extern std::atomic<bool> g_switch_counting;
}
#define REX_SYS_COUNT(id, n)                                                     \
  do {                                                                           \
    if (::rex::syscount::g_switch_counting.load(std::memory_order_relaxed))      \
      RexSwitchPerfAdd((id), static_cast<uint64_t>(n));                          \
  } while (0)
#define REX_SYS_SWITCH_COUNT(id, n) REX_SYS_COUNT((id), (n))
#define REX_SYS_CENSUS(id, n) ((void)0)
#define REX_SYS_CENSUS_SITE(id) ((void)0)
#else
#define REX_SYS_SWITCH_COUNT(id, n) ((void)0)
#define REX_SYS_CENSUS_SITE(id) ::rex::syscount::CensusSite((id))
#define REX_SYS_COUNT(id, n) ::rex::syscount::Census((id), static_cast<uint64_t>(n))
#define REX_SYS_CENSUS(id, n) ::rex::syscount::Census((id), static_cast<uint64_t>(n))
#endif
