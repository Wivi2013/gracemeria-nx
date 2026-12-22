#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ppc.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>

REXCVAR_DEFINE_BOOL(renut_branch_thunks, true, "Renut",
                    "Port 688 (prototype-nx): the `b target` thunks listed in app/src/renut_branch_thunks.inc "
                    "(tools/branch_thunks.py) are registered as functions before the game starts, so an indirect call "
                    "to one reaches its target instead of stopping at 'Call to invalid or unregistered function'. "
                    "false: not registered, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if defined(__has_include) && __has_include("renut_branch_thunks.inc")
#define RENUT_HAVE_BRANCH_THUNKS 1
#define RENUT_BRANCH_THUNK(address, target) REX_EXTERN(target);
#include "renut_branch_thunks.inc"
#undef RENUT_BRANCH_THUNK
#endif

namespace renut {

void RegisterBranchThunks() {
#if defined(RENUT_HAVE_BRANCH_THUNKS)
  if (!REXCVAR_GET(renut_branch_thunks))
    return;
  auto* memory = REX_KERNEL_MEMORY();
  if (!memory) {
    REXLOG_WARN("renut_branch_thunks: no guest memory yet, none registered");
    return;
  }
  int registered = 0, failed = 0;
#define RENUT_BRANCH_THUNK(address, target) (memory->SetFunction(address, target) ? ++registered : ++failed);
#include "renut_branch_thunks.inc"
#undef RENUT_BRANCH_THUNK
  if (failed)
    REXLOG_WARN("renut_branch_thunks: {} registered, {} refused", registered, failed);
  else
    REXLOG_INFO("renut_branch_thunks: {} registered", registered);
#endif
}

}
