#pragma once

#include <stddef.h>
#include <switch.h>

#ifdef __cplusplus
extern "C"
#endif
__attribute__((noreturn)) void RexResumeFromException(ThreadExceptionDump* ctx);

_Static_assert(offsetof(ThreadExceptionDump, cpu_gprs) == 16, "gprs moved");
_Static_assert(sizeof(CpuRegister) == 8, "CpuRegister is no longer 8 bytes");
_Static_assert(offsetof(ThreadExceptionDump, fp) == 248, "fp moved");
_Static_assert(offsetof(ThreadExceptionDump, lr) == 256, "lr moved");
_Static_assert(offsetof(ThreadExceptionDump, sp) == 264, "sp moved");
_Static_assert(offsetof(ThreadExceptionDump, pc) == 272, "pc moved");
_Static_assert(offsetof(ThreadExceptionDump, fpu_gprs) == 288, "NEON moved");
_Static_assert(sizeof(FpuRegister) == 16, "FpuRegister is no longer 16 bytes");
_Static_assert(offsetof(ThreadExceptionDump, pstate) == 800, "pstate moved");
_Static_assert(offsetof(ThreadExceptionDump, far) == 816, "far moved");
_Static_assert(sizeof(ThreadExceptionDump) <= 0x340, "the dump no longer fits in the copy");
_Static_assert(offsetof(ThreadExceptionFrameA64, lr) == 72, "lr of the frame moved");
_Static_assert(offsetof(ThreadExceptionFrameA64, sp) == 80, "sp of the frame moved");
_Static_assert(offsetof(ThreadExceptionFrameA64, elr_el1) == 88, "pc of the frame moved");
_Static_assert(offsetof(ThreadExceptionFrameA64, pstate) == 96, "pstate of the frame moved");

__asm__(
    ".text\n"
    ".balign 4\n"
    ".global RexResumeFromException\n"
    ".type RexResumeFromException, %function\n"
    "RexResumeFromException:\n"
    "    ldr  x9,  [x0, #264]\n"
    "    sub  x9,  x9, #0x400\n"
    "    bic  x9,  x9, #0xf\n"
    "    mov  x10, x0\n"
    "    mov  x11, x9\n"
    "    add  x12, x9, #0x340\n"
    "1:  ldp  x13, x14, [x10], #16\n"
    "    stp  x13, x14, [x11], #16\n"
    "    cmp  x11, x12\n"
    "    b.lo 1b\n"
    "    mov  x8,  x9\n"
    "    add  x1,  x8, #288\n"
    "    ldp  q0,  q1,  [x1, #0]\n"
    "    ldp  q2,  q3,  [x1, #32]\n"
    "    ldp  q4,  q5,  [x1, #64]\n"
    "    ldp  q6,  q7,  [x1, #96]\n"
    "    ldp  q8,  q9,  [x1, #128]\n"
    "    ldp  q10, q11, [x1, #160]\n"
    "    ldp  q12, q13, [x1, #192]\n"
    "    ldp  q14, q15, [x1, #224]\n"
    "    ldp  q16, q17, [x1, #256]\n"
    "    ldp  q18, q19, [x1, #288]\n"
    "    ldp  q20, q21, [x1, #320]\n"
    "    ldp  q22, q23, [x1, #352]\n"
    "    ldp  q24, q25, [x1, #384]\n"
    "    ldp  q26, q27, [x1, #416]\n"
    "    ldp  q28, q29, [x1, #448]\n"
    "    ldp  q30, q31, [x1, #480]\n"
    "    ldp  x9,  x10, [x8, #88]\n"
    "    ldp  x11, x12, [x8, #104]\n"
    "    ldp  x13, x14, [x8, #120]\n"
    "    ldp  x15, x16, [x8, #136]\n"
    "    ldp  x17, x18, [x8, #152]\n"
    "    ldp  x19, x20, [x8, #168]\n"
    "    ldp  x21, x22, [x8, #184]\n"
    "    ldp  x23, x24, [x8, #200]\n"
    "    ldp  x25, x26, [x8, #216]\n"
    "    ldp  x27, x28, [x8, #232]\n"
    "    ldr  x29, [x8, #248]\n"
    ".global RexResumeTrap\n"
    "RexResumeTrap:\n"
    "    udf  #0x5245\n"
    ".size RexResumeFromException, .-RexResumeFromException\n");
