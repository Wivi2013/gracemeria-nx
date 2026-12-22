#pragma once

#include <string>

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace rex::system::waitreg {

extern std::atomic<bool> g_on;
extern std::atomic<bool> g_reads_on;
extern std::atomic<bool> g_objects_on;

enum WaitKind : uint32_t { kWaitOne = 1, kWaitAny = 2, kWaitAll = 3, kSignalAndWait = 4 };
enum SignalKind : uint32_t { kSet = 1, kPulse = 2, kReset = 3, kRelease = 4 };

void BeginSlow(uint32_t handle, uint32_t object_type, uint32_t count, uint32_t kind, int64_t timeout_ms);
void EndSlow();
void NoteSignalSlow(uint32_t handle, uint32_t kind);
void NoteFileReadSlow(uint64_t bytes);
void NoteObjectSlow(uint32_t object_guest, const void* object_host, uint32_t own_kthread);

inline void Begin(uint32_t handle, uint32_t object_type, uint32_t count, uint32_t kind, int64_t timeout_ms) {
  if (g_on.load(std::memory_order_relaxed) && timeout_ms != 0)
    BeginSlow(handle, object_type, count, kind, timeout_ms);
}
inline void End() {
  if (g_on.load(std::memory_order_relaxed)) EndSlow();
}
inline void NoteSignal(uint32_t handle, uint32_t kind) {
  if (g_on.load(std::memory_order_relaxed) && handle != 0) NoteSignalSlow(handle, kind);
}
template <typename Object>
inline void NoteSignalOf(Object* object, uint32_t kind) {
  if (g_on.load(std::memory_order_relaxed)) {
    auto& handles = object->handles();
    if (!handles.empty()) NoteSignalSlow(uint32_t(handles[0]), kind);
  }
}
inline bool ObjectNotesOn() {
  return g_on.load(std::memory_order_relaxed) && g_objects_on.load(std::memory_order_relaxed);
}
inline void NoteFileRead(uint64_t bytes) {
  if (g_reads_on.load(std::memory_order_relaxed)) NoteFileReadSlow(bytes);
}

uint64_t NowNs();

void WaitGuestCallers(uint32_t out[5]);

struct WaitView {
  uint32_t host_thread;
  uint32_t handle;
  uint32_t object_type;
  uint32_t count;
  uint32_t kind;
  int64_t timeout_ms;
  uint64_t since_ns;
  uint32_t guest[5];
  uint32_t object_guest;
  const void* object_host;
};
size_t CopyWaits(WaitView* out, size_t max);

uint32_t HostThreadOfKthread(uint32_t kthread);
struct CritSecView {
  bool read = false;
  bool fits = false;
  int32_t lock_count = 0, recursion = 0;
  uint32_t owner = 0;
};
CritSecView ReadCriticalSection(uint32_t object_guest, const void* object_host);

struct SignalView {
  bool seen = false;
  uint64_t last_set_ns = 0;
  uint64_t last_reset_ns = 0;
  uint32_t sets = 0;
  uint32_t resets = 0;
  uint32_t last_set_lr = 0;
  uint32_t last_set_thread = 0;
};
SignalView FindSignal(uint32_t handle);

uint64_t FileReads();
uint64_t FileReadBytes();

std::string DescribeCritSecWaits();

}
