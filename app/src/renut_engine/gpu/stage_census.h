#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>

#if defined(__SWITCH__)
#include <switch.h>
#endif

namespace renut::gpu::census {

enum Stage : uint32_t {
  kFastDraw,
  kDrawState,
  kFillTextures,
  kPushConstants,
  kBindTargets,
  kSetPipeline,
  kBindStreams,
  kWholeGeometry,
  kHostDraw,
  kCardsProve,
  kUpload,
  kRefreshBinding,
  kResolveSetup,
  kRunItem,
  kNewOp,
  kBeginCbFence,
  kStageCount
};

extern std::atomic<int> g_on;
bool OnSlow();
#if defined(RENUT_DIAG_CENSUS_OFF)
constexpr bool On() { return false; }
#else
inline bool On() {
  const int on = g_on.load(std::memory_order_relaxed);
  return on >= 0 ? on != 0 : OnSlow();
}
#endif

struct Acc {
  std::atomic<uint64_t> ticks{0};
  std::atomic<uint64_t> n{0};
};
extern Acc g_acc[kStageCount];

inline uint64_t Now() {
#if defined(__SWITCH__)
  return armGetSystemTick();
#else
  return uint64_t(std::chrono::steady_clock::now().time_since_epoch().count());
#endif
}

#if defined(RENUT_DIAG_CENSUS_OFF)
class Scope {
 public:
  explicit Scope(Stage) {}
  Scope(const Scope &) = delete;
  Scope &operator=(const Scope &) = delete;
};
#else
class Scope {
 public:
  explicit Scope(Stage s) : stage_(s), on_(On()) {
    if (on_)
      start_ = Now();
  }
  ~Scope() {
    if (on_) {
      g_acc[stage_].ticks.fetch_add(Now() - start_, std::memory_order_relaxed);
      g_acc[stage_].n.fetch_add(1, std::memory_order_relaxed);
    }
  }
  Scope(const Scope &) = delete;
  Scope &operator=(const Scope &) = delete;

 private:
  Stage stage_;
  bool on_;
  uint64_t start_ = 0;
};
#endif

std::string Report(double seconds);

}
