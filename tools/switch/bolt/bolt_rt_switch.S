        .text

        .p2align 3
        .globl  __bolt_instr_start
        .type   __bolt_instr_start, %function
__bolt_instr_start:
        adrp    x16, __bolt_start_trampoline
        add     x16, x16, :lo12:__bolt_start_trampoline
        br      x16
        .word   0
__renut_bolt_desc:
        .ascii  "RNBOLTD1"
        .quad   __bolt_instr_locations - __renut_bolt_desc
        .quad   __bolt_num_counters - __renut_bolt_desc
        .quad   __bolt_instr_num_ind_calls - __renut_bolt_desc
        .quad   __bolt_instr_num_ind_targets - __renut_bolt_desc
        .quad   __bolt_instr_num_funcs - __renut_bolt_desc
        .quad   __bolt_ind_call_counter_func_pointer - __renut_bolt_desc
        .quad   __bolt_ind_tailcall_counter_func_pointer - __renut_bolt_desc
        .quad   __bolt_instr_indirect_call - __renut_bolt_desc
        .quad   __bolt_instr_indirect_tailcall - __renut_bolt_desc
        .quad   renut_bolt_ind_table - __renut_bolt_desc
        .quad   renut_bolt_ind_dropped - __renut_bolt_desc
        .quad   renut_bolt_ind_slots - __renut_bolt_desc
        .size   __bolt_instr_start, . - __bolt_instr_start

        .p2align 2
        .globl  __bolt_instr_fini
        .type   __bolt_instr_fini, %function
__bolt_instr_fini:
        adrp    x16, __bolt_fini_trampoline
        add     x16, x16, :lo12:__bolt_fini_trampoline
        br      x16
        .size   __bolt_instr_fini, . - __bolt_instr_fini

.macro  RENUT_SAVE_ALL
        stp     x0, x1, [sp, #-16]!
        stp     x2, x3, [sp, #-16]!
        stp     x4, x5, [sp, #-16]!
        stp     x6, x7, [sp, #-16]!
        stp     x8, x9, [sp, #-16]!
        stp     x10, x11, [sp, #-16]!
        stp     x12, x13, [sp, #-16]!
        stp     x14, x15, [sp, #-16]!
        stp     x16, x17, [sp, #-16]!
        stp     x18, x19, [sp, #-16]!
        stp     x20, x21, [sp, #-16]!
        stp     x22, x23, [sp, #-16]!
        stp     x24, x25, [sp, #-16]!
        stp     x26, x27, [sp, #-16]!
        stp     x28, x29, [sp, #-16]!
        str     x30, [sp, #-16]!
.endm
.macro  RENUT_RESTORE_ALL
        ldr     x30, [sp], #16
        ldp     x28, x29, [sp], #16
        ldp     x26, x27, [sp], #16
        ldp     x24, x25, [sp], #16
        ldp     x22, x23, [sp], #16
        ldp     x20, x21, [sp], #16
        ldp     x18, x19, [sp], #16
        ldp     x16, x17, [sp], #16
        ldp     x14, x15, [sp], #16
        ldp     x12, x13, [sp], #16
        ldp     x10, x11, [sp], #16
        ldp     x8, x9, [sp], #16
        ldp     x6, x7, [sp], #16
        ldp     x4, x5, [sp], #16
        ldp     x2, x3, [sp], #16
        ldp     x0, x1, [sp], #16
.endm

        .p2align 2
        .globl  __bolt_instr_indirect_call
        .type   __bolt_instr_indirect_call, %function
__bolt_instr_indirect_call:
        RENUT_SAVE_ALL
        ldp     x0, x1, [sp, #288]
        bl      renut_bolt_rt_record
        RENUT_RESTORE_ALL
        ret
        .size   __bolt_instr_indirect_call, . - __bolt_instr_indirect_call

        .p2align 2
        .globl  __bolt_instr_indirect_tailcall
        .type   __bolt_instr_indirect_tailcall, %function
__bolt_instr_indirect_tailcall:
        RENUT_SAVE_ALL
        ldp     x0, x1, [sp, #288]
        bl      renut_bolt_rt_record
        RENUT_RESTORE_ALL
        ret
        .size   __bolt_instr_indirect_tailcall, . - __bolt_instr_indirect_tailcall

        .section .note.GNU-stack,"",%progbits
