#include <rex/platform.h>

#if REX_PLATFORM_SWITCH && defined(__aarch64__)
__asm__(
    ".pushsection .text.hot.rex_guest_call, \"ax\", %progbits\n"
    ".p2align 4\n"
    ".globl RexGuestCall\n"
    ".type RexGuestCall, %function\n"
    "RexGuestCall:\n"
    "  .cfi_startproc\n"
    "  stp x27, x30, [sp, #-16]!\n"
    "  .cfi_def_cfa_offset 16\n"
    "  .cfi_offset 27, -16\n"
    "  .cfi_offset 30, -8\n"
    "  mov x27, x0\n"
    "  blr x2\n"
    "  ldp x27, x30, [sp], #16\n"
    "  .cfi_restore 30\n"
    "  .cfi_restore 27\n"
    "  .cfi_def_cfa_offset 0\n"
    "  ret\n"
    "  .cfi_endproc\n"
    ".size RexGuestCall, . - RexGuestCall\n"
    ".popsection\n");

#if defined(RENUT_FIXED_CTX_CHECK)
#include <cstdlib>
#include <rex/logging.h>

extern "C" [[noreturn, gnu::cold]] void RexCtxMismatch(const char* function, const void* argument, const void* fixed, const void* caller) {
  extern char __start__[];
  REXLOG_CRITICAL("[fixed ctx] {}: its argument is {}, x27 holds {}; called from +{:#x}", function, argument, fixed,
                  reinterpret_cast<uintptr_t>(caller) - reinterpret_cast<uintptr_t>(__start__));
  rex::FlushLogging();
  std::abort();
}
#endif
#endif
