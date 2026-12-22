#include <rex/platform.h>
#include <rex/thread/atomic.h>

static_assert(REX_PLATFORM_LINUX || REX_PLATFORM_MAC, "This file is POSIX-only");

extern "C" {
unsigned char g_rex_atomic_legacy_barrier = 0;
unsigned char g_rex_guest_cas_seq_cst = 0;
unsigned char g_rex_guest_fence_full = 0;
}
