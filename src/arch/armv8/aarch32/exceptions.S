/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <bao.h>
#include <asm_defs.h>
#include <arch/sysregs.h>

#if (CPU_STACK_SIZE <= HYP_TRAP_STACK_HEADROOM) || ((HYP_TRAP_STACK_HEADROOM % SP_ALIGNMENT) != 0)
#error "HYP_TRAP_STACK_HEADROOM must be SP_ALIGNMENT-aligned and smaller than CPU_STACK_SIZE"
#endif

.text


.macro SAVE_ELR_SPSR

    mrs r0, ELR_hyp
    mrs r1, SPSR_hyp
    push {r0, r1}

.endm

.macro LOAD_ELR_SPSR

    pop {r0, r1}
    msr ELR_hyp, r0
    msr SPSR_hyp, r1

.endm

.macro SET_SP

    mrc p15, 4, r0, c13, c0, 2  // Read HTPIDR (CPU base address)
    add r0, r0, #CPU_STACK_OFF
    add r0, r0, #CPU_STACK_SIZE
    mov sp, r0
    
.endm


.macro VM_EXIT

    push {r14}
    sub sp, sp, #4 // we skip sp as this is accessed/updated directly on the banked sp
    push {r0-r12}
    SAVE_ELR_SPSR

#ifdef MEM_PROT_MPU
    mrc p15, 4, r0, c13, c0, 2  // Read HTPIDR (CPU base address)
    ldr r1, =CPU_ARCH_PROFILE_MPU_MASK_OFF
    ldr r0, [r0, r1]
    mcr p15, 4, r0, c6, c1, 1
#endif /* MEM_PROT_MPU */

.endm

.macro VM_ENTRY

    mrc p15, 4, r0, c13, c0, 2  // Read HTPIDR (CPU base address)

#ifdef MEM_PROT_MPU
    ldr r1, =CPU_VCPU_OFF
    ldr r1, [r0, r1]
    ldr r1, [r1, #VCPU_ARCH_MASK_OFF]

    ldr r2, =CPU_ARCH_PROFILE_MPU_LOCKED_OFF
    ldr r2, [r0, r2]

    orr r1, r1, r2
    mcr p15, 4, r1, c6, c1, 1
#endif /* MEM_PROT_MPU */

    ldr r1, =CPU_VCPU_OFF
    ldr r0, [r0, r1]
    add r0, r0, #VCPU_REGS_OFF
    mov sp, r0

    LOAD_ELR_SPSR
    pop {r0-r12}
    add sp, sp, #4 // we skip sp as this is accessed/updated directly on the banked sp
    pop {r14}
    
    eret
    b   .

.endm


.balign 0x20
.global _hyp_vector_table
_hyp_vector_table:
    b	.
    b	hyp_und_handler
    b	hyp_hvc_handler
    b	hyp_fetch_abt_handler
    b	hyp_data_abt_handler
    b	hyp_trap_handler
    b   hyp_irq_handler
    b   hyp_fiq_handler


.global hyp_und_handler
hyp_und_handler:
    b hyp_internal_abort_entry


.global hyp_hvc_handler
hyp_hvc_handler:
    b hyp_internal_abort_entry


.global hyp_fetch_abt_handler
hyp_fetch_abt_handler:
    b hyp_internal_abort_entry


.global hyp_data_abt_handler
hyp_data_abt_handler:
    b hyp_internal_abort_entry


hyp_internal_abort_entry:
    /*
     * Only entered on strictly non-returning fatal hypervisor aborts, so TPIDRURW and TPIDRURO
     * can temporarily hold r0 and r1 while validating CPU state and sp.
     */
    mcr p15, 0, r0, c13, c0, 2
    mcr p15, 0, r1, c13, c0, 3

    mrc p15, 4, r0, c13, c0, 2  // Read HTPIDR (CPU base address)
    cmp r0, #0
    beq hyp_trap_park

#ifdef MEM_PROT_MMU
    /*
     * In boot.S, HTPIDR is loaded with virtual BAO_CPU_BASE before HSCTLR.M is enabled. Park
     * immediately if the MMU is still off so we never dereference a VA as a PA.
     */
    mrc p15, 4, r1, c1, c0, 0   // Read HSCTLR
    tst r1, #SCTLR_M
    beq hyp_trap_park
#endif /* MEM_PROT_MMU */

#ifdef MEM_PROT_MPU
    /*
     * struct cpu (SEC_HYP_PRIVATE) is always locked in HPRENR, but console UART MMIO
     * (SEC_HYP_GLOBAL) is not. Restore the hypervisor MPU mask in case the fault occurred while
     * guest MPU regions were active in VM_ENTRY / VM_EXIT.
     */
    ldr r1, =CPU_ARCH_PROFILE_MPU_MASK_OFF
    ldr r1, [r0, r1]
    mcr p15, 4, r1, c6, c1, 1   // Write HPRENR
    isb
#endif /* MEM_PROT_MPU */

    /* Track per-CPU hypervisor trap depth: 0 -> 1 (first), 1 -> 2 (nested), >= 2 (park). */
    ldr r1, =CPU_HYP_TRAP_DEPTH_OFF
    add r0, r0, r1
    ldr r1, [r0]
    cmp r1, #1
    bhi hyp_trap_park
    add r1, r1, #1
    str r1, [r0]
    cmp r1, #1
    mrc p15, 4, r0, c13, c0, 2  // Restore HTPIDR (CPU base address)
    bne hyp_trap_nested

    /*
     * Keep the interrupted sp only when it is aligned and lies within
     * [stack_base + HYP_TRAP_STACK_HEADROOM, stack_top]; otherwise reset to stack_top.
     */
    tst sp, #(SP_ALIGNMENT - 1)
    bne 1f

    ldr r1, =(CPU_STACK_OFF + HYP_TRAP_STACK_HEADROOM)
    add r0, r0, r1
    sub r1, sp, r0
    ldr r0, =(CPU_STACK_SIZE - HYP_TRAP_STACK_HEADROOM)
    cmp r1, r0
    bls 2f

1:
    mrc p15, 4, r0, c13, c0, 2  // Read HTPIDR (CPU base address)
    ldr r1, =(CPU_STACK_OFF + CPU_STACK_SIZE)
    add r0, r0, r1
    mov r1, sp
    mov sp, r0
    b 3f

2:
    mov r1, sp

3:
    /*
     * Allocate 16 words (64 bytes, 8-byte aligned) matching aborts_internal_handler():
     * gprs[0] = original sp, gprs[1] = lr, gprs[2..14] = r0..r12.
     */
    sub sp, sp, #(16*4)
    str r1, [sp, #0]
    str r14, [sp, #4]
    add r0, sp, #(4*4)
    stmia r0, {r2-r12}
    mrc p15, 0, r0, c13, c0, 2
    mrc p15, 0, r1, c13, c0, 3
    str r0, [sp, #8]
    str r1, [sp, #12]

    mov r0, sp
    bl aborts_internal_handler
    b hyp_trap_park


/*
 * Intentionally resets sp to stack_top for fail-stop nested panic reporting; first-trap stack
 * frames near stack_top may be overwritten because cpu_nested_hyp_trap() does not return or read
 * them.
 */
hyp_trap_nested:
    ldr r1, =(CPU_STACK_OFF + CPU_STACK_SIZE)
    add r0, r0, r1
    mov sp, r0
    mrs r0, ELR_hyp
    mrc p15, 4, r1, c5, c2, 0   // Read HSR
    bl cpu_nested_hyp_trap


hyp_trap_park:
    wfi
    b hyp_trap_park


.global hyp_trap_handler
hyp_trap_handler:
    VM_EXIT
    SET_SP
    bl	aborts_sync_handler
    VM_ENTRY


.global hyp_irq_handler
hyp_irq_handler:
    VM_EXIT
    SET_SP
    bl  gic_handle
    VM_ENTRY


.global hyp_fiq_handler
hyp_fiq_handler:
    b   .


.global vcpu_arch_entry
vcpu_arch_entry:
    VM_ENTRY
