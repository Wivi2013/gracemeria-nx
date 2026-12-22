#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc.h>

#include <mutex>

REXCVAR_DEFINE_BOOL(banjo_pool_lock, false, "Banjo/Fixes",
                    "Serialize the game's resource-pool reset (sub_823333F0) and its lazy getter "
                    "(sub_82333388): fixes the startup crash 'read of guest 0x24' (double free)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {
std::recursive_mutex& PoolMutex() {
  static std::recursive_mutex m;
  return m;
}
}

REX_EXTERN(__imp__sub_823333F0);
REX_HOOK_RAW(sub_823333F0) {
  if (!REXCVAR_GET(banjo_pool_lock)) {
    __imp__sub_823333F0(ctx, base);
    return;
  }
  std::lock_guard<std::recursive_mutex> lock(PoolMutex());
  __imp__sub_823333F0(ctx, base);
}

REX_EXTERN(__imp__sub_82333388);
REX_HOOK_RAW(sub_82333388) {
  if (!REXCVAR_GET(banjo_pool_lock)) {
    __imp__sub_82333388(ctx, base);
    return;
  }
  std::unique_lock<std::recursive_mutex> lock(PoolMutex(), std::try_to_lock);
  if (!lock.owns_lock()) {
    REXLOG_INFO("[banjo_pool_lock] pool getter (lr {:08X}) waited for a pool reset in progress",
                uint32_t(ctx.lr));
    lock.lock();
  }
  __imp__sub_82333388(ctx, base);
}
