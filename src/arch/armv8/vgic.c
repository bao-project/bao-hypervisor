/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <arch/vgic.h>

#if (GIC_VERSION == GICV2)
#include <arch/gicv2.h>
#include <arch/vgicv2.h>
#elif (GIC_VERSION == GICV3)
#include <arch/gicv3.h>
#include <arch/vgicv3.h>
#else
#error "unknown GIV version " GIC_VERSION
#endif

#include <bit.h>
#include <spinlock.h>
#include <cpu.h>
#include <interrupts.h>
#include <vm.h>
#include <platform.h>

enum VGIC_EVENTS { VGIC_UPDATE_ENABLE, VGIC_ROUTE, VGIC_INJECT, VGIC_SET_REG };
extern volatile const size_t VGIC_IPI_ID;

#define GICD_IS_REG(REG, offset)                    \
    (((offset) >= offsetof(struct gicd_hw, REG)) && \
        (offset) < (offsetof(struct gicd_hw, REG) + sizeof(gicd->REG)))
#define GICD_REG_GROUP(REG) ((offsetof(struct gicd_hw, REG) & 0xff80) >> 7)
#define GICD_REG_MASK(ADDR) ((ADDR) & (GIC_VERSION == GICV2 ? 0xfffUL : 0xffffUL))
#define GICD_REG_IND(REG)   (offsetof(struct gicd_hw, REG) & 0x7f)

union vgic_msg_data {
    struct {
        uint16_t vm_id;
        uint16_t vgicr_id;
        uint16_t int_id;
        uint8_t reg;
        uint8_t val;
    };
    uint64_t raw;
};

void vgic_ipi_handler(uint32_t event, uint64_t data);
CPU_MSG_HANDLER(vgic_ipi_handler, VGIC_IPI_ID)

struct vgic_int* vgic_get_int(struct vcpu* vcpu, irqid_t int_id, vcpuid_t vgicr_id)
{
    if (int_id < GIC_CPU_PRIV) {
        struct vcpu* target_vcpu = vgicr_id == vcpu->id ? vcpu : vm_get_vcpu(vcpu->vm, vgicr_id);
        return &target_vcpu->arch.vgic_priv.interrupts[int_id];
    } else if (int_id < vcpu->vm->arch.vgicd.int_num) {
        return &vcpu->vm->arch.vgicd.interrupts[int_id - GIC_CPU_PRIV];
    }

    return NULL;
}

static inline bool vgic_int_is_hw(struct vgic_int* interrupt)
{
    return !(interrupt->id < GIC_MAX_SGIS) && interrupt->hw;
}

static inline ssize_t gich_get_lr(struct vgic_int* interrupt, gic_lr_t* lr)
{
    if (!interrupt->in_lr || interrupt->owner->phys_id != cpu()->id) {
        return -1;
    }

    gic_lr_t lr_val = (gic_lr_t)gich_read_lr(interrupt->lr);
    if (((irqid_t)(GICH_LR_VID(lr_val)) == interrupt->id) && (GICH_LR_STATE(lr_val) != INV)) {
        if (lr != NULL) {
            *lr = lr_val;
        }
        return interrupt->lr;
    }

    return -1;
}

static inline uint8_t vgic_get_state(struct vgic_int* interrupt)
{
    uint8_t state = 0;

    gic_lr_t lr_val = 0;
    if (gich_get_lr(interrupt, &lr_val) >= 0) {
        state = (uint8_t)GICH_LR_STATE(lr_val);
    } else {
        state = interrupt->state;
    }

#if (GIC_VERSION == GICV2)
    if (interrupt->id < GIC_MAX_SGIS && interrupt->sgi.pend) {
        state |= PEND;
    }
#endif

    return state;
}

bool vgic_get_ownership(struct vcpu* vcpu, struct vgic_int* interrupt)
{
    bool ret = false;

    if (interrupt->owner == vcpu) {
        ret = true;
    } else if (interrupt->owner == NULL) {
        interrupt->owner = vcpu;
        ret = true;
    }

    return ret;
}

static bool vgic_owns(struct vcpu* vcpu, struct vgic_int* interrupt)
{
    return interrupt->owner == vcpu;
}

void vgic_yield_ownership(struct vcpu* vcpu, struct vgic_int* interrupt)
{
    if (gic_is_priv(interrupt->id) || !vgic_owns(vcpu, interrupt) || interrupt->in_lr ||
        (vgic_get_state(interrupt) & ACT)) {
        return;
    }

    interrupt->owner = NULL;
}

void vgic_send_sgi_msg(struct vcpu* vcpu, cpumap_t pcpu_mask, irqid_t int_id)
{
    UNUSED_ARG(vcpu);

    union vgic_msg_data data = {
        .vm_id = (uint16_t)cpu()->vcpu->vm->id,
        .int_id = (uint16_t)int_id,
        .val = (uint8_t)cpu()->vcpu->id,
    };
    struct cpu_msg msg = { (uint32_t)VGIC_IPI_ID, VGIC_INJECT, data.raw };

    for (size_t i = 0; i < platform.cpu_num; i++) {
        if (pcpu_mask & (1UL << i)) {
            cpu_send_msg(i, &msg);
        }
    }
}

/**
 * Track an interrupt that could not be placed in an LR so it gets injected
 * when an LR slot becomes available.
 */
static void vgic_add_spilled(struct vcpu* vcpu, struct vgic_int* interrupt)
{
    spin_lock(&vcpu->vm->arch.vgic_spilled_lock);
    if (!interrupt->in_lr && !interrupt->in_spilled) {
        struct list* spilled_list = NULL;
        if (gic_is_priv(interrupt->id)) {
            spilled_list = &vcpu->arch.vgic_spilled;
        } else {
            spilled_list = &vcpu->vm->arch.vgic_spilled;
        }
        list_push(spilled_list, (node_t*)interrupt);
        interrupt->in_spilled = true;
    }

    /**
     * NPIE exists to wake the LR refill when a spilled interrupt that an LR
     * can hold as pending is waiting for a slot, so it is armed based on the
     * interrupt's state rather than on the insertion. A pending and active
     * interrupt does not count: it is not a pending LR for NP purposes and
     * it is delivered once its active state is dropped.
     */
    if (interrupt->in_spilled && (vgic_get_state(interrupt) == PEND)) {
        gich_set_hcr(gich_get_hcr() | GICH_HCR_NPIE_BIT);
    }
    spin_unlock(&vcpu->vm->arch.vgic_spilled_lock);
}

static void vgic_route(struct vcpu* vcpu, struct vgic_int* interrupt)
{
    if (interrupt->state == INV) {
        return;
    }

    /**
     * A disabled interrupt that is still active must be placed in an LR so
     * the guest can EOI it directly, avoiding an unnecessary LRENP maintenance
     * interrupt trap.
     */
    if (!interrupt->enabled && !(interrupt->state & ACT)) {
        return;
    }

    if (vgic_int_vcpu_is_target(vcpu, interrupt)) {
        vgic_add_lr(vcpu, interrupt);
    }

    /**
     * An active interrupt cannot be forwarded to another CPU — ownership
     * cannot be yielded while the interrupt is active, so any IPI would
     * be silently ignored by the recipient.
     */
    bool forwarded = false;
    if (!interrupt->in_lr && !(interrupt->state & ACT) &&
        vgic_int_has_other_target(vcpu, interrupt)) {
        union vgic_msg_data data = {
            .vm_id = (uint16_t)vcpu->vm->id,
            .vgicr_id = (uint16_t)vcpu->id,
            .int_id = (uint16_t)interrupt->id,
        };
        struct cpu_msg msg = { (uint32_t)VGIC_IPI_ID, VGIC_ROUTE, data.raw };
        vgic_yield_ownership(vcpu, interrupt);
        cpumap_t trgtlist = vgic_int_ptarget_mask(vcpu, interrupt) & ~(1UL << vcpu->phys_id);
        for (size_t i = 0; i < platform.cpu_num; i++) {
            if (trgtlist & (1UL << i)) {
                cpu_send_msg(i, &msg);
                forwarded = true;
            }
        }
    }

    if (!interrupt->in_lr && !forwarded) {
        vgic_add_spilled(vcpu, interrupt);
    }
}

static inline void vgic_write_lr(struct vcpu* vcpu, struct vgic_int* interrupt, size_t lr_ind)
{
    irqid_t prev_int_id = vcpu->arch.vgic_priv.curr_lrs[lr_ind];

    if ((prev_int_id != interrupt->id) && !gic_is_priv(prev_int_id)) {
        struct vgic_int* prev_interrupt = vgic_get_int(vcpu, prev_int_id, vcpu->id);
        if (prev_interrupt != NULL) {
            spin_lock(&prev_interrupt->lock);
            if (vgic_owns(vcpu, prev_interrupt) && prev_interrupt->in_lr &&
                (prev_interrupt->lr == lr_ind)) {
                prev_interrupt->in_lr = false;
                vgic_yield_ownership(vcpu, prev_interrupt);
            }
            spin_unlock(&prev_interrupt->lock);
        }
    }

    unsigned state = vgic_get_state(interrupt);

    gic_lr_t lr = ((interrupt->id << GICH_LR_VID_OFF) & GICH_LR_VID_MSK);

#if (GIC_VERSION == GICV2)
    lr |= (((gic_lr_t)interrupt->prio >> 3) << GICH_LR_PRIO_OFF) & GICH_LR_PRIO_MSK;
#else
    lr |= (((gic_lr_t)interrupt->prio << GICH_LR_PRIO_OFF) & GICH_LR_PRIO_MSK) | GICH_LR_GRP_BIT;
#endif

    if (vgic_int_is_hw(interrupt)) {
        lr |= GICH_LR_HW_BIT;
        lr |= ((gic_lr_t)interrupt->id << GICH_LR_PID_OFF) & GICH_LR_PID_MSK;
        if (state == PENDACT) {
            lr |= GICH_LR_STATE_ACT;
        } else {
            lr |= ((gic_lr_t)state << GICH_LR_STATE_OFF) & GICH_LR_STATE_MSK;
        }
    }
#if (GIC_VERSION == GICV2)
    else if (interrupt->id < GIC_MAX_SGIS) {
        if (state & ACT) {
            lr |= (((gic_lr_t)interrupt->sgi.act) << GICH_LR_CPUID_OFF) & GICH_LR_CPUID_MSK;
            lr |= GICH_LR_STATE_ACT;
        } else {
            for (ssize_t i = GIC_MAX_TARGETS - 1; i >= 0; i--) {
                if (interrupt->sgi.pend & (1U << i)) {
                    lr |= (((gic_lr_t)i) << GICH_LR_CPUID_OFF) & GICH_LR_CPUID_MSK;
                    interrupt->sgi.pend &= (uint8_t)(~(1U << i));

                    lr |= GICH_LR_STATE_PND;
                    break;
                }
            }
        }

        if (interrupt->sgi.pend) {
            lr |= GICH_LR_EOI_BIT;
        }

    }
#endif
    else {
        if (!gic_is_priv(interrupt->id) && !vgic_int_is_hw(interrupt)) {
            lr |= GICH_LR_EOI_BIT;
        }

        /**
         * If the interrupt is disabled, strip PEND from the LR so the guest
         * only EOIs the active portion and the interrupt is not re-delivered
         * while disabled. The PEND bit is preserved in interrupt->state so
         * it is restored when the interrupt is re-enabled.
         */
        unsigned lr_state = !interrupt->enabled ? (state & (unsigned)~PEND) : state;
        lr |= ((gic_lr_t)lr_state << GICH_LR_STATE_OFF) & GICH_LR_STATE_MSK;
    }

    interrupt->state = !interrupt->enabled ? (uint8_t)(state & PEND) : (uint8_t)INV;
    interrupt->in_lr = true;
    interrupt->lr = (uint8_t)lr_ind;
    vcpu->arch.vgic_priv.curr_lrs[lr_ind] = interrupt->id;
    gich_write_lr(lr_ind, lr);
}

bool vgic_remove_lr(struct vcpu* vcpu, struct vgic_int* interrupt)
{
    bool ret = false;

    if (!vgic_owns(vcpu, interrupt) || !interrupt->in_lr) {
        return ret;
    }

    gic_lr_t lr_val = 0;
    ssize_t lr_ind = -1;
    if ((lr_ind = gich_get_lr(interrupt, &lr_val)) >= 0) {
        gich_write_lr((size_t)lr_ind, 0);
    }

    interrupt->in_lr = false;

    if (GICH_LR_STATE(lr_val) != INV) {
        interrupt->state = (uint8_t)(GICH_LR_STATE(lr_val) | (interrupt->state & PEND));
#if (GIC_VERSION == GICV2)
        if (interrupt->id < GIC_MAX_SGIS) {
            if (interrupt->state & ACT) {
                interrupt->sgi.act = (uint8_t)GICH_LR_CPUID(lr_val);
            } else if (interrupt->state & PEND) {
                interrupt->sgi.pend |= (uint8_t)(1U << GICH_LR_CPUID(lr_val));
            }
        }
#endif
        uint32_t hcr = gich_get_hcr();
        if ((interrupt->state == PEND) && interrupt->enabled) {
            hcr |= GICH_HCR_NPIE_BIT;
        }
        gich_set_hcr(hcr | GICH_HCR_UIE_BIT);

        ret = true;
    }

    return ret;
}

/* Must be called holding vgic_spilled_lock */
static void vgic_remove_spilled(struct vcpu* vcpu, struct vgic_int* interrupt)
{
    struct list* spilled_list =
        gic_is_priv(interrupt->id) ? &vcpu->arch.vgic_spilled : &vcpu->vm->arch.vgic_spilled;
    list_rm(spilled_list, &interrupt->node);
    interrupt->in_spilled = false;
}

static void vgic_spill_lr(struct vcpu* vcpu, size_t lr_ind)
{
    gic_lr_t lr = (gic_lr_t)gich_read_lr(lr_ind);
    struct vgic_int* spilled_int = vgic_get_int(vcpu, (irqid_t)GICH_LR_VID(lr), vcpu->id);

    if (spilled_int != NULL) {
        spin_lock(&spilled_int->lock);
        vgic_remove_lr(vcpu, spilled_int);
        vgic_add_spilled(vcpu, spilled_int);
        vgic_yield_ownership(vcpu, spilled_int);
        spin_unlock(&spilled_int->lock);
    }
}

bool vgic_add_lr(struct vcpu* vcpu, struct vgic_int* interrupt)
{
    bool ret = false;

    if ((!interrupt->enabled && !(interrupt->state & ACT)) || interrupt->in_lr) {
        return ret;
    }

    ssize_t lr_ind = -1;
    uint64_t elrsr = gich_get_elrsr();
    for (size_t i = 0; i < NUM_LRS; i++) {
        if (bit64_get(elrsr, i)) {
            lr_ind = (ssize_t)i;
            break;
        }
    }

    if (lr_ind < 0) {
        unsigned min_prio_pend = interrupt->prio, min_prio_act = interrupt->prio;
        unsigned min_id_act = interrupt->id, min_id_pend = interrupt->id;
        size_t pend_found = 0;
        ssize_t pend_ind = -1, act_ind = -1;

        for (size_t i = 0; i < NUM_LRS; i++) {
            gic_lr_t lr = (gic_lr_t)gich_read_lr(i);
            irqid_t lr_id = (irqid_t)GICH_LR_VID(lr);
            unsigned lr_prio = (lr & GICH_LR_PRIO_MSK) >> GICH_LR_PRIO_OFF;
            if (GIC_VERSION == GICV2) {
                lr_prio = lr_prio << 3;
            }
            gic_lr_t lr_state = (lr & GICH_LR_STATE_MSK);

            if (lr_state & GICH_LR_STATE_ACT) {
                if (lr_prio > min_prio_act || (lr_prio == min_prio_act && lr_id > min_id_act)) {
                    min_id_act = lr_id;
                    min_prio_act = lr_prio;
                    act_ind = (ssize_t)i;
                }
            } else if (lr_state & GICH_LR_STATE_PND) {
                if (lr_prio > min_prio_pend || (lr_prio == min_prio_pend && lr_id > min_id_pend)) {
                    min_id_pend = lr_id;
                    min_prio_pend = lr_prio;
                    pend_ind = (ssize_t)i;
                }
                pend_found++;
            }
        }

        if (pend_found > 1 && pend_ind >= 0) {
            lr_ind = pend_ind;
        } else {
            lr_ind = act_ind;
        }

        if (lr_ind >= 0) {
            vgic_spill_lr(vcpu, (size_t)lr_ind);
        }
    }

    if (lr_ind >= 0) {
        if (interrupt->in_spilled) {
            spin_lock(&vcpu->vm->arch.vgic_spilled_lock);
            vgic_remove_spilled(vcpu, interrupt);
            spin_unlock(&vcpu->vm->arch.vgic_spilled_lock);
        }
        vgic_write_lr(vcpu, interrupt, (size_t)lr_ind);
        ret = true;
    } else {
        vgic_add_spilled(vcpu, interrupt);
    }

    return ret;
}

#define VGIC_ENABLE_MASK ((GIC_VERSION == GICV2) ? GICD_CTLR_EN_BIT : GICD_CTLR_ENA_BIT)

static inline void vgic_update_enable(struct vcpu* vcpu)
{
    UNUSED_ARG(vcpu);

    if (cpu()->vcpu->vm->arch.vgicd.CTLR & VGIC_ENABLE_MASK) {
        gich_set_hcr(gich_get_hcr() | GICH_HCR_En_BIT);
    } else {
        gich_set_hcr(gich_get_hcr() & ~GICH_HCR_En_BIT);
    }
}

static void vgicd_emul_misc_access(struct emul_access* acc, struct vgic_reg_handler_info* handlers,
    bool gicr_access, cpuid_t vgicr_id)
{
    UNUSED_ARG(handlers);
    UNUSED_ARG(gicr_access);
    UNUSED_ARG(vgicr_id);

    struct vgicd* vgicd = &cpu()->vcpu->vm->arch.vgicd;
    unsigned reg = acc->addr & 0x7F;

    switch (reg) {
        case GICD_REG_IND(CTLR):
            if (acc->write) {
                uint32_t prev_ctrl = vgicd->CTLR;
                vgicd->CTLR = vcpu_readreg(cpu()->vcpu, acc->reg) & VGIC_ENABLE_MASK;
                if (prev_ctrl ^ vgicd->CTLR) {
                    vgic_update_enable(cpu()->vcpu);
                    union vgic_msg_data data = {
                        .vm_id = (uint16_t)cpu()->vcpu->vm->id,
                    };
                    struct cpu_msg msg = { (uint32_t)VGIC_IPI_ID, VGIC_UPDATE_ENABLE, data.raw };
                    vm_msg_broadcast(cpu()->vcpu->vm, &msg);
                }
            } else {
                vcpu_writereg(cpu()->vcpu, acc->reg, vgicd->CTLR | GICD_CTLR_ARE_NS_BIT);
            }
            break;
        case GICD_REG_IND(TYPER):
            if (!acc->write) {
                vcpu_writereg(cpu()->vcpu, acc->reg, vgicd->TYPER);
            }
            break;
        case GICD_REG_IND(IIDR):
            if (!acc->write) {
                vcpu_writereg(cpu()->vcpu, acc->reg, vgicd->IIDR);
            }
            break;
        default:
            vgic_emul_razwi(acc, handlers, gicr_access, vgicr_id);
            break;
    }
}

static void vgicd_emul_pidr_access(struct emul_access* acc, struct vgic_reg_handler_info* handlers,
    bool gicr_access, cpuid_t vgicr_id)
{
    UNUSED_ARG(handlers);
    UNUSED_ARG(gicr_access);
    UNUSED_ARG(vgicr_id);

    if (!acc->write) {
        vcpu_writereg(cpu()->vcpu, acc->reg, gicd->ID[((acc->addr & 0xff) - 0xd0) / 4]);
    }
}

static bool vgic_int_update_enable(struct vcpu* vcpu, struct vgic_int* interrupt, bool enable)
{
    UNUSED_ARG(vcpu);

    if (GIC_VERSION == GICV2 && gic_is_sgi(interrupt->id)) {
        return false;
    }

    if (enable != interrupt->enabled) {
        interrupt->enabled = enable;
        return true;
    } else {
        return false;
    }
}

static void vgic_int_enable_hw(struct vcpu* vcpu, struct vgic_int* interrupt)
{
    UNUSED_ARG(vcpu);

#if (GIC_VERSION != GICV2)
    if (gic_is_priv(interrupt->id)) {
        gicr_set_enable(interrupt->id, interrupt->enabled, interrupt->phys.redist);
    } else {
        gicd_set_enable(interrupt->id, interrupt->enabled);
    }
#else
    gic_set_enable(interrupt->id, interrupt->enabled);
#endif
}

static bool vgic_int_clear_enable(struct vcpu* vcpu, struct vgic_int* interrupt, unsigned long data)
{
    if (!data) {
        return false;
    } else {
        return vgic_int_update_enable(vcpu, interrupt, false);
    }
}

static bool vgic_int_set_enable(struct vcpu* vcpu, struct vgic_int* interrupt, unsigned long data)
{
    UNUSED_ARG(vcpu);

    if (!data) {
        return false;
    } else {
        return vgic_int_update_enable(vcpu, interrupt, true);
    }
}

static unsigned long vgic_int_get_enable(struct vcpu* vcpu, struct vgic_int* interrupt)
{
    UNUSED_ARG(vcpu);

    return (unsigned long)interrupt->enabled;
}

static bool vgic_int_update_pend(struct vcpu* vcpu, struct vgic_int* interrupt, bool pend)
{
    UNUSED_ARG(vcpu);

    if (GIC_VERSION == GICV2 && gic_is_sgi(interrupt->id)) {
        return false;
    }

    if (pend ^ !!(interrupt->state & PEND)) {
        if (pend) {
            interrupt->state |= PEND;
        } else {
            interrupt->state &= (uint8_t)~PEND;
        }
        return true;
    } else {
        return false;
    }
}

static void vgic_int_state_hw(struct vcpu* vcpu, struct vgic_int* interrupt)
{
    UNUSED_ARG(vcpu);

    uint8_t state = interrupt->state == PEND ? ACT : interrupt->state;
    bool pend = (state & PEND) != 0;
    bool act = (state & ACT) != 0;
#if (GIC_VERSION != GICV2)
    if (gic_is_priv(interrupt->id)) {
        gicr_set_act(interrupt->id, act, interrupt->phys.redist);
        gicr_set_pend(interrupt->id, pend, interrupt->phys.redist);
    } else {
        gicd_set_act(interrupt->id, act);
        gicd_set_pend(interrupt->id, pend);
    }
#else
    gicd_set_act(interrupt->id, act);
    gicd_set_pend(interrupt->id, pend);
#endif
}

static bool vgic_int_clear_pend(struct vcpu* vcpu, struct vgic_int* interrupt, unsigned long data)
{
    if (!data) {
        return false;
    } else {
        return vgic_int_update_pend(vcpu, interrupt, false);
    }
}

static bool vgic_int_set_pend(struct vcpu* vcpu, struct vgic_int* interrupt, unsigned long data)
{
    if (!data) {
        return false;
    } else {
        return vgic_int_update_pend(vcpu, interrupt, true);
    }
}

static unsigned long vgic_int_get_pend(struct vcpu* vcpu, struct vgic_int* interrupt)
{
    UNUSED_ARG(vcpu);

    return (interrupt->state & PEND) ? 1 : 0;
}

static bool vgic_int_update_act(struct vcpu* vcpu, struct vgic_int* interrupt, bool act)
{
    UNUSED_ARG(vcpu);

    if (act ^ !!(interrupt->state & ACT)) {
        if (act) {
            interrupt->state |= ACT;
        } else {
            interrupt->state &= (uint8_t)~ACT;
        }
        return true;
    } else {
        return false;
    }
}

static bool vgic_int_clear_act(struct vcpu* vcpu, struct vgic_int* interrupt, unsigned long data)
{
    if (!data) {
        return false;
    } else {
        return vgic_int_update_act(vcpu, interrupt, false);
    }
}

static bool vgic_int_set_act(struct vcpu* vcpu, struct vgic_int* interrupt, unsigned long data)
{
    if (!data) {
        return false;
    } else {
        return vgic_int_update_act(vcpu, interrupt, true);
    }
}

static unsigned long vgic_int_get_act(struct vcpu* vcpu, struct vgic_int* interrupt)
{
    UNUSED_ARG(vcpu);

    return (interrupt->state & ACT) ? 1 : 0;
}

static bool vgic_int_set_cfg(struct vcpu* vcpu, struct vgic_int* interrupt, unsigned long cfg)
{
    UNUSED_ARG(vcpu);
    uint8_t prev_cfg = interrupt->cfg;
    interrupt->cfg = (uint8_t)cfg;
    return prev_cfg != cfg;
}

static unsigned long vgic_int_get_cfg(struct vcpu* vcpu, struct vgic_int* interrupt)
{
    UNUSED_ARG(vcpu);
    return (unsigned long)interrupt->cfg;
}

static void vgic_int_set_cfg_hw(struct vcpu* vcpu, struct vgic_int* interrupt)
{
    UNUSED_ARG(vcpu);
#if (GIC_VERSION != GICV2)
    if (gic_is_priv(interrupt->id)) {
        gicr_set_icfgr(interrupt->id, interrupt->cfg, interrupt->phys.redist);
    } else {
        gicd_set_icfgr(interrupt->id, interrupt->cfg);
    }
#else
    gic_set_icfgr(interrupt->id, interrupt->cfg);
#endif
}

static bool vgic_int_set_prio(struct vcpu* vcpu, struct vgic_int* interrupt, unsigned long prio)
{
    UNUSED_ARG(vcpu);
    uint8_t prev_prio = interrupt->prio;
    interrupt->prio = (uint8_t)(prio & BIT_MASK(8 - GICH_LR_PRIO_LEN, GICH_LR_PRIO_LEN));
    return prev_prio != prio;
}

static unsigned long vgic_int_get_prio(struct vcpu* vcpu, struct vgic_int* interrupt)
{
    UNUSED_ARG(vcpu);
    return (unsigned long)interrupt->prio;
}

static void vgic_int_set_prio_hw(struct vcpu* vcpu, struct vgic_int* interrupt)
{
    UNUSED_ARG(vcpu);
#if (GIC_VERSION != GICV2)
    if (gic_is_priv(interrupt->id)) {
        gicr_set_prio(interrupt->id, interrupt->prio, interrupt->phys.redist);
    } else {
        gicd_set_prio(interrupt->id, interrupt->prio);
    }
#else
    gic_set_prio(interrupt->id, interrupt->prio);
#endif
}

void vgic_emul_razwi(struct emul_access* acc, struct vgic_reg_handler_info* handlers,
    bool gicr_access, cpuid_t vgicr_id)
{
    UNUSED_ARG(handlers);
    UNUSED_ARG(gicr_access);
    UNUSED_ARG(vgicr_id);

    if (!acc->write) {
        vcpu_writereg(cpu()->vcpu, acc->reg, 0);
    }
}

void vgic_int_set_field(struct vgic_reg_handler_info* handlers, struct vcpu* vcpu,
    struct vgic_int* interrupt, unsigned long data, vcpuid_t vgicr_id)
{
    spin_lock(&interrupt->lock);
    if (vgic_get_ownership(vcpu, interrupt)) {
        vgic_remove_lr(vcpu, interrupt);
        if (handlers->update_field(vcpu, interrupt, data) && vgic_int_is_hw(interrupt)) {
            handlers->update_hw(vcpu, interrupt);
        }
        vgic_route(vcpu, interrupt);
        vgic_yield_ownership(vcpu, interrupt);
    } else {
        union vgic_msg_data msg_data = {
            .vm_id = (uint16_t)vcpu->vm->id,
            .vgicr_id = (uint16_t)vgicr_id,
            .int_id = (uint16_t)interrupt->id,
            .reg = (uint8_t)handlers->regid,
            .val = (uint8_t)data,
        };
        struct cpu_msg msg = { (uint32_t)VGIC_IPI_ID, VGIC_SET_REG, msg_data.raw };
        cpu_send_msg(interrupt->owner->phys_id, &msg);
    }
    spin_unlock(&interrupt->lock);
}

/**
 * Applies the side effects of a route change: pulls the interrupt out of the previous target's
 * list registers and re-delivers it according to the current route. The route value itself is
 * updated at the emulation site, so the message forwarded to a remote owner carries no data.
 */
void vgic_int_reroute(struct vcpu* vcpu, struct vgic_int* interrupt)
{
    spin_lock(&interrupt->lock);
    if (vgic_get_ownership(vcpu, interrupt)) {
        vgic_remove_lr(vcpu, interrupt);
        vgic_route(vcpu, interrupt);
        vgic_yield_ownership(vcpu, interrupt);
    } else {
        union vgic_msg_data msg_data = {
            .vm_id = (uint16_t)vcpu->vm->id,
            .int_id = (uint16_t)interrupt->id,
            .reg = (uint8_t)VGIC_IROUTER_ID,
        };
        struct cpu_msg msg = { (uint32_t)VGIC_IPI_ID, VGIC_SET_REG, msg_data.raw };
        cpu_send_msg(interrupt->owner->phys_id, &msg);
    }
    spin_unlock(&interrupt->lock);
}

void vgic_emul_generic_access(struct emul_access* acc, struct vgic_reg_handler_info* handlers,
    bool gicr_access, cpuid_t vgicr_id)
{
    size_t field_width = handlers->field_width;
    size_t first_int = (GICD_REG_MASK(acc->addr) - handlers->regroup_base) * 8 / field_width;
    unsigned long val = acc->write ? vcpu_readreg(cpu()->vcpu, acc->reg) : 0;
    unsigned long mask = (1UL << field_width) - 1;
    bool valid_access = (GIC_VERSION == GICV2) || !(gicr_access ^ gic_is_priv((irqid_t)first_int));

    if (valid_access) {
        for (size_t i = 0; i < ((acc->width * 8) / field_width); i++) {
            struct vgic_int* interrupt =
                vgic_get_int(cpu()->vcpu, (irqid_t)(first_int + i), vgicr_id);
            if (interrupt == NULL) {
                break;
            }
            if (acc->write) {
                unsigned long data = bit_extract(val, i * field_width, field_width);
                vgic_int_set_field(handlers, cpu()->vcpu, interrupt, data, vgicr_id);
            } else {
                val |= (handlers->read_field(cpu()->vcpu, interrupt) & mask) << (i * field_width);
            }
        }
    }

    if (!acc->write) {
        vcpu_writereg(cpu()->vcpu, acc->reg, (unsigned long)val);
    }
}

struct vgic_reg_handler_info isenabler_info = {
    vgic_emul_generic_access,
    0x4,
    VGIC_ISENABLER_ID,
    offsetof(struct gicd_hw, ISENABLER),
    1,
    vgic_int_get_enable,
    vgic_int_set_enable,
    vgic_int_enable_hw,
};

struct vgic_reg_handler_info ispendr_info = {
    vgic_emul_generic_access,
    0x4,
    VGIC_ISPENDR_ID,
    offsetof(struct gicd_hw, ISPENDR),
    1,
    vgic_int_get_pend,
    vgic_int_set_pend,
    vgic_int_state_hw,
};

struct vgic_reg_handler_info isactiver_info = {
    vgic_emul_generic_access,
    0x4,
    VGIC_ISACTIVER_ID,
    offsetof(struct gicd_hw, ISACTIVER),
    1,
    vgic_int_get_act,
    vgic_int_set_act,
    vgic_int_state_hw,
};

struct vgic_reg_handler_info icenabler_info = {
    vgic_emul_generic_access,
    0x4,
    VGIC_ICENABLER_ID,
    offsetof(struct gicd_hw, ICENABLER),
    1,
    vgic_int_get_enable,
    vgic_int_clear_enable,
    vgic_int_enable_hw,
};

struct vgic_reg_handler_info icpendr_info = {
    vgic_emul_generic_access,
    0x4,
    VGIC_ICPENDR_ID,
    offsetof(struct gicd_hw, ICPENDR),
    1,
    vgic_int_get_pend,
    vgic_int_clear_pend,
    vgic_int_state_hw,
};

struct vgic_reg_handler_info icactiver_info = {
    vgic_emul_generic_access,
    0x4,
    VGIC_ICACTIVER_ID,
    offsetof(struct gicd_hw, ICACTIVER),
    1,
    vgic_int_get_act,
    vgic_int_clear_act,
    vgic_int_state_hw,
};

struct vgic_reg_handler_info icfgr_info = {
    vgic_emul_generic_access,
    0x4,
    VGIC_ICFGR_ID,
    offsetof(struct gicd_hw, ICFGR),
    2,
    vgic_int_get_cfg,
    vgic_int_set_cfg,
    vgic_int_set_cfg_hw,
};

struct vgic_reg_handler_info ipriorityr_info = {
    vgic_emul_generic_access,
    0x5,
    VGIC_IPRIORITYR_ID,
    offsetof(struct gicd_hw, IPRIORITYR),
    8,
    vgic_int_get_prio,
    vgic_int_set_prio,
    vgic_int_set_prio_hw,
};

struct vgic_reg_handler_info vgicd_misc_info = {
    vgicd_emul_misc_access,
    0x4,
    0,
    0,
    0,
    NULL,
    NULL,
    NULL,
};

struct vgic_reg_handler_info vgicd_pidr_info = {
    vgicd_emul_pidr_access,
    0x4,
    0,
    0,
    0,
    NULL,
    NULL,
    NULL,
};

struct vgic_reg_handler_info razwi_info = {
    vgic_emul_razwi,
    0x4,
    0,
    0,
    0,
    NULL,
    NULL,
    NULL,
};

__attribute__((weak)) struct vgic_reg_handler_info itargetr_info = {
    vgic_emul_razwi,
    0x5,
    0,
    0,
    0,
    NULL,
    NULL,
    NULL,
};

__attribute__((weak)) struct vgic_reg_handler_info sgir_info = {
    vgic_emul_razwi,
    0x4,
    0,
    0,
    0,
    NULL,
    NULL,
    NULL,
};

__attribute__((weak)) struct vgic_reg_handler_info irouter_info = {
    vgic_emul_razwi,
    0x4,
    0,
    0,
    0,
    NULL,
    NULL,
    NULL,
};

struct vgic_reg_handler_info* reg_handler_info_table[VGIC_REG_HANDLER_ID_NUM] = {
    [VGIC_ISENABLER_ID] = &isenabler_info,
    [VGIC_ISPENDR_ID] = &ispendr_info,
    [VGIC_ISACTIVER_ID] = &isactiver_info,
    [VGIC_ICENABLER_ID] = &icenabler_info,
    [VGIC_ICPENDR_ID] = &icpendr_info,
    [VGIC_ICACTIVER_ID] = &icactiver_info,
    [VGIC_ICFGR_ID] = &icfgr_info,
    [VGIC_IROUTER_ID] = &irouter_info,
    [VGIC_IPRIORITYR_ID] = &ipriorityr_info,
    [VGIC_ITARGETSR_ID] = &itargetr_info,
};

static struct vgic_reg_handler_info* vgic_get_reg_handler_info(enum vgic_reg_handler_info_id id)
{
    if (id < VGIC_REG_HANDLER_ID_NUM) {
        return reg_handler_info_table[id];
    } else {
        return NULL;
    }
}

bool vgic_check_reg_alignment(struct emul_access* acc, struct vgic_reg_handler_info* handlers)
{
    if (!(handlers->alignment & acc->width) || ((acc->addr & (acc->width - 1)) != 0)) {
        return false;
    } else {
        return true;
    }
}

bool vgicd_emul_handler(struct emul_access* acc)
{
    struct vgic_reg_handler_info* handler_info = NULL;
    switch (GICD_REG_MASK(acc->addr) >> 7) {
        case GICD_REG_GROUP(CTLR):
            handler_info = &vgicd_misc_info;
            break;
        case GICD_REG_GROUP(ISENABLER):
            handler_info = &isenabler_info;
            break;
        case GICD_REG_GROUP(ISPENDR):
            handler_info = &ispendr_info;
            break;
        case GICD_REG_GROUP(ISACTIVER):
            handler_info = &isactiver_info;
            break;
        case GICD_REG_GROUP(ICENABLER):
            handler_info = &icenabler_info;
            break;
        case GICD_REG_GROUP(ICPENDR):
            handler_info = &icpendr_info;
            break;
        case GICD_REG_GROUP(ICACTIVER):
            handler_info = &icactiver_info;
            break;
        case GICD_REG_GROUP(SGIR):
            handler_info = &sgir_info;
            break;
        default: {
            size_t acc_off = GICD_REG_MASK(acc->addr);
            if (GICD_IS_REG(IPRIORITYR, acc_off)) {
                handler_info = &ipriorityr_info;
            } else if (GICD_IS_REG(ITARGETSR, acc_off)) {
                handler_info = &itargetr_info;
            } else if (GICD_IS_REG(IROUTER, acc_off)) {
                handler_info = &irouter_info;
            } else if (GICD_IS_REG(ICFGR, acc_off)) {
                handler_info = &icfgr_info;
            } else if (GICD_IS_REG(ID, acc_off)) {
                handler_info = &vgicd_pidr_info;
            } else {
                handler_info = &razwi_info;
            }
        }
    }

    if (vgic_check_reg_alignment(acc, handler_info)) {
        spin_lock(&cpu()->vcpu->vm->arch.vgicd.lock);
        handler_info->reg_access(acc, handler_info, VGIC_NOT_GICR_ACCESS, cpu()->vcpu->id);
        spin_unlock(&cpu()->vcpu->vm->arch.vgicd.lock);
        return true;
    } else {
        return false;
    }
}

void vgic_inject_hw(struct vcpu* vcpu, irqid_t id)
{
    struct vgic_int* interrupt = vgic_get_int(vcpu, id, vcpu->id);
    spin_lock(&interrupt->lock);
    interrupt->owner = vcpu;

    if (interrupt->in_lr) {
        gic_lr_t lr_val;
        if (gich_get_lr(interrupt, &lr_val) >= 0) {
            /*
             * LR entry is still live (Pending or Active). Do not clear it or
             * add another slot with the same pINTID — the guest may already
             * have ACK'd and be handling the interrupt. Clearing only in_lr
             * used to let a second inject create a duplicate HW-linked LR
             * (GICv3 UNPREDICTABLE).
             */
            spin_unlock(&interrupt->lock);
            return;
        }
        /* Guest EOI already invalidated the HW slot; drop the stale flag. */
        interrupt->in_lr = false;
    }

    interrupt->state = PEND;
    vgic_add_lr(vcpu, interrupt);
    spin_unlock(&interrupt->lock);
}

void vgic_inject(struct vcpu* vcpu, irqid_t id, vcpuid_t source)
{
    struct vgic_int* interrupt = vgic_get_int(vcpu, id, vcpu->id);
    if (interrupt != NULL) {
        if (vgic_int_is_hw(interrupt)) {
            vgic_inject_hw(vcpu, id);
        } else if (GIC_VERSION == GICV2 && gic_is_sgi(id)) {
            vgic_inject_sgi(vcpu, interrupt, source);
        } else {
            vgic_int_set_field(&ispendr_info, vcpu, interrupt, true, vcpu->id);
        }
    }
}

void vgic_ipi_handler(uint32_t event, uint64_t data)
{
    union vgic_msg_data msg = { .raw = data };
    uint16_t vm_id = msg.vm_id;
    uint16_t vgicr_id = msg.vgicr_id;
    irqid_t int_id = msg.int_id;
    uint64_t val = msg.val;

    if (vm_id != cpu()->vcpu->vm->id) {
        ERROR("received vgic3 msg target to another vcpu\n");
        // TODO: need to fetch vcpu from other vm if the taget vm for this is not active
    }

    switch (event) {
        case VGIC_UPDATE_ENABLE: {
            vgic_update_enable(cpu()->vcpu);
        } break;

        case VGIC_ROUTE: {
            struct vgic_int* interrupt = vgic_get_int(cpu()->vcpu, int_id, cpu()->vcpu->id);
            if (interrupt != NULL) {
                spin_lock(&interrupt->lock);
                if (vgic_get_ownership(cpu()->vcpu, interrupt)) {
                    if (vgic_int_vcpu_is_target(cpu()->vcpu, interrupt)) {
                        vgic_add_lr(cpu()->vcpu, interrupt);
                    }
                    vgic_yield_ownership(cpu()->vcpu, interrupt);
                }
                spin_unlock(&interrupt->lock);
            }
        } break;

        case VGIC_INJECT: {
            vgic_inject(cpu()->vcpu, int_id, (vcpuid_t)val);
        } break;

        case VGIC_SET_REG: {
            uint64_t reg_id = msg.reg;
            struct vgic_reg_handler_info* handlers = vgic_get_reg_handler_info(reg_id);
            struct vgic_int* interrupt = vgic_get_int(cpu()->vcpu, int_id, vgicr_id);
            if (interrupt != NULL && reg_id == VGIC_IROUTER_ID) {
                vgic_int_reroute(cpu()->vcpu, interrupt);
            } else if (handlers != NULL && interrupt != NULL) {
                vgic_int_set_field(handlers, cpu()->vcpu, interrupt, (unsigned long)val, vgicr_id);
            }
        } break;

        default:
            WARNING("Unknown VGIC IPI event\n");
            break;
    }
}

static inline bool vgic_state_matches(unsigned state, unsigned flags, bool exact)
{
    return exact ? (state == flags) : ((state & flags) != 0U);
}

/**
 * The VM wide spilled list is shared by all vcpus, so a vcpu may only take
 * from it the interrupts it owns or the unowned ones that target it.
 */
static inline bool vgic_spilled_claimable(struct vcpu* vcpu, struct vgic_int* interrupt)
{
    return (interrupt->owner == vcpu) ||
        ((interrupt->owner == NULL) && vgic_int_vcpu_is_target(vcpu, interrupt));
}

/**
 * Must be called holding the vgic_spilled_lock
 */
static inline struct vgic_int* vgic_highest_prio_spilled(struct vcpu* vcpu, unsigned flags,
    bool exact)
{
    struct vgic_int* irq = NULL;
    struct list* spilled_lists[] = {
        &vcpu->arch.vgic_spilled,
        &vcpu->vm->arch.vgic_spilled,
    };
    size_t spilled_list_size = sizeof(spilled_lists) / sizeof(struct list*);
    for (size_t i = 0; i < spilled_list_size; i++) {
        struct list* list = spilled_lists[i];
        list_foreach ((*list), struct vgic_int, temp_irq) {
            if (!vgic_state_matches(vgic_get_state(temp_irq), flags, exact) ||
                !vgic_spilled_claimable(vcpu, temp_irq)) {
                continue;
            }
            bool irq_is_null = irq == NULL;
            uint8_t irq_prio = irq_is_null ? GIC_LOWEST_PRIO : irq->prio;
            irqid_t irq_id = irq_is_null ? GIC_MAX_VALID_INTERRUPTS : irq->id;
            bool is_higher_prio = (temp_irq->prio < irq_prio);
            bool is_same_prio = temp_irq->prio == irq_prio;
            bool is_lower_id = temp_irq->id < irq_id;
            if (is_higher_prio || (is_same_prio && is_lower_id)) {
                irq = temp_irq;
            }
        }
    }
    return irq;
}

/**
 * Spills the active LR with the lowest priority (highest ID on a tie) to free
 * a slot, returning its index, or -1 if no LR holds an active entry. A pending
 * and active LR counts as active, as it does for the NP condition.
 */
static ssize_t vgic_spill_lowest_prio_active_lr(struct vcpu* vcpu)
{
    ssize_t lr_ind = -1;
    unsigned max_prio = 0;
    irqid_t max_id = 0;

    for (size_t i = 0; i < NUM_LRS; i++) {
        gic_lr_t lr = (gic_lr_t)gich_read_lr(i);
        gic_lr_t lr_state = lr & GICH_LR_STATE_MSK;
        unsigned lr_prio = (unsigned)((lr & GICH_LR_PRIO_MSK) >> GICH_LR_PRIO_OFF);
        irqid_t lr_id = (irqid_t)GICH_LR_VID(lr);
        if (((lr_state & GICH_LR_STATE_ACT) != 0U) &&
            ((lr_ind < 0) || (lr_prio > max_prio) || ((lr_prio == max_prio) && (lr_id > max_id)))) {
            lr_ind = (ssize_t)i;
            max_prio = lr_prio;
            max_id = lr_id;
        }
    }

    if (lr_ind >= 0) {
        vgic_spill_lr(vcpu, (size_t)lr_ind);
    }

    return lr_ind;
}

static void vgic_refill_lrs(struct vcpu* vcpu, bool npie)
{
    /**
     * The NP condition is only lifted by an LR in the pending only state, so
     * the first interrupt this refill delivers on its behalf must be pending
     * only. A pending and active one is treated as active.
     */
    bool pend_only = npie;
    bool done = false;
    while (!done) {
        unsigned flags = pend_only ? (unsigned)PEND : (unsigned)(ACT | PEND);
        spin_lock(&vcpu->vm->arch.vgic_spilled_lock);
        struct vgic_int* irq = vgic_highest_prio_spilled(vcpu, flags, pend_only);
        if (irq == NULL) {
            uint32_t hcr = gich_get_hcr();
            gich_set_hcr(hcr & ~(GICH_HCR_NPIE_BIT | GICH_HCR_UIE_BIT));
            spin_unlock(&vcpu->vm->arch.vgic_spilled_lock);
            done = true;
            continue;
        }
        spin_unlock(&vcpu->vm->arch.vgic_spilled_lock);

        uint64_t elrsr = gich_get_elrsr();
        ssize_t lr_ind = bit64_ffs(elrsr & BIT64_MASK(0, NUM_LRS));
        if (lr_ind < 0) {
            /**
             * No free LR. If this refill is here to deliver a pending
             * interrupt (the NP condition means none is resident), a slot
             * must be freed by spilling an active LR: leaving no pending
             * resident would keep the level sensitive NP maintenance
             * asserted forever, never letting the guest run to EOI. The
             * spilled active's EOI is served by the EOICount/LRENP
             * machinery, and the guest's preemption level is unaffected
             * as it is tracked by GICH_APR, not by the LR.
             */
            if (pend_only) {
                lr_ind = vgic_spill_lowest_prio_active_lr(vcpu);
            }
            if (lr_ind < 0) {
                done = true;
                continue;
            }
        }

        /**
         * The candidate was picked without holding its lock, so between the
         * list walk and locking it here it may have left the list or changed
         * state. Revalidate under both locks, taken in the canonical order
         * (interrupt lock first, spilled lock inside), and rescan if it is
         * no longer an eligible candidate.
         */
        spin_lock(&irq->lock);
        spin_lock(&vcpu->vm->arch.vgic_spilled_lock);
        bool eligible = irq->in_spilled &&
            vgic_state_matches(vgic_get_state(irq), flags, pend_only) &&
            vgic_spilled_claimable(vcpu, irq) && vgic_get_ownership(vcpu, irq);
        if (eligible) {
            vgic_remove_spilled(vcpu, irq);
        }
        spin_unlock(&vcpu->vm->arch.vgic_spilled_lock);
        /**
         * Writing the LR may take the previous occupant's interrupt lock, so
         * it must happen after the spilled lock is released to preserve the
         * canonical lock order.
         */
        if (eligible) {
            vgic_write_lr(vcpu, irq, (size_t)lr_ind);
            pend_only = false;
        }
        spin_unlock(&irq->lock);
    }
}

static void vgic_eoir_highest_spilled_active(struct vcpu* vcpu)
{
    bool done = false;

    while (!done) {
        spin_lock(&vcpu->vm->arch.vgic_spilled_lock);
        struct vgic_int* interrupt = vgic_highest_prio_spilled(vcpu, ACT, false);
        spin_unlock(&vcpu->vm->arch.vgic_spilled_lock);

        if (interrupt == NULL) {
            done = true;
        } else {
            /**
             * As in vgic_refill_lrs, the candidate was picked without holding
             * its lock; revalidate it under both locks in the canonical order
             * and rescan if it is no longer an eligible candidate.
             */
            spin_lock(&interrupt->lock);
            spin_lock(&vcpu->vm->arch.vgic_spilled_lock);
            bool eligible = interrupt->in_spilled && ((vgic_get_state(interrupt) & ACT) != 0) &&
                vgic_spilled_claimable(vcpu, interrupt) && vgic_get_ownership(vcpu, interrupt);
            if (eligible) {
                vgic_remove_spilled(vcpu, interrupt);
            }
            spin_unlock(&vcpu->vm->arch.vgic_spilled_lock);
            if (eligible) {
                interrupt->state &= (uint8_t)~ACT;
                if (vgic_int_is_hw(interrupt)) {
                    gic_set_act(interrupt->id, false);
                } else {
                    if (interrupt->state & PEND) {
                        vgic_add_lr(vcpu, interrupt);
                    }
                }
            }
            spin_unlock(&interrupt->lock);
            done = eligible;
        }
    }
}

static void vgic_handle_trapped_eoir(struct vcpu* vcpu)
{
    uint64_t eisr = gich_get_eisr();
    ssize_t lr_ind = bit64_ffs(eisr & BIT64_MASK(0, NUM_LRS));
    while (lr_ind >= 0) {
        gic_lr_t lr_val = (gic_lr_t)gich_read_lr((size_t)lr_ind);
        gich_write_lr((size_t)lr_ind, 0);

        struct vgic_int* interrupt = vgic_get_int(vcpu, (irqid_t)GICH_LR_VID(lr_val), vcpu->id);
        if (interrupt == NULL) {
            continue;
        }

        spin_lock(&interrupt->lock);
        interrupt->in_lr = false;
        if (interrupt->id < GIC_MAX_SGIS) {
            vgic_add_lr(vcpu, interrupt);
        } else {
            vgic_yield_ownership(vcpu, interrupt);
        }
        spin_unlock(&interrupt->lock);
        eisr = gich_get_eisr();
        lr_ind = bit64_ffs(eisr & BIT64_MASK(0, NUM_LRS));
    }
}

void gic_maintenance_handler(irqid_t irq_id)
{
    UNUSED_ARG(irq_id);

    uint32_t misr = gich_get_misr();

    if (misr & GICH_MISR_EOI) {
        vgic_handle_trapped_eoir(cpu()->vcpu);
    }

    if (misr & (GICH_MISR_NP | GICH_MISR_U)) {
        vgic_refill_lrs(cpu()->vcpu, !!(misr & GICH_MISR_NP));
    }

    if (misr & GICH_MISR_LRENP) {
        uint32_t hcr_el2 = gich_get_hcr();
        while (hcr_el2 & GICH_HCR_EOICount_MASK) {
            vgic_eoir_highest_spilled_active(cpu()->vcpu);
            hcr_el2 -= (1U << GICH_HCR_EOICount_OFF);
            gich_set_hcr(hcr_el2);
            hcr_el2 = gich_get_hcr();
        }
    }
}

size_t vgic_get_itln(const struct vgic_dscrp* vgic_dscrp)
{
    /**
     * By default the guest sees the real platforms interrupt line number in the virtual gic.
     * However a user can control this using the interrupt_num in the platform description
     * configuration which be at least the number of ppis and a multiple of 32.
     */

    size_t vtyper_itln = bit32_extract(gicd->TYPER, GICD_TYPER_ITLN_OFF, GICD_TYPER_ITLN_LEN);

    if (vgic_dscrp->interrupt_num > GIC_MAX_PPIS) {
        vtyper_itln =
            (ALIGN(vgic_dscrp->interrupt_num, 32) / 32 - 1) & BIT32_MASK(0, GICD_TYPER_ITLN_LEN);
    }

    return vtyper_itln;
}

void vgic_set_hw(struct vm* vm, irqid_t id)
{
    if (id < GIC_MAX_SGIS) {
        return;
    }

    struct vgic_int* interrupt = NULL;

    if (id < GIC_CPU_PRIV) {
        for (vcpuid_t vcpuid = 0; vcpuid < vm->cpu_num; vcpuid++) {
            interrupt = vgic_get_int(vm_get_vcpu(vm, vcpuid), id, vcpuid);
            if (interrupt != NULL) {
                spin_lock(&interrupt->lock);
                interrupt->hw = true;
                spin_unlock(&interrupt->lock);
            }
        }
    } else {
        /**
         * This assumes this method is called only during VM initlization
         */
        interrupt = vgic_get_int(vm_get_vcpu(vm, 0), id, 0);
        if (interrupt != NULL) {
            spin_lock(&interrupt->lock);
            interrupt->hw = true;
            spin_unlock(&interrupt->lock);
        } else {
            WARNING("trying to link non-existent virtual irq to physical irq\n");
        }
    }
}
