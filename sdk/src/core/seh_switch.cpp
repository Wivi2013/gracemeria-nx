#include <rex/platform.h>

#if REX_PLATFORM_SWITCH

#include <cstdlib>

#include <rex/platform/exceptions.h>
#include <rex/platform/seh.h>

#include <switch.h>

namespace rex::platform {

static thread_local SehThreadState tls_seh_state;
static thread_local bool tls_seh_active = false;

SehThreadState& seh_thread_state() {
  return tls_seh_state;
}

int seh_filter(u32 , void* ) {
  return 0;
}

[[noreturn]] void seh_rethrow() {
  std::abort();
}

void seh_initialize() {
  g_seh_initialized.store(true);
}

bool& seh_active() {
  return tls_seh_active;
}

}

extern "C" bool RexSwitchSehHandleFault(ThreadExceptionDump* ctx) {
  if (!ctx || !rex::platform::seh_active()) {
    return false;
  }

  const uint32_t ec = ctx->esr >> 26;
  const bool failure_of_data = (ec & 0b111110) == 0b100100;
  auto& state = rex::platform::seh_thread_state();
  state.code = failure_of_data ? rex::SehException::ACCESS_VIOLATION
                               : rex::SehException::ILLEGAL_INSTRUCTION;
  state.info[0] = 0;
  state.info[1] = static_cast<uintptr_t>(ctx->far.x);

  return false;
}

#endif
