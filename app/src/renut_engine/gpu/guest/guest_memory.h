#pragma once

#include <atomic>

#include <rex/system/kernel_state.h>
#include <rex/types.h>

namespace renut::gpu {

namespace detail {
inline std::atomic<u8 *> g_guest_vbase{nullptr};
inline std::atomic<u8 *> g_guest_pbase{nullptr};
[[gnu::noinline, gnu::cold]] inline void LoadGuestBases() {
  rex::memory::Memory *memory = REX_KERNEL_MEMORY();
  g_guest_vbase.store(memory->virtual_membase(), std::memory_order_relaxed);
  g_guest_pbase.store(memory->physical_membase(), std::memory_order_relaxed);
}
[[gnu::always_inline]] inline u8 *GuestPhysicalBase() {
  u8 *base = g_guest_pbase.load(std::memory_order_relaxed);
  if (!base) [[unlikely]] {
    LoadGuestBases();
    base = g_guest_pbase.load(std::memory_order_relaxed);
  }
  return base;
}
[[gnu::always_inline]] inline u8 *GuestVirtualBase() {
  u8 *base = g_guest_vbase.load(std::memory_order_relaxed);
  if (!base) [[unlikely]] {
    LoadGuestBases();
    base = g_guest_vbase.load(std::memory_order_relaxed);
  }
  return base;
}
}

template <typename T>
[[gnu::always_inline]] inline T *GuestPtr(u32 guest_address) {
  if (!guest_address)
    return nullptr;
#if REX_PLATFORM_WIN32 || (REX_PLATFORM_MAC && defined(__aarch64__))
  return REX_KERNEL_MEMORY()->TranslateVirtual<T *>(guest_address);
#else
  return reinterpret_cast<T *>(detail::GuestVirtualBase() + guest_address);
#endif
}

template <typename T>
[[gnu::always_inline]] inline T *GuestPhysicalPtr(u32 physical_address) {
  return reinterpret_cast<T *>(detail::GuestPhysicalBase() + (physical_address & 0x1FFFFFFF));
}

}
