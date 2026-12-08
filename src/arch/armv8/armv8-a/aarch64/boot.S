/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <arch/bao.h>
#include <arch/sysregs.h>
#include <arch/page_table.h>
#include <asm_defs.h>
#include <platform_defs.h>

#define PT_LVLS 4

/* Bounded serial marker over explicitly mapped UART2.
 * Requires identity VA 0xfeb50000 (G/H), or the temporary high VA
 * BAO_VAS_BASE+0x350000 (I); preserved registers x0-x12, x16-x30.
 */
.macro RK3588_EL2_MARKER code, addr
#if defined(BAO_RK3588_CPU0_SMOKE_STOP_BEFORE_GIC)
    mrs x15, MPIDR_EL1
    and x15, x15, #0xffffff
    cbnz x15, .Lr8_marker_skip\@
    ldr x14, =\addr
    movz w13, #16384
.Lrk_mark_wait\@:
    ldr w15, [x14, #0x14]
    tst w15, #0x20
    b.ne .Lrk_mark_tx\@
    subs w13, w13, #1
    b.ne .Lrk_mark_wait\@
    b .Lrk_mark_done\@
.Lrk_mark_tx\@:
    movz w15, #\code
    str w15, [x14]
    dsb sy
.Lrk_mark_done\@:
.Lr8_marker_skip\@:
#endif
.endm

.section ".boot", "ax"
.global boot_arch_profile_init
boot_arch_profile_init:

    mov x20, x30
    RK3588_EL2_MARKER 49, 0xfeb50000

	/*
     * Register x18 contains the size of the allocated physical memory between the loadable
	 * sections of the image and the non-loadable.
     */
    ldr x18, =extra_allocated_phys_mem

	/* Disable caches and MMU */
	mrs x3, SCTLR_EL2
	bic x3, x3, #0x7
	dsb sy
	msr SCTLR_EL2, x3
	isb
    RK3588_EL2_MARKER 50, 0xfeb50000

	/* Skip initialy global page tables setup if not bsp (boot cpu) */
	cbnz	x9, wait_for_bsp

	adr	x16, _page_tables_start
	adr	x17, _page_tables_end
	add x16, x16, x18
	add x17, x17, x18
	bl	boot_clear
    RK3588_EL2_MARKER 51, 0xfeb50000

	/* Set temporary flat mapping to switch to VAS. */

	adr x4, root_l1_flat_pt
	add x4, x4, x18
	PTE_INDEX_ASM x5, x1, 1
	/* A level-1 block descriptor requires a 1 GiB-aligned output PA,
	 * even when the receiver image itself is loaded at 0x83800000. */
	bic x6, x1, #0x3fffffff
	add x6, x6, #(PTE_HYP_FLAGS | PTE_SUPERPAGE)
	str x6, [x4, x5]

	/* Set global root mappings for hypervisor image */

	adr x4, root_l1_pt
	add x4, x4, x18
	ldr x5, =(PTE_INDEX(1, BAO_VAS_BASE)*8)
	adr x6, root_l2_pt
	add x6, x6, x18
	add x6, x6, #(PTE_HYP_FLAGS | PTE_TABLE)
	str x6, [x4, x5]

	adr x4, root_l2_pt
	add x4, x4, x18
	ldr x5, =(PTE_INDEX(2, BAO_VAS_BASE)*8)
	adr x6, root_l3_pt
	add x6, x6, x18
	add x6, x6, #(PTE_HYP_FLAGS | PTE_TABLE)
	str x6, [x4, x5]

	adr x4, root_l3_pt
	add x4, x4, x18
	ldr x7, =_image_start
	ldr x8, =_image_load_end
	adr x6, _image_start
	add x6, x6, #(PTE_HYP_FLAGS | PTE_PAGE)
1:
	cmp	x7, x8
	b.ge 2f
	//lsr x5, x7, #(PTE_INDEX_SHIFT(3)-3)
	PTE_INDEX_ASM x5, x7, 3
	str x6, [x4, x5]
	add x6, x6, #PAGE_SIZE
	add x7, x7, #PAGE_SIZE
	b	1b
2:
	ldr x8, =_image_end
	cmp x7, x8
	b.ge 3f
    ldr x6, =_image_noload_start
    ldr x10, =BAO_VAS_BASE
    sub x6, x6, x10
    add x6, x6, x1
	add x6, x6, #(PTE_HYP_FLAGS | PTE_PAGE)
	b 1b
3:
#if defined(BAO_RK3588_CPU0_SMOKE_STOP_BEFORE_GIC)
    /* Diagnostic-only high VA UART2 mirror (2 MiB device block).
     * BAO_VAS_BASE + 0x200000..0x3fffff -> PA 0xfea00000..0xfebfffff
     * so UART2 (0xfeb50000) appears at BAO_VAS_BASE+0x350000.
     */
    adr x11, root_l2_pt
    add x11, x11, x18
    movz x14, #0
    movk x14, #0xfea0, lsl #16
    mov x10, #8                    /* L2 index 1, 8-byte PTE */
    ldr x12, =(PTE_HYP_DEV_FLAGS | PTE_SUPERPAGE)
    orr x12, x12, x14
    str x12, [x11, x10]

#endif
	adr x5, _boot_barrier
	mov x4, #1
	str x4, [x5]
	dsb ish
	sev
	b 	map_cpu

wait_for_bsp:
/* wait fot the bsp to finish up global mappings */
	ldr x4, _boot_barrier
	cmp x4, #1
	b.ge map_cpu
	wfe
	b wait_for_bsp

map_cpu:
	/**
	 *    x3 -> cpu base phys
	 *    x4 -> current pt base phys
	 *    x5 -> pte index
	 *    x6 -> phys addr
	 *    x7 -> virt addr
	 *    x8 -> aux
	 */

	/* get cpu root pt */
    adrp x3, _dmem_phys_beg
	mov x8, #(CPU_SIZE + (PT_SIZE*PT_LVLS))
	madd x3, x0, x8, x3

	mov	x16, x3
	add	x17, x3, x8
	bl	boot_clear

	/* Get pointer to root page table */
	add x4, x3, #CPU_SIZE

	/* map original bootstrap flat mappings */
	PTE_INDEX_ASM x5, x1, 0
	adr x6, root_l1_flat_pt
	add x6, x6, x18
	add x6, x6, #(PTE_HYP_FLAGS | PTE_TABLE)
	str x6, [x4, x5]

#if defined(BAO_RK3588_CPU0_SMOKE_STOP_BEFORE_GIC)
    /* Diagnostic: keep UART2 reachable via an identity-mapped 2 MiB
     * device page after SCTLR_EL2.M becomes 1. Physical 0xfeb50000: L1=3,
     * L2=501 (0x1f5); do not map the rest of the 1 GiB MMIO aperture.
     */
    movz x14, #0
    movk x14, #0xfeb5, lsl #16
    PTE_INDEX_ASM x10, x14, 1
    adr x11, root_l1_flat_pt
    add x11, x11, x18
    adr x12, root_l2_uart_probe_pt
    add x12, x12, x18
    ldr x14, =(PTE_HYP_FLAGS | PTE_TABLE)
    orr x12, x12, x14
    str x12, [x11, x10]
    adr x11, root_l2_uart_probe_pt
    add x11, x11, x18
    movz x14, #0
    movk x14, #0xfea0, lsl #16
    PTE_INDEX_ASM x10, x14, 2
    ldr x12, =(PTE_HYP_DEV_FLAGS | PTE_SUPERPAGE)
    orr x12, x12, x14
    str x12, [x11, x10]

#endif
	ldr x5, =(PTE_INDEX(0, BAO_VAS_BASE)*8)
	adr x6, root_l1_pt
	add x6, x6, x18
	add x6, x6, #(PTE_HYP_FLAGS | PTE_TABLE)
	str x6, [x4, x5]

	ldr x5, =(PTE_INDEX(0, BAO_CPU_BASE)*8)
	add x6, x4, #PT_SIZE
	add x6, x6, #(PTE_HYP_FLAGS | PTE_TABLE)
	str x6, [x4, x5]

	add x4, x4, #PT_SIZE
	ldr x5, =(PTE_INDEX(1, BAO_CPU_BASE)*8)
	add x6, x4, #PT_SIZE
	add x6, x6, #(PTE_HYP_FLAGS | PTE_TABLE)
	str x6, [x4, x5]

	add x4, x4, #PT_SIZE
	ldr x5, =(PTE_INDEX(2, BAO_CPU_BASE)*8)
	add x6, x4, #PT_SIZE
	add x6, x6, #(PTE_HYP_FLAGS | PTE_TABLE)
	str x6, [x4, x5]

	add x4, x4, #PT_SIZE
	ldr x7, =BAO_CPU_BASE
	add x8, x7, #(CPU_SIZE+PT_SIZE)
	mov x6, x3
	add x6, x6, #(PTE_HYP_FLAGS | PTE_TABLE)
1:
	cmp	x7, x8
	b.ge setup_cpu
	PTE_INDEX_ASM x5, x7, 3
	str x6, [x4, x5]
	add x6, x6, #PAGE_SIZE
	add x7, x7, #PAGE_SIZE
	b	1b

setup_cpu:
    RK3588_EL2_MARKER 52, 0xfeb50000

	/**
	 * The operation is purposely commented out.  We are assuming monitor code already enabled smp
	 * coherency.
	 */

	/* setup translation configurations */
	ldr x3, =TCR_EL2_DFLT
    /* EL2 PS must not exceed ID_AA64MMFR0_EL1.PARange. */
    mrs x12, ID_AA64MMFR0_EL1
    and x12, x12, #0xf
    cmp x12, #5
    b.ls .Lrk_ps_supported
    mov x12, #5
.Lrk_ps_supported:
    bic x3, x3, #0x70000
    orr x3, x3, x12, lsl #16
	msr	TCR_EL2, x3

	/* set hypervisor default memory attributes */
	ldr x3, =MAIR_EL2_DFLT
	msr	MAIR_EL2, x3

    /* set cpu thread pointer */
    ldr x3, =BAO_CPU_BASE
    msr tpidr_el2, x3

    adrp x3, _dmem_phys_beg
	mov x8, #(CPU_SIZE + (PT_SIZE*PT_LVLS))
	madd x3, x0, x8, x3
	add x3, x3, #CPU_SIZE
	msr TTBR0_EL2, x3

	/**
	 * TODO: set implementation defined registers such as ACTLR or AMAIR. Maybe define a macro for
	 * this in a implementation oriented directory inside arch.
	 */

	/**
	 * TODO: invalidate caches, TLBs and branch prediction. Need for barriers?
	 */

	ldr x5, =_enter_vas

#if defined(BAO_RK3588_CPU0_SMOKE_STOP_BEFORE_GIC)
    cbnz x0, .Lr8_skip_F_trace
    /* F: EL2 page tables assembled. Bounded UART2 THRE poll before MMU
     * switch; no stack, no permanent wait, may skip if UART is unavailable.
     * x13-x15 are scratch; other register state is unchanged.
     */
    movz x14, #0
    movk x14, #0xfeb5, lsl #16
    movz w13, #16384
.Lrk_uart_F_wait:
    ldr w15, [x14, #0x14]
    tst w15, #0x20
    b.ne .Lrk_uart_F_tx
    subs w13, w13, #1
    b.ne .Lrk_uart_F_wait
    b .Lrk_uart_F_end
.Lrk_uart_F_tx:
    movz w15, #70
    str w15, [x14]
    dsb sy
.Lrk_uart_F_end:
    /* Print hardware PARange nibble as one ASCII digit just after F. */
    mrs x12, ID_AA64MMFR0_EL1
    and w12, w12, #0xf
    add w12, w12, #48
    movz x14, #0
    movk x14, #0xfeb5, lsl #16
    movz w13, #16384
.Lrk_parange_wait:
    ldr w15, [x14, #0x14]
    tst w15, #0x20
    b.ne .Lrk_parange_tx
    subs w13, w13, #1
    b.ne .Lrk_parange_wait
    b .Lrk_parange_done
.Lrk_parange_tx:
    str w12, [x14]
    dsb sy
.Lrk_parange_done:
 .Lr8_skip_F_trace:
#endif
    dsb ishst
	/* Enable MMU and caches */
	ldr x4, =(SCTLR_RES1 | SCTLR_M | SCTLR_C | SCTLR_I)
	msr	SCTLR_EL2, x4

	tlbi	alle2
	dsb	nsh
	isb

    RK3588_EL2_MARKER 71, 0xFEB50000  /* G: MMU enabled, UART2 identity device mapping works */
	br  x5

_enter_vas:
    RK3588_EL2_MARKER 72, 0xFEB50000  /* H: high virtual instruction mapping executes */

	/* Switch from the early physical-UART exception vector to the high-VA
	 * exception vector before removing the temporary identity map. The high
	 * vector handler uses the UART alias mapped in BAO_VAS_BASE.
	 */
	ldr	x3, =_hyp_vector_table
	msr	VBAR_EL2, x3
	isb

	/* Remove temporary mapping - the L1 page holding it leaks */
	ldr x4, =BAO_CPU_BASE
	add x4, x4, #CPU_SIZE
	PTE_INDEX_ASM x5, x1, 0
	str xzr, [x4, x5]

    tlbi	alle2
	dsb	nsh
	isb

    RK3588_EL2_MARKER 73, (BAO_VAS_BASE+0x350000) /* I: identity removed, high VA UART2 persists */

    sub x20, x20, x1
    ldr x3, =_image_start
    add x30, x20, x3
    ret

.global psci_boot_entry
psci_boot_entry:
warm_boot:

	adr	x3, _hyp_vector_table
	msr	VBAR_EL2, x3

	/* save x0 which contains pointer to saved state psci context */
	mov x19, x0
    /* invalidate l1$ */
	mov x0, #0
	bl	boot_cache_invalidate

    /* set cpu thread pointer */
    ldr x3, =BAO_CPU_BASE
    msr tpidr_el2, x3

	/* restore all needed register state */
	ldp x5, x6, [x19, #0]
	msr TCR_EL2, x5
	msr TTBR0_EL2, x6
	ldp x5, x6, [x19, #16]
	msr MAIR_EL2, x5
	msr CPTR_EL2, x6
	ldp x5, x6, [x19, #32]
	msr HCR_EL2, x5
	msr VMPIDR_EL2, x6
	ldp x5, x6, [x19, #48]
	msr VTCR_EL2, x5
	msr VTTBR_EL2, x6
    ldp x0, x5, [x19, #64]   /* wake up reason is the arg of the later psci_wake call */

	/* map original bootstrap flat mappings */
	mrs x3, TTBR0_EL2
	adrp x1, _image_start
	PTE_INDEX_ASM x1, x1, 0
	add x3, x3, x1
	dc civac, x3  //we invalidated l1$, but make sure the pte is not in l2$
	add x5, x5, #(PTE_HYP_FLAGS | PTE_TABLE)
	str x5, [x3]

	/* Install vector table virtual address*/
	ldr	x3, =_hyp_vector_table
	msr	VBAR_EL2, x3

    tlbi	alle2
	dsb	nsh
	isb

	/* Enable MMU and caches */
	ldr x4, =(SCTLR_RES1 | SCTLR_M | SCTLR_C | SCTLR_I)
	msr	SCTLR_EL2, x4

	dsb	nsh
	isb

	ldr x5, =_enter_vas_warm
	br  x5

_enter_vas_warm:
	/* Unmap bootstrat flat mappings */
	ldr x4, =BAO_CPU_BASE
	add x3, x4, #(CPU_STACK_OFF+CPU_STACK_SIZE)

	add x4, x4, #CPU_SIZE
	PTE_INDEX_ASM x5, x1, 0
	str xzr, [x4, x5]
    tlbi	alle2
	dsb	nsh
	isb

    /* Initialize stack pointer */
    mov sp, x3

	bl	psci_wake
	b 	.

