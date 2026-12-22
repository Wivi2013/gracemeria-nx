#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <rex/types.h>

namespace renut::gpu::render_thread {

void SetBeforePushHook(void (*hook)());
void SetBeforePushHook2(void (*hook)(), const std::atomic<bool> *armed = nullptr);
void RefreshPushHot();
void RunBeforePushHook(int which);

void Queue(std::function<void()> work);

void QueueUnlocked(std::function<void()> work);
void QueueResolveWork(std::function<void()> work);
extern void (*g_before_item)(bool lock_held);
void QueuePrefetched(const void *prefetch0, const void *prefetch1, std::function<void()> work);
void QueuePrefetchedPlain(const void *prefetch0, const void *prefetch1, void (*fn)(void *), void *arg,
                          uint32_t prefetch1_bytes = 0);

void QueueFenceCompletion(u32 completion_va, u32 fence, uint64_t after_callback);

bool SubmitWorkerOn();
bool SetterLogOn();
void QueuePrefetchedPlainPre(const void *prefetch0, const void *prefetch1, void (*fn)(void *), void *arg,
                             void (*pre)(void *));
std::string SubmitWorkerReport();

void QueueCallbackMarker(uint64_t seq);
uint64_t CallbacksReached();
void CallbacksRun(uint64_t seq);

void NoteDeferredReads(uint64_t seq);
void DeferredReadsDone(uint64_t seq);

bool WaitForFenceProgress(std::chrono::milliseconds timeout);
uint64_t FenceProgress();
bool WaitForFenceProgress(uint64_t seen, std::chrono::milliseconds timeout);

constexpr uint64_t kMaxFramesAhead = 2;
uint64_t QueueFrame(std::function<void()> work);
void InstallLateInput();
std::string LateInputReport();
uint64_t FramesDone();
uint64_t Backlog();
void NoteBacklogWait(uint64_t us);

void Drain();

struct KickCopy {
  const uint8_t *src;
  uint8_t *dst;
  uint32_t size;
  uint32_t readable;
};
bool KickCopierOn();
uint64_t KickCopiesEnqueue(std::vector<KickCopy> &&copies);
void KickCopiesWait(uint64_t ticket);
uint64_t KickCopiesLastTicket();
uint64_t KickCopiesTakenOver();

class WaitScope {
public:
  WaitScope();
  ~WaitScope();
  WaitScope(const WaitScope &) = delete;
  WaitScope &operator=(const WaitScope &) = delete;

private:
  std::chrono::steady_clock::time_point start_;
  bool counted_;
};

void Stop();

}
