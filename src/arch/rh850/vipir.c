/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <vipir.h>
#include <emul.h>
#include <emul_utils.h>
#include <vm.h>
#include <cpu.h>
#include <ipir.h>
#include <spinlock.h>
#include <types.h>

#define IPIR_GET_CHANN(o)       (((o) & 0xE0) >> 5)
#define IPIR_IS_SELF(o)         ((((o) & 0xF00) >> 11) == 0)
#define IPIR_GET_NON_SELF_PE(o) ((((o) & 0xF00) >> 8) - 8)

#define IPIR_REG_OFFSET_MASK    (0x1f)

extern volatile struct ipir_hw* ipir;

static spinlock_t ipir_lock[PLAT_CPU_NUM][IPIR_NUM_CHANNELS] = { SPINLOCK_INITVAL };

static bool vipir_emul_handler(struct emul_access* acc)
{
    struct vcpu* vcpu = cpu()->vcpu;
    struct vm* vm = vcpu->vm;

    if (acc->width != 1) {
        /* the registers can only be accessed in 8-bit units */
        emul_arch_ignore_access(acc);
        return true;
    }

    volatile uint8_t* tgt_reg = NULL;
    size_t acc_offset = acc->addr - (unsigned long)ipir;
    size_t chan_idx = IPIR_GET_CHANN(acc_offset);
    size_t pe_idx = 0;

    bool self = IPIR_IS_SELF(acc_offset);
    if (self) {
        pe_idx = vcpu->phys_id;
    } else {
        cpuid_t virt_peid = IPIR_GET_NON_SELF_PE(acc_offset);
        if (virt_peid == INVALID_CPUID) {
            ERROR("Access to unassigned PE IPIR\n");
        }
        pe_idx = vm_translate_to_pcpuid(vm, virt_peid);
    }

    /**
     * No such channel or vcpu, or the reserved space between the calling cpu's own channels and
     * the first per-cpu block: a load reads 0, a bit operation finds the bit clear.
     */
    if ((chan_idx >= IPIR_NUM_CHANNELS) || (pe_idx >= PLAT_CPU_NUM) ||
        (self && (acc_offset >= sizeof(ipir->self)))) {
        emul_arch_ignore_access(acc);
        return true;
    }

    switch (acc_offset & IPIR_REG_OFFSET_MASK) {
        case offsetof(struct ipir_chann, IPInEN):
            tgt_reg = &(ipir->pe[pe_idx].chann[chan_idx].IPInEN);
            break;
        case offsetof(struct ipir_chann, IPInFLG):
            tgt_reg = &(ipir->pe[pe_idx].chann[chan_idx].IPInFLG);
            break;
        case offsetof(struct ipir_chann, IPInFCLR):
            tgt_reg = &(ipir->pe[pe_idx].chann[chan_idx].IPInFCLR);
            break;
        case offsetof(struct ipir_chann, IPInREQ):
            tgt_reg = &(ipir->pe[pe_idx].chann[chan_idx].IPInREQ);
            break;
        case offsetof(struct ipir_chann, IPInRCLR):
            tgt_reg = &(ipir->pe[pe_idx].chann[chan_idx].IPInRCLR);
            break;
        default:
            tgt_reg = NULL;
    }

    /* the channel of the hypervisor, or the reserved space between a channel's registers */
    if ((chan_idx == IPI_HYP_IRQ_ID) || (tgt_reg == NULL)) {
        emul_arch_ignore_access(acc);
        return true;
    }

    spin_lock(&ipir_lock[pe_idx][chan_idx]);

    if (emul_arch_is_bwop(&acc->arch)) {
        cpuid_t pcpu = vm_translate_to_pcpuid(vm, acc->arch.bit);
        if (pcpu == INVALID_CPUID) {
            /* a bit for a vcpu the vm does not have reads as clear */
            emul_arch_ignore_access(acc);
        } else {
            acc->arch.bit = (uint8_t)pcpu;
            emul_arch_bwop_emul_acc(&acc->arch, tgt_reg);
        }
    } else if (acc->write) {
        unsigned long val = (uint8_t)vcpu_readreg(vcpu, acc->reg);
        val = (uint8_t)vm_translate_to_pcpu_mask(vm, val, PLAT_CPU_NUM);
        *tgt_reg = (uint8_t)((*tgt_reg & ~vm->cpus) | (val & vm->cpus));
    } else {
        uint8_t val = *tgt_reg;
        val = (uint8_t)vm_translate_to_vcpu_mask(vm, val, PLAT_CPU_NUM);
        vcpu_writereg(vcpu, acc->reg, val);
    }

    spin_unlock(&ipir_lock[pe_idx][chan_idx]);

    return true;
}

void vipir_init(struct vm* vm)
{
    if (cpu()->id == vm->master) {
        vm->arch.ipir_emul = (struct emul_mem){
            .va_base = platform.arch.ipir_addr,
            .size = ALIGN(sizeof(struct ipir_hw), PAGE_SIZE),
            .handler = vipir_emul_handler,
        };
        vm_emul_add_mem(vm, &vm->arch.ipir_emul);

        /* Reserve IPIR channels not used by the hypervisor */
        for (irqid_t i = IPIR_CH0_IRQ_ID; i < (IPIR_CH0_IRQ_ID + IPIR_NUM_CHANNELS); i++) {
            if (i != IPI_HYP_IRQ_ID) {
                if (!interrupts_vm_assign(vm, i)) {
                    ERROR("Failed to reserve VM IPIR channel interrupt\n");
                }
            }
        }
    }
}
