/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <bao.h>
#include <cpu.h>
#include <vm.h>
#include <mem.h>
#include <platform.h>

__attribute__((used)) static void cpu_defines(void)
{
    DEFINE_SIZE(CPU_SIZE, struct cpu);

    DEFINE_OFFSET(CPU_HYP_TRAP_DEPTH_OFF, struct cpu, hyp_trap_depth);

    DEFINE_OFFSET(CPU_STACK_OFF, struct cpu, stack);
    DEFINE_SIZE(CPU_STACK_SIZE, ((struct cpu*)NULL)->stack);

    DEFINE_OFFSET(CPU_VCPU_OFF, struct cpu, vcpu);

#ifdef MEM_PROT_MPU
    DEFINE_OFFSET(CPU_ARCH_PROFILE_MPU_LOCKED_OFF, struct cpu, arch.profile.mpu.locked_entries);
    DEFINE_OFFSET(CPU_ARCH_PROFILE_MPU_MASK_OFF, struct cpu, arch.profile.mpu.mpu_entry_mask);
#endif /* MEM_PROT_MPU */
}

__attribute__((used)) static void vcpu_defines(void)
{
    DEFINE_SIZE(VCPU_ARCH_SIZE, struct vcpu_arch);
    DEFINE_OFFSET(VCPU_REGS_OFF, struct vcpu, regs);
    DEFINE_OFFSET(VCPU_VM_OFF, struct vcpu, vm);
    DEFINE_SIZE(VCPU_REGS_SIZE, struct arch_regs);

#ifdef MEM_PROT_MPU
    DEFINE_OFFSET(VCPU_ARCH_MASK_OFF, struct vcpu, arch.mpu_entry_mask);
#endif /* MEM_PROT_MPU */
}

__attribute__((used)) static void platform_defines(void)
{
    DEFINE_OFFSET(PLAT_CPUNUM_OFF, struct platform, cpu_num);
    DEFINE_OFFSET(PLAT_ARCH_OFF, struct platform, arch);
    DEFINE_OFFSET(PLAT_ARCH_CLUSTERS_OFF, struct arch_platform, clusters);
    DEFINE_OFFSET(PLAT_ARCH_MPIDR_TABLE_OFF, struct arch_platform, mpidr_table);
    DEFINE_OFFSET(PLAT_CLUSTERS_CORES_NUM_OFF, struct clusters, core_num);
    DEFINE_SIZE(PLAT_CLUSTERS_CORES_NUM_SIZE, ((struct clusters*)NULL)->core_num[0]);
    DEFINE_OFFSET(PLAT_MPIDR_TABLE_OFF, struct mpidr_table, table);
}
