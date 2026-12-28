/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <bao.h>
#include <arch/sysregs.h>
#include <asm_defs.h>

#define ENTRY_SIZE (0x80)

#if (CPU_STACK_SIZE <= HYP_TRAP_STACK_HEADROOM) || ((HYP_TRAP_STACK_HEADROOM % SP_ALIGNMENT) != 0)
#error "HYP_TRAP_STACK_HEADROOM must be SP_ALIGNMENT-aligned and smaller than CPU_STACK_SIZE"
#endif

.text 

.macro SAVE_HYP_GPRS

    /*
     * Only entered on strictly non-returning fatal hypervisor aborts, so sp_el0 and tpidr_el0
     * can temporarily hold x0 and x1 while validating CPU state and sp.
     */
    msr sp_el0, x0
    msr tpidr_el0, x1

    mrs x0, tpidr_el2
    cbz x0, hyp_trap_park

#ifdef MEM_PROT_MMU
    /*
     * In boot.S / warm_boot, tpidr_el2 is loaded with virtual BAO_CPU_BASE before SCTLR_EL2.M is
     * enabled. Park immediately if the MMU is still off so we never dereference a VA as a PA.
     */
    mrs x1, sctlr_el2
    tbz x1, #0, hyp_trap_park
#endif /* MEM_PROT_MMU */

#ifdef MEM_PROT_MPU
    /*
     * struct cpu (SEC_HYP_PRIVATE) is always locked in PRENR_EL2, but console UART MMIO
     * (SEC_HYP_GLOBAL) is not. Restore the hypervisor MPU mask in case the fault occurred while
     * guest MPU regions were active in vcpu_arch_entry / VM_EXIT.
     */
    ldr x1, [x0, #CPU_ARCH_PROFILE_MPU_MASK_OFF]
    msr prenr_el2, x1
    isb
#endif /* MEM_PROT_MPU */

    /* Track per-CPU hypervisor trap depth: 0 -> 1 (first), 1 -> 2 (nested), >= 2 (park). */
    ldr w1, [x0, #CPU_HYP_TRAP_DEPTH_OFF]
    cmp w1, #1
    b.hi hyp_trap_park
    add w1, w1, #1
    str w1, [x0, #CPU_HYP_TRAP_DEPTH_OFF]
    cmp w1, #1
    b.ne hyp_trap_nested

    /*
     * Keep the interrupted sp only when it is aligned and lies within
     * [stack_base + HYP_TRAP_STACK_HEADROOM, stack_top]; otherwise reset to stack_top.
     */
    mov x1, sp
    tst x1, #(SP_ALIGNMENT - 1)
    b.ne 1f

    ldr x1, =(CPU_STACK_OFF + HYP_TRAP_STACK_HEADROOM)
    add x0, x0, x1
    mov x1, sp
    sub x1, x1, x0
    ldr x0, =(CPU_STACK_SIZE - HYP_TRAP_STACK_HEADROOM)
    cmp x1, x0
    b.ls 2f

1:
    mrs x0, tpidr_el2
    ldr x1, =(CPU_STACK_OFF + CPU_STACK_SIZE)
    add x0, x0, x1
    mov x1, sp
    mov sp, x0
    b 3f

2:
    mov x1, sp

3:
    sub sp, sp, #(32*8)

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
    stp x30, x1,  [sp, #(8*30)]
    mrs x0, sp_el0
    mrs x1, tpidr_el0
    stp x0, x1,   [sp, #(8*0)]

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

.balign 0x800
.global _hyp_vector_table	
_hyp_vector_table:

/* 
 * EL2 with SP0
 */  
.balign ENTRY_SIZE
curr_el_sp0_sync:        
    b	.
.balign ENTRY_SIZE
curr_el_sp0_irq:  
    b   .
.balign ENTRY_SIZE
curr_el_sp0_fiq:         
    b	.
.balign ENTRY_SIZE
curr_el_sp0_serror:      
    b	.
          

/* 
 * EL2 with SPx
 */  
.balign ENTRY_SIZE  
curr_el_spx_sync:
    b hyp_internal_abort_entry
.balign ENTRY_SIZE
curr_el_spx_irq:
    b hyp_internal_irq_entry
.balign ENTRY_SIZE
curr_el_spx_fiq:
    b hyp_internal_irq_entry
.balign ENTRY_SIZE
curr_el_spx_serror:
    b hyp_internal_abort_entry

/* 
 * Lower EL using AArch64
 */  

.balign ENTRY_SIZE
lower_el_aarch64_sync:
    VM_EXIT
    bl	aborts_sync_handler
    b   vcpu_arch_entry
.balign ENTRY_SIZE
lower_el_aarch64_irq:    
    VM_EXIT
    bl  gic_handle
    b   vcpu_arch_entry
.balign ENTRY_SIZE
lower_el_aarch64_fiq:    
    b	.
.balign ENTRY_SIZE
lower_el_aarch64_serror: 
    b	.          

/* 
 * Lower EL using AArch32
 */  
.balign ENTRY_SIZE   
lower_el_aarch32_sync:   
    b	.
.balign ENTRY_SIZE
lower_el_aarch32_irq:    
    b	.
.balign ENTRY_SIZE
lower_el_aarch32_fiq:    
    b	.
.balign ENTRY_SIZE
lower_el_aarch32_serror: 
    b	.

.balign ENTRY_SIZE

hyp_internal_abort_entry:
    SAVE_HYP_GPRS
    mov x0, sp
    bl aborts_internal_handler
    b hyp_trap_park

hyp_internal_irq_entry:
    SAVE_HYP_GPRS
    mov x0, sp
    bl aborts_internal_irq_handler
    b hyp_trap_park

/*
 * Intentionally resets sp to stack_top for fail-stop nested panic reporting; first-trap stack
 * frames near stack_top may be overwritten because cpu_nested_hyp_trap() does not return or read
 * them.
 */
hyp_trap_nested:
    ldr x1, =(CPU_STACK_OFF + CPU_STACK_SIZE)
    add x0, x0, x1
    mov sp, x0
    mrs x0, elr_el2
    mrs x1, esr_el2
    bl cpu_nested_hyp_trap

hyp_trap_park:
    wfi
    b hyp_trap_park
