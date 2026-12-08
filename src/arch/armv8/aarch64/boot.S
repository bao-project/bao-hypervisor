/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <arch/bao.h>
#include <arch/sysregs.h>
#include <asm_defs.h>
#include <config_defs.h>
#include <platform_defs.h>

/*
 * AD-C58 CPU0 EARLY EL2 UART TRACE, PACED, BUILD-ONLY.
 * UART2=0xFEB50000, reg-io-width=4, LSR=offset 0x14, THRE=bit 5.
 * Poll THRE for AT MOST 16384 iterations before each byte, then either
 * write a marker or skip it. No unbounded UART waiting is introduced.
 * x13-x15 are scratch; x0-x12 and x16-x30 are preserved by this macro.
 * Only instrument before MMU translation changes; MMIO still needs a
 * working UART clock/pinmux. Any absence of markers is inconclusive.
 */
.macro RK3588_CPU0_PROGRESS_ASCII code
#if defined(BAO_RK3588_CPU0_SMOKE_STOP_BEFORE_GIC)
    mrs x15, MPIDR_EL1
    and x15, x15, #0xffffff
    cbz x15, .Lrk_uart_core\@
    cmp x15, #0x300
    b.ne .Lr8_trace_skip\@
.Lrk_uart_core\@:
    movz x14, #0
    movk x14, #0xfeb5, lsl #16
    movz w13, #16384
.Lrk_uart_wait\@:
    ldr w15, [x14, #0x14]
    tst w15, #0x20
    b.ne .Lrk_uart_tx\@
    subs w13, w13, #1
    b.ne .Lrk_uart_wait\@
    b .Lrk_uart_end\@
.Lrk_uart_tx\@:
    mrs x15, MPIDR_EL1
    tst x15, #0x300
    movz w15, #\code
    b.eq .Lrk_uart_emit\@
    orr w15, w15, #0x20
.Lrk_uart_emit\@:
    str w15, [x14]
    dsb sy
.Lrk_uart_end\@:
.Lr8_trace_skip\@:
#endif
.endm


/* After G/H/I, mark the high-VA handoff and stack/BSS phase via the
 * intentionally temporary UART2 VA alias built by the MMU diagnostic.
 * Only scratch x13/x14/x15; wait bounded to 16384 iterations.
 * No GPIO, no flash, no PSCI and no VM operation is performed. */
.macro RK3588_CPU0_POSTMMU_ASCII code
#if defined(BAO_RK3588_CPU0_SMOKE_STOP_BEFORE_GIC)
    mrs x15, MPIDR_EL1
    and x15, x15, #0xffffff
    cbz x15, .Lrk_post_core\@
    cmp x15, #0x300
    b.ne .Lr8_trace_skip\@
.Lrk_post_core\@:
    ldr x14, =(BAO_VAS_BASE + 0x350000)
    movz w13, #16384
.Lrk_postwait\@:
    ldr w15, [x14, #0x14]
    tst w15, #0x20
    b.ne .Lrk_posttx\@
    subs w13, w13, #1
    b.ne .Lrk_postwait\@
    b .Lrk_postdone\@
.Lrk_posttx\@:
    mrs x15, MPIDR_EL1
    tst x15, #0x300
    movz w15, #\code
    b.eq .Lrk_post_emit\@
    orr w15, w15, #0x20
.Lrk_post_emit\@:
    str w15, [x14]
    dsb sy
.Lrk_postdone\@:
.Lr8_trace_skip\@:
#endif
.endm

.data
.align 3
/**
 * barrier is used to minimal synchronization in boot - other cores wait for bsp to set it.
 */
 .global _boot_barrier
_boot_barrier: .8byte 0

/**
 * The following code MUST be at the base of the image, as this is bao's entry point. Therefore
 * .boot section must also be the first in the linker script. DO NOT implement any code before the
 * _reset_handler in this section.
 */
 .section ".boot", "ax"
.globl _reset_handler
.globl _el2_entry
_el2_entry:
_reset_handler:
    /* U-Boot CONFIG_IRQ=y calls enable_interrupts() before the prompt.
     * Its "go" command does not mask DAIF. Mask Debug, SError, IRQ and FIQ
     * before replacing VBAR_EL2, stacks, or translation state. Keep them
     * masked throughout this pre-GIC CPU0 smoke test. */
    msr daifset, #0xf
    isb

    /* The payload is an EL2 hypervisor. Check CurrentEL before touching
     * EL2-only registers. If U-Boot/firmware entered at another EL, emit L
     * through the still-active physical UART2 and park without changing EL.
     */
    mrs x3, CurrentEL
    cmp x3, #0x8
    b.eq .Lrk_cpu0_entered_el2
    RK3588_CPU0_PROGRESS_ASCII 76 /* L: entry was not at EL2 */
.Lrk_cpu0_wrong_el:
    wfe
    b .Lrk_cpu0_wrong_el

.Lrk_cpu0_entered_el2:
    /* Install the physical vector table before the first MMIO access or
     * MPIDR lookup. Its early exception path uses physical UART2, which is
     * mapped by U-Boot before Bao MMU setup and by Bao's temporary identity
     * map until _enter_vas switches to the high-VA vector table.
     */
#if defined(BAO_RK3588_CPU0_SMOKE_STOP_BEFORE_GIC)
    adr x3, _hyp_vector_table_early
#else
    adr x3, _hyp_vector_table
#endif
    msr VBAR_EL2, x3
    isb
    RK3588_CPU0_PROGRESS_ASCII 65 /* A: EL2 confirmed, VBAR installed, DAIF masked */

	/**
	 * Not following any ABI for registers in this boot code.
	 * The following registers are however reserved to be passed to main
	 * as arguments:
	 * 		x0 -> contains cpu id
	 *		x1 -> contains image base load address
	 * Register x9 is reserved to indicate if the current cpu is master (negated).
	 * Register x1 is reserved to contain the cpu root page table address.
	 */

	mrs  x0, MPIDR_EL1
	adrp x1, _image_start
    bl mpidr_to_cpu_id
    RK3588_CPU0_PROGRESS_ASCII 66 /* B: MPIDR lookup returned; ID range check follows */

	adr x2, img_addr
    str x1, [x2] // store image load address in img_addr

    RK3588_CPU0_PROGRESS_ASCII 67 /* C: MPIDR lookup returned; early vector remains active */

	/**
	 * Linearize cpu id according to the number of clusters and processors per cluster. We are
	 * only considering two levels of affinity.
	 * TODO: this should be done some other way. We shouldn't depend on the platform description
	 * this early in the initialization.
	 */

    /* Sparse table already returned a dense logical CPU ID. */


    /* Validate the linearized ID before cpu_init() can dereference cpu_if().
     * This diagnostic platform enlists only CPU0. If MPIDR lookup failed,
     * print X and park here instead of reaching a NULL cpu()->interface.
     */
    cmp x0, #PLAT_CPU_NUM
    b.lo .Lrk_cpu_id_valid
    RK3588_CPU0_PROGRESS_ASCII 88 /* X: mapped CPU ID is outside this platform */
.Lrk_invalid_cpu_id:
    wfe
    b .Lrk_invalid_cpu_id
.Lrk_cpu_id_valid:

/* Setting x9 should if set !is_cpu_master */
#if defined(CPU_MASTER_FIXED)
   mov x3, CPU_MASTER_FIXED
   cmp x0, x3
   cset x9, ne
   cbnz x9, 1f
#else
/**
 * If the cpu master is not fixed, for setting it, we assume only one cpu is initially activated
 * which later will turn on all the others. Therefore, there is no concurrency when setting
 * CPU_MASTER and no atomic operations are needed.
 */
 .pushsection .data
_master_set:
	.8byte 	0
.popsection
	mov x5, #1
	adr	x3, _master_set
_set_master_cpu:
	ldr w9, [x3]
	cbnz w9, 1f
	str w5, [x3]
#endif
	adr x3, CPU_MASTER
	str x0, [x3]
1:

	/**
	 * TODO: bring the system to a well known state. This includes disabling the MMU (done),
	 * all caches (missing i$), BP and others... and invalidating them.
	 */

	/* boot_clear stack pointer to avoid unaligned SP exceptions during boot */
	mov x3, xzr
	mov sp, x3

	/* Invalidate caches */
	/* Should we also clean ? */
	mov x19, x0
	mov x20, x1
    RK3588_CPU0_PROGRESS_ASCII 68 /* D: before cache maintenance */

	mov x0, #0
	bl	boot_cache_invalidate
	cbnz x9, 1f
	mov x0, #2
	bl	boot_cache_invalidate
1:
	mov x0,	x19
	mov x1,	x20

	dsb sy
	ic iallu
	dsb sy
	isb
    RK3588_CPU0_PROGRESS_ASCII 69 /* E: after caches + I$ invalidation */

	bl boot_arch_profile_init
    RK3588_CPU0_POSTMMU_ASCII 74 /* J: virtual return to common boot.S succeeds */

	mov x3, xzr
	msr CPTR_EL2, x3

	/* set up cpu stack */
	mov x3, SPSel_SP
	msr SPSEL, x3
	mrs x3, tpidr_el2
	ldr x4, =(CPU_STACK_OFF + CPU_STACK_SIZE)
	add x3, x3, x4
	mov SP, x3
    RK3588_CPU0_POSTMMU_ASCII 75 /* K: per-CPU stack pointer initialized */

	/* If this is bsp (cpu 0) boot_clear bss */
	cbnz x9, 1f
	ldr	x16, =_bss_start
	ldr	x17, =_bss_end
	bl	boot_clear

	adr x5, _boot_barrier
	mov x4, #2
	stlr x4, [x5]
    RK3588_CPU0_POSTMMU_ASCII 76 /* L: BSS cleared and boot barrier set */

1:
	/* wait for bsp to finish boot_clearing bss */
	ldr x4, =_boot_barrier
2:
	ldar x5, [x4]
	cmp x5, #2
	b.lt 2b

	isb
    RK3588_CPU0_POSTMMU_ASCII 77 /* M: boot barrier passed, entering C init */

	b init

	/* This point should never be reached */
	b	.

/***** 	Helper functions for boot code. ******/

.global boot_clear
boot_clear:
2:
	cmp	x16, x17
	b.ge 1f
	str	xzr, [x16], #8
	b	2b
1:
	ret

/*
 * Code taken from "Application Note Bare-metal Boot Code for ARMv8-A Processors - Version 1.0"
 *
 * x0 - cache level to be invalidated (0 - dl1$, 1 - il1$, 2 - l2$)
 */
.global boot_cache_invalidate
boot_cache_invalidate:
	msr csselr_el1, x0
	isb
	mrs x4, ccsidr_el1 // read cache size id.
	and x1, x4, #0x7
	add x1, x1, #0x4 // x1 = cache line size.
	ldr x3, =0x7fff
	and x2, x3, x4, lsr #13 // x2 = cache set number – 1.
	ldr x3, =0x3ff
	and x3, x3, x4, lsr #3 // x3 = cache associativity number – 1.
	clz w4, w3 // x4 = way position in the cisw instruction.
	mov x5, #0 // x5 = way counter way_loop.
way_loop:
	mov x6, #0 // x6 = set counter set_loop.
set_loop:
	lsl x7, x5, x4
	orr x7, x0, x7 // set way.
	lsl x8, x6, x1
	orr x7, x7, x8 // set set.
	dc cisw, x7 // clean and invalidate cache line.
	add x6, x6, #1 // increment set counter.
	cmp x6, x2 // last set reached yet?
	ble set_loop // if not, iterate set_loop,
	add x5, x5, #1 // else, next way.
	cmp x5, x3 // last way reached yet?
	ble way_loop // if not, iterate way_loop
	ret

/*
 * Registers
 * x0 - MPIDR_EL1 input / output: [15:8] cluster ID, [7:0] core ID
 * x1 - image base
 * x2 - mpidr_table ptr
 * x3 - cpu_num
 * x4 - iterator
 * x5 - current entry
 * x6 - index in mpidr_table->table[]
 * x7 - original MPIDR (saved for MT bit check)
 * x8 - temporary scratch register
 */
.global mpidr_to_cpu_id
mpidr_to_cpu_id:
    mov x7, x0                        /* save original MPIDR for MT check */
    adr x2, platform
    ldr x2, [x2, PLAT_ARCH_OFF+PLAT_ARCH_MPIDR_TABLE_OFF+PLAT_MPIDR_TABLE_OFF]
    cbz x2, no_table
    /* Relocate pointer */
    ldr x5, =BAO_VAS_BASE
    sub x2, x2, x5
    add x2, x2, x1
    mov x4, x2
    adr x3, platform
    ldr x3, [x3, PLAT_CPUNUM_OFF]
    and x0, x0, #0x00FFFFFF           /* mask MPIDR input once before the loop */
    mov x6, #0
1:  /* table scan */
    ldr x5, [x4]
    and x5, x5, #0x00FFFFFF           /* mask table entry */
    cmp x5, x0
    b.eq found
    /* Increment iterator */
    add x4, x4, #8
    /* Increment index in the table */
    add x6, x6, #1
    /* Loop until the end */
    cmp x6, x3
    b.lt 1b
    /* not found */
    mov x0, #0xff
    ret
found:
    mov x0, x6
    ret
no_table:
    tbz x7, #24, no_mt
    /* MT == 1: Aff2=cluster, Aff1=core */
    ubfx x8, x7, #16, #8
    ubfx x0, x7, #8,  #8
    orr  x0, x0, x8, lsl #8
    ret
no_mt:
    /* MT == 0: Aff1=cluster, Aff0=core */
    ubfx x8, x7, #8, #8
    ubfx x0, x7, #0, #8
    orr  x0, x0, x8, lsl #8
    ret
