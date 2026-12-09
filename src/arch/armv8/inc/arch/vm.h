/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#ifndef __ARCH_VM_H__
#define __ARCH_VM_H__

#include <bao.h>
#include <arch/subarch/vm.h>
#include <arch/vgic.h>
#include <arch/psci.h>
#ifdef MEM_PROT_MMU
#include <arch/smmu.h>
#endif
#include <list.h>

struct arch_vm_platform {
    struct vgic_dscrp {
        paddr_t gicd_addr;
        paddr_t gicc_addr;
        paddr_t gicr_addr;
        size_t interrupt_num;
    } gic;

#ifdef MEM_PROT_MMU
    struct {
        /* SMMUv2 stream-match don't-care bits. SMMUv3 indexes by StreamID. */
#if (SMMU_VERSION != 3)
        streamid_t global_mask;
#endif
        size_t group_num;
        /* A streamID is only unique within a single SMMU instance. The drivers
         * currently assume one SMMU per SoC; multi-SMMU support would add a
         * per-group instance selector here (e.g. an "smmu_idx" field) so each
         * group can target a specific SMMU without breaking this interface. */
        struct smmu_group {
            streamid_t mask;
            streamid_t id;
        }* groups;
    } smmu;
#endif
};

struct vm_arch {
    struct vgicd vgicd;
    vaddr_t vgicr_addr;
    struct list vgic_spilled;
    spinlock_t vgic_spilled_lock;
    struct emul_mem vgicd_emul;
    struct emul_mem vgicr_emul;
    struct emul_reg icc_sgir_emul;
    struct emul_reg icc_sre_emul;
};

struct vcpu_arch {
    unsigned long vmpidr;
    struct vgic_priv vgic_priv;
    struct list vgic_spilled;
    struct psci_ctx psci_ctx;

#ifdef MEM_PROT_MPU
    unsigned long mpu_entry_mask;
#endif
};

struct vcpu* vm_get_vcpu_by_mpidr(struct vm* vm, unsigned long mpidr);
void vcpu_arch_entry(void);

bool vcpu_arch_profile_on(struct vcpu* vcpu);
void vcpu_subarch_reset(struct vcpu* vcpu);
bool vcpu_arch_inject_exception(struct vcpu* vcpu, unsigned long esr, unsigned long far);

void vm_arch_profile_init(struct vm* vm);

static inline void vcpu_arch_inject_hw_irq(struct vcpu* vcpu, irqid_t id)
{
    vgic_inject_hw(vcpu, id);
}

static inline void vcpu_arch_inject_irq(struct vcpu* vcpu, irqid_t id)
{
    vgic_inject(vcpu, id, 0);
}

#endif /* __ARCH_VM_H__ */
