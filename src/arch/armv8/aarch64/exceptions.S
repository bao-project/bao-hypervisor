/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <arch/bao.h>
#include <arch/sysregs.h>
#include <asm_defs.h>

#define ENTRY_SIZE   (0x80)

.text 

#if defined(BAO_RK3588_CPU0_SMOKE_STOP_BEFORE_GIC)
/* One-shot diagnostic, current EL with SP_EL2. The caller must set up PPI 26. */
rk3588_cpu0_timer_irq:
    stp x0, x1, [sp, #-32]!
    stp x2, x3, [sp, #16]
    mrs x0, ICC_IAR1_EL1
    and w1, w0, #0xffffff
    cmp w1, #26
    b.ne 1f
    msr CNTHP_CTL_EL2, xzr
    isb
1:
    cmp w1, #1020
    b.hs 2f
    msr ICC_EOIR1_EL1, x0
    isb
    mrs x2, ICC_CTLR_EL1
    tbz x2, #1, 2f
    msr ICC_DIR_EL1, x0
    isb
2:
    adrp x3, rk3588_cpu0_irq_observed
    add x3, x3, :lo12:rk3588_cpu0_irq_observed
    stlr w1, [x3]
    mrs x2, SPSR_EL2
    orr x2, x2, #0x80
    msr SPSR_EL2, x2
    ldp x2, x3, [sp, #16]
    ldp x0, x1, [sp], #32
    eret

.pushsection .data
.balign 4
.global rk3588_cpu0_irq_observed
rk3588_cpu0_irq_observed:
    .word 0xffffffff
.popsection
#endif

.macro SAVE_HYP_GPRS

    sub sp, sp, 32*8

    stp x0, x1,   [sp, #(8*0)]
    stp x2, x3,   [sp, #(8*2)]
    stp x4, x5,   [sp, #(8*4)]
    stp x6, x7,   [sp, #(8*6)]
    stp x8, x9,   [sp, #(8*8)]
    stp x10, x11, [sp, #(8*10)]
    stp x12, x13, [sp, #(8*12)]
    stp x14, x15, [sp, #(8*14)]
    stp x16, x17, [sp, #(8*16)]
    stp x18, x19, [sp, #(8*18)]
    stp x20, x21, [sp, #(8*20)]
    stp x22, x23, [sp, #(8*22)]
    stp x24, x25, [sp, #(8*24)]
    stp x26, x27, [sp, #(8*26)]
    stp x28, x29, [sp, #(8*28)]
    mov x29, sp 
    add x29, x29, 32*8
    stp x30, x29, [sp, #(8*30)]

.endm

.macro VM_EXIT

    stp x0, x1,   [sp, #(8*0)]
    stp x2, x3,   [sp, #(8*2)]
    stp x4, x5,   [sp, #(8*4)]
    stp x6, x7,   [sp, #(8*6)]
    stp x8, x9,   [sp, #(8*8)]
    stp x10, x11, [sp, #(8*10)]
    stp x12, x13, [sp, #(8*12)]
    stp x14, x15, [sp, #(8*14)]
    stp x16, x17, [sp, #(8*16)]
    stp x18, x19, [sp, #(8*18)]
    stp x20, x21, [sp, #(8*20)]
    stp x22, x23, [sp, #(8*22)]
    stp x24, x25, [sp, #(8*24)]
    stp x26, x27, [sp, #(8*26)]
    stp x28, x29, [sp, #(8*28)]
    str x30,      [sp, #(8*30)]

    mrs x0, ELR_EL2
    mrs x1, SPSR_EL2
    stp x0, x1,   [sp, #(8*31)]

    mrs x0, tpidr_el2
    ldr x1, =(CPU_STACK_OFF + CPU_STACK_SIZE)
    add x0, x0, x1
    mov sp, x0

    #ifdef MEM_PROT_MPU
    mrs x0, tpidr_el2
    ldr x0, [x0, #CPU_ARCH_PROFILE_MPU_MASK_OFF]
    msr prenr_el2, x0
    #endif /* MEM_PROT_MPU */

.endm

.global vcpu_arch_entry
vcpu_arch_entry:
    mrs x0, tpidr_el2

    #ifdef MEM_PROT_MPU
    ldr x1, [x0, #CPU_VCPU_OFF]
    ldr x1, [x1, #VCPU_ARCH_MASK_OFF]

    mov x2, #CPU_ARCH_PROFILE_MPU_LOCKED_OFF
    add x2, x2, x0
    ldr x2, [x2]

    orr x1, x1, x2
    
    msr prenr_el2, x1
    #endif /* MEM_PROT_MPU */

    ldr x0, [x0, #CPU_VCPU_OFF]
    add x0, x0, #VCPU_REGS_OFF
    mov sp, x0

    ldp x0, x1, [sp, #(8*31)]
    msr ELR_EL2, x0
    msr SPSR_EL2, x1

    ldp x0, x1,   [sp, #(8*0)]
    ldp x2, x3,   [sp, #(8*2)]
    ldp x4, x5,   [sp, #(8*4)]
    ldp x6, x7,   [sp, #(8*6)]
    ldp x8, x9,   [sp, #(8*8)]
    ldp x10, x11, [sp, #(8*10)]
    ldp x12, x13, [sp, #(8*12)]
    ldp x14, x15, [sp, #(8*14)]
    ldp x16, x17, [sp, #(8*16)]
    ldp x18, x19, [sp, #(8*18)]
    ldp x20, x21, [sp, #(8*20)]
    ldp x22, x23, [sp, #(8*22)]
    ldp x24, x25, [sp, #(8*24)]
    ldp x26, x27, [sp, #(8*26)]
    ldp x28, x29, [sp, #(8*28)]
    ldr x30,      [sp, #(8*30)]
    
    eret
    b   .

#if defined(BAO_LINUX_EXTERNAL)
/* Full IRQ save/restore is larger than one 128-byte vector slot. Keep it
 * out of the table; the slot itself contains only a branch. */
rk3588_host_irq_entry:
    SAVE_HYP_GPRS
    bl gic_handle
    ldp x0, x1, [sp, #0]
    ldp x2, x3, [sp, #16]
    ldp x4, x5, [sp, #32]
    ldp x6, x7, [sp, #48]
    ldp x8, x9, [sp, #64]
    ldp x10, x11, [sp, #80]
    ldp x12, x13, [sp, #96]
    ldp x14, x15, [sp, #112]
    ldp x16, x17, [sp, #128]
    ldp x18, x19, [sp, #144]
    ldp x20, x21, [sp, #160]
    ldp x22, x23, [sp, #176]
    ldp x24, x25, [sp, #192]
    ldp x26, x27, [sp, #208]
    ldp x28, x29, [sp, #224]
    ldr x30, [sp, #240]
    add sp, sp, #256
    eret
#endif

.balign 0x800
.global _hyp_vector_table
_hyp_vector_table:

/* 
 * EL2 with SP0
 */  
.balign ENTRY_SIZE
.org _hyp_vector_table + 0x000
curr_el_sp0_sync:
#if defined(BAO_RK3588_CPU0_SMOKE_STOP_BEFORE_GIC)
    mov w12, #88 /* X: SP0 sync */
    b rk3588_dbg_el2_exception
#else
    b .
#endif
.balign ENTRY_SIZE
.org _hyp_vector_table + 0x080
curr_el_sp0_irq:
    b   .
.balign ENTRY_SIZE
.org _hyp_vector_table + 0x100
curr_el_sp0_fiq:
    b	.
.balign ENTRY_SIZE
.org _hyp_vector_table + 0x180
curr_el_sp0_serror:
#if defined(BAO_RK3588_CPU0_SMOKE_STOP_BEFORE_GIC)
    mov w12, #90 /* Z: SP0 SError */
    b rk3588_dbg_el2_exception
#else
    b .
#endif
          

/* 
 * EL2 with SPx
 */  
.balign ENTRY_SIZE  
.org _hyp_vector_table + 0x200
curr_el_spx_sync:
#if defined(BAO_RK3588_CPU0_SMOKE_STOP_BEFORE_GIC)
    mov w12, #89 /* Y */
    b rk3588_dbg_el2_exception
#else
    SAVE_HYP_GPRS
    mov x0, sp
    bl internal_abort_handler
    b .
#endif
.balign ENTRY_SIZE
.org _hyp_vector_table + 0x280
curr_el_spx_irq:
#if defined(BAO_RK3588_CPU0_SMOKE_STOP_BEFORE_GIC)
#if defined(BAO_LINUX_EXTERNAL)
    b rk3588_host_irq_entry
#else
    b rk3588_cpu0_timer_irq
#endif
#else
    b	.
#endif
.balign ENTRY_SIZE
.org _hyp_vector_table + 0x300
curr_el_spx_fiq:
    b	.
.balign ENTRY_SIZE
.org _hyp_vector_table + 0x380
curr_el_spx_serror:
#if defined(BAO_RK3588_CPU0_SMOKE_STOP_BEFORE_GIC)
    mov w12, #87 /* W */
    b rk3588_dbg_el2_exception
#else
    SAVE_HYP_GPRS
    mov x0, sp
    bl internal_abort_handler
    b .
#endif

/* 
 * Lower EL using AArch64
 */  

.balign ENTRY_SIZE
.org _hyp_vector_table + 0x400
lower_el_aarch64_sync:
    VM_EXIT
    bl	aborts_sync_handler
    b   vcpu_arch_entry
.balign ENTRY_SIZE
.org _hyp_vector_table + 0x480
lower_el_aarch64_irq:
    VM_EXIT
    bl  gic_handle
    b   vcpu_arch_entry
.balign ENTRY_SIZE
.org _hyp_vector_table + 0x500
lower_el_aarch64_fiq:
    b	.
.balign ENTRY_SIZE
.org _hyp_vector_table + 0x580
lower_el_aarch64_serror:
#if defined(BAO_LINUX_EXTERNAL)
    mov w12, #87
    b rk3588_dbg_el2_exception
#else
    b	.          
#endif

/* 
 * Lower EL using AArch32
 */  
.balign ENTRY_SIZE   
.org _hyp_vector_table + 0x600
lower_el_aarch32_sync:
    b	.
.balign ENTRY_SIZE
.org _hyp_vector_table + 0x680
lower_el_aarch32_irq:
    b	.
.balign ENTRY_SIZE
.org _hyp_vector_table + 0x700
lower_el_aarch32_fiq:
    b	.
.balign ENTRY_SIZE
.org _hyp_vector_table + 0x780
lower_el_aarch32_serror:
    b	.


#if defined(BAO_RK3588_CPU0_SMOKE_STOP_BEFORE_GIC)
/*
 * Early vector table: physical VBAR + physical UART2. Active from the
 * entry point until _enter_vas installs _hyp_vector_table (high VBAR) and
 * executes ISB immediately before removing the low identity map.
 */
.balign 0x800
.global _hyp_vector_table_early
_hyp_vector_table_early:
.balign ENTRY_SIZE
.org _hyp_vector_table_early + 0x000
early_curr_el_sp0_sync:
    mov w12, #88
    b rk3588_dbg_el2_exception_early
.balign ENTRY_SIZE
.org _hyp_vector_table_early + 0x080
early_curr_el_sp0_irq:
    b .
.balign ENTRY_SIZE
.org _hyp_vector_table_early + 0x100
early_curr_el_sp0_fiq:
    b .
.balign ENTRY_SIZE
.org _hyp_vector_table_early + 0x180
early_curr_el_sp0_serror:
    mov w12, #90
    b rk3588_dbg_el2_exception_early
.balign ENTRY_SIZE
.org _hyp_vector_table_early + 0x200
early_curr_el_spx_sync:
    mov w12, #89
    b rk3588_dbg_el2_exception_early
.balign ENTRY_SIZE
.org _hyp_vector_table_early + 0x280
early_curr_el_spx_irq:
    b .
.balign ENTRY_SIZE
.org _hyp_vector_table_early + 0x300
early_curr_el_spx_fiq:
    b .
.balign ENTRY_SIZE
.org _hyp_vector_table_early + 0x380
early_curr_el_spx_serror:
    mov w12, #87
    b rk3588_dbg_el2_exception_early
.balign ENTRY_SIZE
.org _hyp_vector_table_early + 0x400
early_lower_el_aarch64_sync:
    mov w12, #89
    b rk3588_dbg_el2_exception_early
.balign ENTRY_SIZE
.org _hyp_vector_table_early + 0x480
early_lower_el_aarch64_irq:
    b .
.balign ENTRY_SIZE
.org _hyp_vector_table_early + 0x500
early_lower_el_aarch64_fiq:
    b .
.balign ENTRY_SIZE
.org _hyp_vector_table_early + 0x580
early_lower_el_aarch64_serror:
    mov w12, #87
    b rk3588_dbg_el2_exception_early
.balign ENTRY_SIZE
.org _hyp_vector_table_early + 0x600
early_lower_el_aarch32_sync:
    b .
.balign ENTRY_SIZE
.org _hyp_vector_table_early + 0x680
early_lower_el_aarch32_irq:
    b .
.balign ENTRY_SIZE
.org _hyp_vector_table_early + 0x700
early_lower_el_aarch32_fiq:
    b .
.balign ENTRY_SIZE
.org _hyp_vector_table_early + 0x780
early_lower_el_aarch32_serror:
    b .
#endif

.balign ENTRY_SIZE

/* RK3588 AD-C58 CPU0-only early/late EL2 exception diagnostics.
 * Both handlers are stackless and use bounded UART polling. The early
 * vector uses physical UART2 while the low identity map is available. At
 * _enter_vas, the high vector is installed and ISB completes before that
 * low map is removed; the high vector then uses the high-VA UART alias.
 * Neither handler returns or writes persistent state. */
#if defined(BAO_RK3588_CPU0_SMOKE_STOP_BEFORE_GIC)
.macro RK3588_DBG_PUTC
    mov w13, #16384
.Lrk_exc_wait\@:
    ldr w15, [x14, #0x14]
    tst w15, #0x20
    b.ne .Lrk_exc_send\@
    subs w13, w13, #1
    b.ne .Lrk_exc_wait\@
    b .Lrk_exc_done\@
.Lrk_exc_send\@:
    str w12, [x14]
    dsb sy
.Lrk_exc_done\@:
.endm

.macro RK3588_DBG_HEX64 reg
    mov x11, \reg
    mov x17, #60
.Lrk_hex_loop\@:
    lsr x16, x11, x17
    and x16, x16, #0xf
    cmp x16, #10
    add x16, x16, #48
    b.lo .Lrk_digit\@
    add x16, x16, #7
.Lrk_digit\@:
    mov w12, w16
    RK3588_DBG_PUTC
    subs x17, x17, #4
    b.ge .Lrk_hex_loop\@
.endm

.balign 4
rk3588_dbg_el2_exception_early:
    mrs x15, MPIDR_EL1
    and x15,x15,#0xffffff
    cbnz x15,.Lr8_secondary_early_fault
    /* Early physical-UART exception path, before identity map is removed. */
    mrs x8, ESR_EL2
    mrs x9, ELR_EL2
    mrs x10, FAR_EL2
    mov x22, xzr
    msr daifset, #0xf
    movz x14, #0
    movk x14, #0xfeb5, lsl #16
    RK3588_DBG_PUTC
    mov w12, #69 /* E + ESR_EL2 */
    RK3588_DBG_PUTC
    RK3588_DBG_HEX64 x8
    mov w12, #76 /* L + ELR_EL2 */
    RK3588_DBG_PUTC
    RK3588_DBG_HEX64 x9
    mov w12, #70 /* F + FAR_EL2 */
    RK3588_DBG_PUTC
    RK3588_DBG_HEX64 x10
.Lrk_exception_early_halt:
    b rk3588_dbg_recovery

rk3588_dbg_el2_exception:
    mrs x15, MPIDR_EL1
    and x15,x15,#0xffffff
    cbnz x15,.Lr8_secondary_fault
    /* Late high-VA exception path, after _enter_vas switched VBAR. */
    mrs x8, ESR_EL2
    mrs x9, ELR_EL2
    mrs x10, FAR_EL2
    mov x22, xzr
    adr x11, rk3588_debug_fault_instruction
    cmp x9, x11
    b.ne .Lnot_fault_selftest
    adr x22, rk3588_debug_fault_resume
.Lnot_fault_selftest:
    msr daifset, #0xf
    movz x14, #0
    movk x14, #0x35, lsl #16
    movk x14, #0xfd80, lsl #32
    RK3588_DBG_PUTC
    mov w12, #69 /* E + ESR_EL2 */
    RK3588_DBG_PUTC
    RK3588_DBG_HEX64 x8
    mov w12, #76 /* L + ELR_EL2 */
    RK3588_DBG_PUTC
    RK3588_DBG_HEX64 x9
    mov w12, #70 /* F + FAR_EL2 */
    RK3588_DBG_PUTC
    RK3588_DBG_HEX64 x10
.Lrk_exception_halt:
    b rk3588_dbg_recovery

/* Stackless fail-stop monitor. Preserve the fault report; never try to
 * resume arbitrary faulting C code. UART base arrives in x14. SMC uses
 * the same PSCI SYSTEM_RESET function as the existing menu R command. */
.global rk3588_dbg_recovery
#if defined(BAO_LINUX_EXTERNAL)
.global rk3588_debug_irq_stop
rk3588_debug_irq_stop:
    msr daifset, #0xf
    ldr x14, =(BAO_VAS_BASE + 0x350000)
    mov x22, xzr
    b rk3588_dbg_recovery
#endif
rk3588_dbg_recovery:
    mrs x15, MPIDR_EL1
    and x15,x15,#0xffffff
    cbnz x15,.Lr8_secondary_fault
    mov x19, x14
    mov x21, #0
    adr x20, .Lrecovery_banner
    b .Lrecovery_print
.Lrecovery_poll:
    ldr w15, [x14, #0x14]
    tbz w15, #0, .Lrecovery_poll
    ldr w12, [x14]
    and w12, w12, #0xff
    cmp w12, #63
    b.eq .Lrecovery_banner_again
    cmp w12, #77
    b.ne .Lrecovery_not_menu
    cbz x22, .Lrecovery_poll
    msr ELR_EL2, x22
    ldp x19, x20, [sp]
    ldp x21, x22, [sp, #16]
    ldp x23, x24, [sp, #32]
    ldp x25, x26, [sp, #48]
    ldp x27, x28, [sp, #64]
    ldp x29, x30, [sp, #80]
    add sp, sp, #96
    eret
.Lrecovery_not_menu:
    cmp w12, #82
    b.ne .Lrecovery_poll
    adr x20, .Lrecovery_confirm
    mov x21, #1
    b .Lrecovery_print
.Lrecovery_banner_again:
    adr x20, .Lrecovery_banner
    b .Lrecovery_print
.Lrecovery_confirm_poll:
    ldr w15, [x14, #0x14]
    tbz w15, #0, .Lrecovery_confirm_poll
    ldr w12, [x14]
    and w12, w12, #0xff
    cmp w12, #13
    b.eq .Lrecovery_confirm_poll
    cmp w12, #10
    b.eq .Lrecovery_confirm_poll
    cmp w12, #89
    b.ne .Lrecovery_cancel
    dsb sy
    movz x0, #9
    movk x0, #0x8400, lsl #16
    mov x1, xzr
    mov x2, xzr
    mov x3, xzr
    smc #0
    mov x14, x19
    adr x20, .Lrecovery_reset_returned
    mov x21, #0
    b .Lrecovery_print
.Lrecovery_cancel:
    mov x21, #0
    b .Lrecovery_banner_again
.Lrecovery_print:
    ldrb w12, [x20], #1
    cbz w12, .Lrecovery_print_done
    RK3588_DBG_PUTC
    b .Lrecovery_print
.Lrecovery_print_done:
    cbnz x21, .Lrecovery_confirm_poll
    b .Lrecovery_poll
.Lrecovery_banner:
    .asciz "\r\nFAULT_RECOVERY R=REBOOT ?=STATUS M=SELFTEST-RETURN-ONLY\r\n"
.Lrecovery_confirm:
    .asciz "\r\nFAULT_TYPE_Y_TO_REBOOT\r\n"
.Lrecovery_reset_returned:
    .asciz "\r\nFAULT_RESET_RETURNED R=RETRY ?=STATUS\r\n"
.balign 4
.global rk3588_debug_fault_test
rk3588_debug_fault_test:
    stp x19, x20, [sp, #-96]!
    stp x21, x22, [sp, #16]
    stp x23, x24, [sp, #32]
    stp x25, x26, [sp, #48]
    stp x27, x28, [sp, #64]
    stp x29, x30, [sp, #80]
rk3588_debug_fault_instruction:
    brk #0x58
rk3588_debug_fault_resume:
    ret
#endif

.Lr8_secondary_fault:
    msr daifset,#0xf
    adrp x18,r8_state
    add x18,x18,:lo12:r8_state
    add x18,x18,#128
    mrs x8,ESR_EL2
    mrs x9,ELR_EL2
    mrs x10,FAR_EL2
    str x8,[x18,#88]
    str x9,[x18,#96]
    str x10,[x18,#104]
    mov x15,#0x100
    add x18,x18,#8
    stlr x15,[x18]
    dsb sy
.Lr8_secondary_early_fault:
    msr daifset,#0xf
    wfe
    b .Lr8_secondary_early_fault
