/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <bao.h>
#include <asm_defs.h>
#include <bit.h>
#include <arch/csrs.h>

#define VCPU_XREG_OFFSET(REG) (VCPU_REGS_X_OFF + (REGLEN * ((REG)-1)))

#if (CPU_STACK_SIZE <= HYP_TRAP_STACK_HEADROOM) || ((HYP_TRAP_STACK_HEADROOM % SP_ALIGNMENT) != 0)
#error "HYP_TRAP_STACK_HEADROOM must be SP_ALIGNMENT-aligned and smaller than CPU_STACK_SIZE"
#endif

.text 

.macro VM_EXIT

    csrrw   x31, sscratch, x31
    beqz    x31, hyp_trap_park
    
    STORE   x1,   VCPU_XREG_OFFSET(1)(x31)
    STORE   x2,   VCPU_XREG_OFFSET(2)(x31)
    STORE   x3,   VCPU_XREG_OFFSET(3)(x31)
    STORE   x4,   VCPU_XREG_OFFSET(4)(x31)
    STORE   x5,   VCPU_XREG_OFFSET(5)(x31)
    STORE   x6,   VCPU_XREG_OFFSET(6)(x31)
    STORE   x7,   VCPU_XREG_OFFSET(7)(x31)
    STORE   x8,   VCPU_XREG_OFFSET(8)(x31)
    STORE   x9,   VCPU_XREG_OFFSET(9)(x31)
    STORE   x10, VCPU_XREG_OFFSET(10)(x31)
    STORE   x11, VCPU_XREG_OFFSET(11)(x31)
    STORE   x12, VCPU_XREG_OFFSET(12)(x31)
    STORE   x13, VCPU_XREG_OFFSET(13)(x31)
    STORE   x14, VCPU_XREG_OFFSET(14)(x31)
    STORE   x15, VCPU_XREG_OFFSET(15)(x31)
    STORE   x16, VCPU_XREG_OFFSET(16)(x31)
    STORE   x17, VCPU_XREG_OFFSET(17)(x31)
    STORE   x18, VCPU_XREG_OFFSET(18)(x31)
    STORE   x19, VCPU_XREG_OFFSET(19)(x31)
    STORE   x20, VCPU_XREG_OFFSET(20)(x31)
    STORE   x21, VCPU_XREG_OFFSET(21)(x31)
    STORE   x22, VCPU_XREG_OFFSET(22)(x31)
    STORE   x23, VCPU_XREG_OFFSET(23)(x31)
    STORE   x24, VCPU_XREG_OFFSET(24)(x31)
    STORE   x25, VCPU_XREG_OFFSET(25)(x31)
    STORE   x26, VCPU_XREG_OFFSET(26)(x31)
    STORE   x27, VCPU_XREG_OFFSET(27)(x31)
    STORE   x28, VCPU_XREG_OFFSET(28)(x31)
    STORE   x29, VCPU_XREG_OFFSET(29)(x31)
    STORE   x30, VCPU_XREG_OFFSET(30)(x31)
    
    mv      sp, x31
    csrrw   x31, sscratch, x31
    STORE   x31, VCPU_XREG_OFFSET(31)(sp)

    csrr    t0, sstatus
    STORE   t0, VCPU_REGS_SSTATUS_OFF(sp)
    csrr    t0, sepc
    STORE   t0, VCPU_REGS_SEPC_OFF(sp)
    csrr    t0, CSR_HSTATUS
    STORE   t0, VCPU_REGS_HSTATUS_OFF(sp)

    .option push
    .option norelax
    la      gp, __global_pointer$
    .option pop

    /*
     * Guest traps (HSTATUS.SPV != 0) always switch to the top of the CPU stack.
     * HS-mode traps (HSTATUS.SPV == 0) are always fatal and branch out of the guest path so
     * they never dispatch to interrupts_arch_handle() or return via VM_ENTRY.
     */
    andi    t0, t0, HSTATUS_SPV
    beqz    t0, hyp_trap_hs_entry

    li      sp, BAO_CPU_BASE
    li      t0, (CPU_STACK_OFF + CPU_STACK_SIZE)
    add     sp, sp, t0

.endm



.macro VM_ENTRY

    csrr   x31, sscratch

    LOAD   x1, VCPU_REGS_HSTATUS_OFF(x31)
    csrw   CSR_HSTATUS, x1
    LOAD   x1, VCPU_REGS_SSTATUS_OFF(x31)
    csrw   sstatus, x1
    LOAD   x1, VCPU_REGS_SEPC_OFF(x31)
    csrw   sepc, x1

    LOAD   x1,   VCPU_XREG_OFFSET(1)(x31)
    LOAD   x2,   VCPU_XREG_OFFSET(2)(x31)
    LOAD   x3,   VCPU_XREG_OFFSET(3)(x31)
    LOAD   x4,   VCPU_XREG_OFFSET(4)(x31)
    LOAD   x5,   VCPU_XREG_OFFSET(5)(x31)
    LOAD   x6,   VCPU_XREG_OFFSET(6)(x31)
    LOAD   x7,   VCPU_XREG_OFFSET(7)(x31)
    LOAD   x8,   VCPU_XREG_OFFSET(8)(x31)
    LOAD   x9,   VCPU_XREG_OFFSET(9)(x31)
    LOAD   x10, VCPU_XREG_OFFSET(10)(x31)
    LOAD   x11, VCPU_XREG_OFFSET(11)(x31)
    LOAD   x12, VCPU_XREG_OFFSET(12)(x31)
    LOAD   x13, VCPU_XREG_OFFSET(13)(x31)
    LOAD   x14, VCPU_XREG_OFFSET(14)(x31)
    LOAD   x15, VCPU_XREG_OFFSET(15)(x31)
    LOAD   x16, VCPU_XREG_OFFSET(16)(x31)
    LOAD   x17, VCPU_XREG_OFFSET(17)(x31)
    LOAD   x18, VCPU_XREG_OFFSET(18)(x31)
    LOAD   x19, VCPU_XREG_OFFSET(19)(x31)
    LOAD   x20, VCPU_XREG_OFFSET(20)(x31)
    LOAD   x21, VCPU_XREG_OFFSET(21)(x31)
    LOAD   x22, VCPU_XREG_OFFSET(22)(x31)
    LOAD   x23, VCPU_XREG_OFFSET(23)(x31)
    LOAD   x24, VCPU_XREG_OFFSET(24)(x31)
    LOAD   x25, VCPU_XREG_OFFSET(25)(x31)
    LOAD   x26, VCPU_XREG_OFFSET(26)(x31)
    LOAD   x27, VCPU_XREG_OFFSET(27)(x31)
    LOAD   x28, VCPU_XREG_OFFSET(28)(x31)
    LOAD   x29, VCPU_XREG_OFFSET(29)(x31)
    LOAD   x30, VCPU_XREG_OFFSET(30)(x31) 
    LOAD   x31, VCPU_XREG_OFFSET(31)(x31)  

    sret
    j   .
.endm

.balign 0x4
.global _hyp_trap_vector	
_hyp_trap_vector:
    VM_EXIT
    csrr    t0, scause
    bltz    t0, 1f
    call    sync_exception_handler
    j       2f
1:
    call    interrupts_arch_handle
2:
.global vcpu_arch_entry
vcpu_arch_entry:
    VM_ENTRY

hyp_trap_hs_entry:
    /*
     * Track per-CPU hypervisor trap depth (0 -> 1) and immediately retarget stvec to
     * _hyp_nested_trap_vector so any nested fault bypasses VM_EXIT and sscratch completely
     * (preserving the first trap's saved registers and surviving sscratch corruption).
     */
    li      t0, BAO_CPU_BASE
    li      t2, CPU_HYP_TRAP_DEPTH_OFF
    add     t3, t0, t2
    lw      t1, 0(t3)
    li      t2, 1
    bgtu    t1, t2, hyp_trap_park
    addi    t1, t1, 1
    sw      t1, 0(t3)
    bgtu    t1, t2, _hyp_nested_trap_vector

    la      t1, _hyp_nested_trap_vector
    and     t1, t1, ~STVEC_MODE_MSK
    or      t1, t1, STVEC_MODE_DIRECT
    csrw    stvec, t1

    /*
     * Keep the interrupted sp only when it is aligned and lies within
     * [stack_base + HYP_TRAP_STACK_HEADROOM, stack_top]; otherwise reset to stack_top.
     */
    LOAD    t1, VCPU_XREG_OFFSET(2)(sp)
    andi    t2, t1, (SP_ALIGNMENT - 1)
    bnez    t2, 1f

    li      t2, (CPU_STACK_OFF + HYP_TRAP_STACK_HEADROOM)
    add     t2, t0, t2
    sub     t3, t1, t2
    li      t2, (CPU_STACK_SIZE - HYP_TRAP_STACK_HEADROOM)
    bgtu    t3, t2, 1f

    mv      sp, t1
    j       2f
1:
    li      t1, (CPU_STACK_OFF + CPU_STACK_SIZE)
    add     sp, t0, t1
2:
    call    sync_exception_handler
    j       hyp_trap_park

.balign 0x4
_hyp_nested_trap_vector:
    /*
     * Direct entry for nested HS-mode traps without touching sscratch. Retarget stvec to
     * hyp_trap_park first so a triple fault halts immediately with zero memory accesses.
     */
    la      t0, hyp_trap_park
    and     t0, t0, ~STVEC_MODE_MSK
    or      t0, t0, STVEC_MODE_DIRECT
    csrw    stvec, t0

    .option push
    .option norelax
    la      gp, __global_pointer$
    .option pop

    li      t0, BAO_CPU_BASE
    li      t1, CPU_HYP_TRAP_DEPTH_OFF
    add     t1, t0, t1
    li      t2, 2
    sw      t2, 0(t1)
    /* Intentionally resets sp to stack_top for fail-stop nested panic reporting. */
    li      t1, (CPU_STACK_OFF + CPU_STACK_SIZE)
    add     sp, t0, t1
    csrr    a0, sepc
    csrr    a1, scause
    call    cpu_nested_hyp_trap

.balign 0x4
hyp_trap_park:
    wfi
    j       hyp_trap_park
