#pragma once
#include <atomic>
#include <cstdint>
#include <string>

namespace ssasr::host50 {

constexpr int kItems = 400;
constexpr int H(int n) { return 100 + n; }
constexpr int C(int n) { return 200 + n; }
constexpr int N(int n) { return 300 + n; }
struct Switches {
  bool on[kItems] = {};
  bool verify = false;
  bool census = false;
  int mark_check = 256;
};
extern Switches g_switches;
extern std::atomic<bool> g_ready;
[[gnu::cold, gnu::noinline]] void LatchSwitches();
[[gnu::always_inline]] inline const Switches &S() {
  if (!g_ready.load(std::memory_order_relaxed)) [[unlikely]]
    LatchSwitches();
  return g_switches;
}
[[gnu::always_inline]] inline bool On(int item) { return S().on[item]; }
[[gnu::always_inline]] inline bool VerifyOn() { return S().verify; }
#if defined(RENUT_DIAG_CENSUS_OFF)
constexpr bool CensusOn() { return false; }
#else
[[gnu::always_inline]] inline bool CensusOn() { return S().census; }
#endif

enum Count : uint32_t {
  kDeltas,
  kChunksMarked,
  kChunksCompared,
  kChunksTaken,
  kChunksTakenBlind,
  kMarkMisses,
  kMarkChecks,
  kEmptyDeltas,
  kGroupsDirty,
  kGroupsSame,
  kDeltaBytes,
  kSetterCalls,
  kSetterTicks,
  kTextureCalls,
  kTextureTicks,
  kTextureSame,
  kSamplerCalls,
  kSamplerTicks,
  kSamplerSame,
  kStateCalls,
  kStateTicks,
  kStreamCalls,
  kStreamTicks,
  kStreamSame,
  kDrawCalls,
  kDrawTicks,
  kCaptureTicks,
  kPushes,
  kPlainPushes,
  kStackChecks,
  kStackSurfaces,
  kCountCount
};
extern std::atomic<uint64_t> g_count[kCountCount];
[[gnu::always_inline]] inline void Add(Count c, uint64_t v = 1) {
  g_count[c].store(g_count[c].load(std::memory_order_relaxed) + v, std::memory_order_relaxed);
}
uint64_t Ticks();
void MarksMissed(uint32_t chunk_offset, uint64_t marks, bool learned = false);
[[gnu::always_inline]] inline int MarkCheckEvery() { return S().mark_check; }
extern std::atomic<bool> g_marks_failed;
void NoteTags(uint64_t states, uint64_t fetch, uint64_t misc, uint64_t unmarked_taken);
std::string Report(double seconds);

}
