#include "renut_engine/gpu/guest/guest_records.h"
#include <rex/latched_switch.h>
#include "renut_engine/gpu/lean_mutex.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>

#include <o1heap.h>
#include <rex/cvar.h>
#include <rex/system/xmemory.h>

#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/ultimate.h"

REXCVAR_DEFINE_INT32(renut_record_heap_mb, 64, "Renut",
                     "The record heap's size in MiB at most (natively created resources' records): 1 to 64; with less "
                     "guest physical memory left the heap takes 48, 32, 24 or 16 below it, the first that can be "
                     "reserved (port 161). A port whose game keeps its own Direct3D (its resources are not created "
                     "here) can give its memory back with a small value. 64: as before")
    .range(1, 64)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_INT32(renut_early_physical_mb, 0, "Renut",
                     "Port 679 (prototype-nx; off): MiB of guest physical memory reserved for the renderer's own "
                     "blocks (and the record heap taken then too) before the game starts, for a game whose memory "
                     "setup takes all the free physical memory (a port's value was 10). 0: nothing is reserved early, "
                     "as before")
    .range(0, 64)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu::records {

namespace {

constexpr u32 kHeapSize = 64u << 20;

std::mutex g_heap_mutex;
O1HeapInstance *g_heap = nullptr;
bool g_oom_logged = false;

LeanSharedMutex g_registry_mutex;
std::unordered_map<u32, RecordKind> g_registry;
std::atomic<uint64_t> g_generation{0};

constexpr u32 kGranuleShift = 4;
static_assert(O1HEAP_ALIGNMENT == (1u << kGranuleShift), "an allocation starts on a granule");
constexpr u32 kPageShift = 16;
constexpr u32 kPages = kHeapSize >> kPageShift;
constexpr u32 kPageEntries = 1u << (kPageShift - kGranuleShift);
constexpr u8 kOwnedBit = 0x80;
constexpr u8 kKindMask = 0x0F;

std::atomic<u32> g_base_va{0};
std::atomic<std::atomic<u8> *> g_pages[kPages] = {};
std::mutex g_pages_mutex;
std::atomic<u32> g_outside{0};

std::atomic<u8> *Entry(u32 guest_va, bool make, bool *outside) {
  const u32 base = g_base_va.load(std::memory_order_acquire);
  const u32 off = guest_va - base;
  *outside = !base || off >= kHeapSize || (off & ((1u << kGranuleShift) - 1));
  if (*outside)
    return nullptr;
  std::atomic<std::atomic<u8> *> &slot = g_pages[off >> kPageShift];
  std::atomic<u8> *page = slot.load(std::memory_order_acquire);
  if (!page) {
    if (!make)
      return nullptr;
    std::lock_guard lock(g_pages_mutex);
    page = slot.load(std::memory_order_relaxed);
    if (!page) {
      page = new std::atomic<u8>[kPageEntries]();
      slot.store(page, std::memory_order_release);
    }
  }
  return &page[(off & ((1u << kPageShift) - 1)) >> kGranuleShift];
}

bool Mark(u32 guest_va, u8 mask, u8 value) {
  bool outside = false;
  std::atomic<u8> *e = Entry(guest_va, true, &outside);
  if (!e)
    return false;
  u8 old = e->load(std::memory_order_relaxed);
  while (!e->compare_exchange_weak(old, u8((old & ~mask) | value), std::memory_order_release,
                                   std::memory_order_relaxed)) {
  }
  return true;
}

int Fast(u32 guest_va) {
  if (!banjo::renut_gpu::RecordsLockFreeOn())
    return -1;
  bool outside = false;
  const std::atomic<u8> *e = Entry(guest_va, false, &outside);
  if (e)
    return e->load(std::memory_order_acquire);
  if (outside && g_outside.load(std::memory_order_acquire))
    return -1;
  return 0;
}

std::mutex g_early_mutex;
u32 g_early_base = 0, g_early_size = 0, g_early_used = 0;

u32 TakeEarlyBlock(u32 size) {
  std::lock_guard lock(g_early_mutex);
  if (!g_early_base || size == 0 || size > g_early_size)
    return 0;
  const u32 aligned = (size + 0xFFFFu) & ~0xFFFFu;
  if (aligned < size || aligned > g_early_size - g_early_used)
    return 0;
  const u32 va = g_early_base + g_early_used;
  g_early_used += aligned;
  return va;
}

}

u32 AllocPhysicalBlock(u32 size, bool quiet) {
  rex::memory::BaseHeap *heap = REX_KERNEL_MEMORY()->LookupHeapByType(true, 64u * 1024u);
  if (!heap) {
    RGPU_ERROR("No guest physical heap");
    return 0;
  }
  u32 guest_va = 0;
  if (!heap->Alloc(size, 64u * 1024u,
                   rex::memory::kMemoryAllocationReserve | rex::memory::kMemoryAllocationCommit,
                   rex::memory::kMemoryProtectRead | rex::memory::kMemoryProtectWrite, true,
                   &guest_va)) {
    if (const u32 early = TakeEarlyBlock(size))
      return early;
    if (!quiet)
      RGPU_ERROR("Reserving {} bytes of guest physical memory failed", size);
    return 0;
  }
  return guest_va;
}

bool ReserveEarlyBlocks(u32 size) {
  const u32 va = AllocPhysicalBlock(size);
  if (!va)
    return false;
  std::lock_guard lock(g_early_mutex);
  g_early_base = va, g_early_size = size, g_early_used = 0;
  return true;
}

void PrepareBeforeGame() {
  const u32 mb = u32(REXCVAR_GET(renut_early_physical_mb));
  if (mb == 0)
    return;
  if (!Init())
    RGPU_ERROR("Renut's record heap could not be reserved before the game (renut_early_physical_mb)");
  if (!ReserveEarlyBlocks(mb << 20))
    RGPU_ERROR("Renut's {} MiB of physical blocks could not be reserved before the game", mb);
}

bool Init() {
  std::lock_guard lock(g_heap_mutex);
  if (g_heap)
    return true;

  auto *memory = REX_KERNEL_MEMORY();
  const u32 cap_mb = u32(std::clamp(int(REXCVAR_GET(renut_record_heap_mb)), 1, int(kHeapSize >> 20)));
  u32 guest_va = 0, size = 0;
  for (const u32 mb : {cap_mb, 48u, 32u, 24u, 16u}) {
    size = mb << 20;
    if (size > kHeapSize || mb > cap_mb)
      continue;
    if ((guest_va = AllocPhysicalBlock(size, true)) != 0)
      break;
  }
  if (!guest_va) {
    RGPU_ERROR("Record heap: reserving even {} bytes failed", size);
    return false;
  }
  if (size != (cap_mb << 20))
    RGPU_WARN("Record heap: {} MiB (the {} MiB could not be reserved)", size >> 20, cap_mb);
  else if (cap_mb != (kHeapSize >> 20))
    RGPU_INFO("Record heap: {} MiB (renut_record_heap_mb)", cap_mb);
  g_heap = o1heapInit(memory->TranslateVirtual<void *>(guest_va), size);
  if (!g_heap) {
    RGPU_ERROR("Record heap: o1heapInit failed");
    return false;
  }
  g_base_va.store(guest_va, std::memory_order_release);
  return true;
}

void *AllocRaw(size_t size) {
  std::lock_guard lock(g_heap_mutex);
  if (!g_heap) {
    RGPU_ERROR("Record heap used before Init");
    return nullptr;
  }
  void *p = o1heapAllocate(g_heap, size ? size : 1);
  if (!p && !g_oom_logged) {
    RGPU_ERROR("Record heap exhausted ({} bytes requested)", size);
    g_oom_logged = true;
  }
  return p;
}

void FreeRaw(void *host) {
  if (!host)
    return;
  std::lock_guard lock(g_heap_mutex);
  if (g_heap)
    o1heapFree(g_heap, host);
}

std::atomic<bool> g_registered_before_init{false};

void Register(u32 guest_va, RecordKind kind) {
  if (banjo::renut_gpu::RecordsLockFreeOn() && !g_registered_before_init.load(std::memory_order_acquire) &&
      Mark(guest_va, kKindMask, u8(u32(kind) + 1)))
    return;
  std::unique_lock lock(g_registry_mutex);
  if (!g_base_va.load(std::memory_order_acquire))
    g_registered_before_init.store(true, std::memory_order_release);
  if (banjo::renut_gpu::RecordsLockFreeOn() && Mark(guest_va, kKindMask, u8(u32(kind) + 1))) {
    g_registry.erase(guest_va);
    return;
  }
  const bool added = g_registry.insert_or_assign(guest_va, kind).second;
  if (!Mark(guest_va, kKindMask, u8(u32(kind) + 1)) && added)
    g_outside.fetch_add(1, std::memory_order_release);
}

void Unregister(u32 guest_va) {
  if (banjo::renut_gpu::RecordsLockFreeOn() && !g_registered_before_init.load(std::memory_order_acquire) &&
      Mark(guest_va, kKindMask, 0)) {
    g_generation.fetch_add(1, std::memory_order_release);
    return;
  }
  std::unique_lock lock(g_registry_mutex);
  const bool erased = g_registry.erase(guest_va) != 0;
  if (!Mark(guest_va, kKindMask, 0) && erased)
    g_outside.fetch_sub(1, std::memory_order_release);
  g_generation.fetch_add(1, std::memory_order_release);
}

uint64_t Generation() {
  return g_generation.load(std::memory_order_acquire);
}

bool Lookup(u32 guest_va, RecordKind *out_kind) {
  if (const int fast = Fast(guest_va); fast >= 0) {
    if (!(fast & kKindMask))
      return false;
    *out_kind = RecordKind((fast & kKindMask) - 1);
    return true;
  }
  std::shared_lock lock(g_registry_mutex);
  auto it = g_registry.find(guest_va);
  if (it == g_registry.end())
    return false;
  *out_kind = it->second;
  return true;
}

void MarkOwned(u32 guest_va, bool owned) {
  if (!Mark(guest_va, kOwnedBit, owned ? kOwnedBit : 0))
    owned ? g_outside.fetch_add(1, std::memory_order_release) : g_outside.fetch_sub(1, std::memory_order_release);
}

int OwnedFast(u32 guest_va) {
  const int fast = Fast(guest_va);
  return fast < 0 ? -1 : (fast & kOwnedBit) != 0;
}

int OursFast(u32 guest_va) {
  const int fast = Fast(guest_va);
  return fast < 0 ? -1 : fast != 0;
}

}

REXCVAR_DEFINE_BOOL(blur_renut_lean_rwlock, true, "Banjo/Renut",
                    "blur-nx (audit #7/#8, exact): the guest-record registry's lock and the in-place shaders' lock are "
                    "one plain mutex each, not a reader-writer lock (libnx's rwlock: an inner mutex at every lock and "
                    "unlock, condition-variable wakes; 0.5-0.7 % of Blur's Game Master). Their readers are rare (the "
                    "registry is read without a lock, the shaders through a memo). false: std::shared_mutex, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu {
bool LeanRwlockOn() {
  static std::atomic<int8_t> on_latch{0};
  const bool on = ::rex::LatchedFlag(on_latch, [&] { return bool(REXCVAR_GET(blur_renut_lean_rwlock)); });
  return on;
}
}

