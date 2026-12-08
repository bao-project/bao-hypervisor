/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 *
 * Minimal ARM SMMUv3 (IHI 0070) driver for Bao — stage-2-only.
 *
 * See arch/smmuv3.h for the design summary. The driver takes over the live
 * non-secure SMMU that firmware leaves enabled: it installs a linear stream
 * table (every entry aborts until a VM binds it), a command queue, and
 * promotes individual streams to stage-2 translation as VMs bind them.
 * Runtime stage-2 invalidation rides on broadcast TLB maintenance.
 */

#include <arch/smmuv3.h>
#include <arch/spinlock.h>
#include <arch/fences.h>
#include <arch/page_table.h>
#include <platform.h>
#include <config.h>
#include <cpu.h>
#include <mem.h>
#include <string.h>
#include <bit.h>

#define SMMUV3_CMDQ_LOG2SIZE (7) /* 128 entries x 16 B = 2 KiB */

#define SMMUV3_EVENT_LOG2SIZE 7U
#define SMMUV3_EVENT_DWORDS 4U
#define SMMUV3_EVENT_OVERFLOW (1U << 31)

#define SMMUV3_POLL_LIMIT    (1000000)

struct smmuv3_priv {
    volatile struct smmuv3_hw* hw;

    struct smmuv3_ste* st;
    size_t st_log2size;
    size_t st_entries;

    uint64_t* cmdq;
    uint32_t cmdq_prod; /* raw producer counter, modulo 2*size */

    uint64_t* eventq;
    volatile uint32_t* event_prod;
    volatile uint32_t* event_cons_reg;
    uint32_t event_cons;
    bool event_ready;

    bool coherent;
    bool broadcast_tlbi;
    spinlock_t lock;
};

/* Deliberately a single global instance: this driver assumes one SMMU per SoC.
 * A streamID is only unique within a given instance's stream table, so adding
 * multi-SMMU support later means threading a per-group "which SMMU" selector
 * through struct smmu_group (arch/vm.h) down to here. Kept single for now. */

static struct smmuv3_priv smmu;

static void smmuv3_publish(const void* ptr, size_t size)
{
    if (!smmu.coherent) {
        uint64_t ctr;
        __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
        size_t line = 4UL << ((ctr >> 16) & 0xf);
        uintptr_t start = (uintptr_t)ptr;
        for (uintptr_t addr = start & ~(line - 1); addr < start + size; addr += line) {
            __asm__ volatile("dc cvac, %0" :: "r"(addr) : "memory");
        }
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

static void smmuv3_publish_level(struct page_table* pt, size_t level, vaddr_t ipa)
{
    pte_t* table = pt_get(pt, level, ipa);
    smmuv3_publish(table, pt_size(pt, level));

    if (level + 1 == pt->dscr->lvls) {
        return;
    }
    for (size_t i = 0; i < pt_nentries(pt, level); i++) {
        if (pte_table(pt, &table[i], level)) {
            smmuv3_publish_level(pt, level + 1, ipa + (i << pt->dscr->lvl_off[level]));
        }
    }
}

void smmuv3_sync_stage2(struct page_table* pt)
{
    if (!smmu.coherent) {
        smmuv3_publish_level(pt, 0, 0);
    }
}

static int smmuv3_poll(volatile uint32_t* reg, uint32_t mask, uint32_t val)
{
    for (size_t i = 0; i < SMMUV3_POLL_LIMIT; i++) {
        if ((*reg & mask) == val) {
            return 0;
        }
    }
    return -1;
}

static void smmuv3_check_features(void)
{
    uint32_t aidr = smmu.hw->AIDR & SMMUV3_AIDR_ARCHMINOR_MASK;
    if (aidr > 2) {
        WARNING("smmuv3: unexpected arch version AIDR=0x%x\n", aidr);
    }

    if (!(smmu.hw->IDR0 & SMMUV3_IDR0_S2P_BIT)) {
        ERROR("smmuv3 does not support stage-2 translation\n");
    }

    uint32_t idr0 = smmu.hw->IDR0;
    smmu.coherent = (idr0 & SMMUV3_IDR0_COHACC_BIT) != 0;
    smmu.broadcast_tlbi = (idr0 & SMMUV3_IDR0_BTM_BIT) != 0;
#ifndef SMMUV3_STATIC_STAGE2
    if (!smmu.coherent || !smmu.broadcast_tlbi) {
        ERROR("smmuv3 requires coherent walks and broadcast TLBI for mutable stage-2\n");
    }
#endif
    INFO("smmuv3: IDR0=0x%x coherent=%u broadcast_tlbi=%u\n", idr0,
        (unsigned)smmu.coherent, (unsigned)smmu.broadcast_tlbi);

    if (!(smmu.hw->IDR5 & SMMUV3_IDR5_GRAN4K_BIT)) {
        ERROR("smmuv3 does not support 4kb granule\n");
    }

    size_t oas = bit32_extract(smmu.hw->IDR5, SMMUV3_IDR5_OAS_OFF, SMMUV3_IDR5_OAS_LEN);
    if (oas < parange) {
        ERROR("smmuv3 OAS (%lu) smaller than platform parange (%lu)\n", oas, parange);
    }
}

/* Push a 128-bit command into the queue and advance the producer index. The
 * caller must hold smmu.lock. */
static void smmuv3_cmdq_push(uint64_t dword0, uint64_t dword1)
{
    size_t idx = smmu.cmdq_prod & SMMUV3_Q_IDX_MASK(SMMUV3_CMDQ_LOG2SIZE);
    uint64_t* entry = &smmu.cmdq[idx * SMMUV3_CMDQ_ENT_DWORDS];
    entry[0] = dword0;
    entry[1] = dword1;
    smmuv3_publish(entry, SMMUV3_CMDQ_ENT_DWORDS * sizeof(*entry));

    /* Producer counter is kept modulo 2*size so its low (log2size+1) bits are
     * exactly the {WRAP, INDEX} encoding the hardware expects. */
    smmu.cmdq_prod = (smmu.cmdq_prod + 1) & ((SMMUV3_Q_WRAP(SMMUV3_CMDQ_LOG2SIZE) << 1) - 1);
    fence_sync_write();
    smmu.hw->CMDQ_PROD = smmu.cmdq_prod;
}

/* Issue CMD_SYNC and wait for the command queue to drain. */
static void smmuv3_cmdq_sync(void)
{
    smmuv3_cmdq_push(CMD_OP_SYNC | CMD_SYNC_CS_NONE, 0);

    /* Compare the full {WRAP, INDEX} field: masking only the index bits makes a
     * completely full queue (PROD = CONS + size) indistinguishable from empty.
     * cmdq_prod is kept modulo 2*size and hardware maintains the wrap bit in
     * CMDQ_CONS, so the full-field compare is robust even under batching. */
    uint32_t fullmask = (SMMUV3_Q_WRAP(SMMUV3_CMDQ_LOG2SIZE) << 1) - 1;
    for (size_t i = 0; i < SMMUV3_POLL_LIMIT; i++) {
        uint32_t cons = smmu.hw->CMDQ_CONS;
        if (cons & (0x7fU << 24)) {
            ERROR("smmuv3: command error (CONS=0x%x)\n", cons);
        }
        if ((cons & fullmask) == (smmu.cmdq_prod & fullmask)) {
            return;
        }
    }
    ERROR("smmuv3: CMD_SYNC timed out (CONS=0x%x PROD=0x%x)\n", smmu.hw->CMDQ_CONS,
        smmu.cmdq_prod);
}

static void smmuv3_cmdq_cfgi_ste(streamid_t sid)
{
    smmuv3_cmdq_push(CMD_OP_CFGI_STE | ((uint64_t)sid << CMD_CFGI_SID_OFF), CMD_CFGI_STE_LEAF);
}

/* Smallest linear table that covers StreamIDs 0..max_sid, capped at SIDSIZE.
 * IDs above the table fault with C_BAD_STREAMID. */
static size_t smmuv3_stream_table_log2size(size_t sidsize)
{
    size_t max_sid = 0;

    for (size_t v = 0; v < config.vmlist_size; v++) {
        const struct vm_config* cfg = &config.vmlist[v];

        for (size_t d = 0; d < cfg->platform.dev_num; d++) {
            deviceid_t id = cfg->platform.devs[d].id;
            if ((id != 0) && ((size_t)id > max_sid)) {
                max_sid = id;
            }
        }

        for (size_t g = 0; g < cfg->platform.arch.smmu.group_num; g++) {
            const struct smmu_group* group = &cfg->platform.arch.smmu.groups[g];
            size_t top = (size_t)(group->id | group->mask);
            if (top > max_sid) {
                max_sid = top;
            }
        }
    }

    size_t log2size = 0;
    size_t span = 1;
    while ((span <= max_sid) && (log2size < sidsize)) {
        log2size++;
        span <<= 1;
    }

    if (span <= max_sid) {
        ERROR("smmuv3: stream id 0x%lx exceeds SIDSIZE (%u)\n", (unsigned long)max_sid,
            (unsigned)sidsize);
    }

    return log2size;
}

void smmuv3_init(void)
{
    smmu.lock = SPINLOCK_INITVAL;

    vaddr_t regs = mem_alloc_map_dev(&cpu()->as, SEC_HYP_GLOBAL, INVALID_VA,
        platform.arch.smmu.base, NUM_PAGES(sizeof(struct smmuv3_hw)));
    smmu.hw = (volatile struct smmuv3_hw*)regs;

    smmuv3_check_features();

    size_t sidsize = bit32_extract(smmu.hw->IDR1, SMMUV3_IDR1_SIDSIZE_OFF, SMMUV3_IDR1_SIDSIZE_LEN);
    smmu.st_log2size = smmuv3_stream_table_log2size(sidsize);
    smmu.st_entries = 1UL << smmu.st_log2size;

    size_t st_bytes = smmu.st_entries * sizeof(struct smmuv3_ste);
    smmu.st =
        (struct smmuv3_ste*)mem_alloc_page(NUM_PAGES(st_bytes), SEC_HYP_GLOBAL, MEM_ALIGN_REQ);
    /* V=0 is an invalid STE: the stream aborts. IDs past the table abort too,
     * with C_BAD_STREAMID, so an unbound master is contained either way. */
    if ((vaddr_t)smmu.st == INVALID_VA || !smmu.st) {
        ERROR("smmuv3: cannot allocate stream table\n");
    }
    memset(smmu.st, 0, st_bytes);
    smmuv3_publish(smmu.st, st_bytes);

    size_t cmdq_bytes = (1UL << SMMUV3_CMDQ_LOG2SIZE) * SMMUV3_CMDQ_ENT_DWORDS * sizeof(uint64_t);
    smmu.cmdq = (uint64_t*)mem_alloc_page(NUM_PAGES(cmdq_bytes), SEC_HYP_GLOBAL, MEM_ALIGN_REQ);
    if ((vaddr_t)smmu.cmdq == INVALID_VA || !smmu.cmdq) {
        ERROR("smmuv3: cannot allocate command queue\n");
    }
    memset(smmu.cmdq, 0, cmdq_bytes);
    smmu.cmdq_prod = 0;
    smmuv3_publish(smmu.cmdq, cmdq_bytes);

    size_t event_bytes = (1UL << SMMUV3_EVENT_LOG2SIZE) *
        SMMUV3_EVENT_DWORDS * sizeof(uint64_t);
    smmu.eventq = (uint64_t*)mem_alloc_page(NUM_PAGES(event_bytes), SEC_HYP_GLOBAL, MEM_ALIGN_REQ);
    vaddr_t event_regs = mem_alloc_map_dev(&cpu()->as, SEC_HYP_GLOBAL, INVALID_VA,
        platform.arch.smmu.base + SMMUV3_EVM_PAGE, 1);
    if (!smmu.eventq || (vaddr_t)smmu.eventq == INVALID_VA || event_regs == INVALID_VA ||
        ((smmu.hw->IDR1 >> 16) & 31U) < SMMUV3_EVENT_LOG2SIZE) {
        ERROR("smmuv3: event queue unavailable\n");
    }
    smmu.event_prod = (volatile uint32_t*)(event_regs + SMMUV3_EVM_PROD);
    smmu.event_cons_reg = (volatile uint32_t*)(event_regs + SMMUV3_EVM_CONS);
    memset(smmu.eventq, 0, event_bytes);
    smmuv3_publish(smmu.eventq, event_bytes);

    paddr_t st_pa, cmdq_pa, eventq_pa;
    if (!mem_translate(&cpu()->as, (vaddr_t)smmu.st, &st_pa) ||
        !mem_translate(&cpu()->as, (vaddr_t)smmu.cmdq, &cmdq_pa) ||
        !mem_translate(&cpu()->as, (vaddr_t)smmu.eventq, &eventq_pa)) {
        ERROR("smmuv3: missing stream table or queue translation\n");
    }

    /* Quiesce the SMMU firmware left enabled. GBPA.ABORT terminates transactions
     * while SMMUEN is clear, same policy as an unbound STE. */
    smmu.hw->GBPA = SMMUV3_GBPA_UPDATE | SMMUV3_GBPA_ABORT;
    if (smmuv3_poll(&smmu.hw->GBPA, SMMUV3_GBPA_UPDATE, 0) != 0) {
        ERROR("smmuv3: GBPA update did not complete\n");
    }
    smmu.hw->CR0 = 0;
    if (smmuv3_poll(&smmu.hw->CR0ACK, SMMUV3_CR0_SMMUEN | SMMUV3_CR0_CMDQEN | SMMUV3_CR0_EVENTQEN,
            0) != 0) {
        ERROR("smmuv3: failed to quiesce CR0\n");
    }

    /* Table/queue access attributes: inner-shareable, write-back cacheable.
     * CR2 = 0 clears PTM (so broadcast TLBIs are honoured) and VMW (exact
     * VMID match). PTM is not a reliable reset value. */
    smmu.hw->CR1 = smmu.coherent ? SMMUV3_CR1_DEFAULT : SMMUV3_CR1_NONCOHERENT;
    smmu.hw->CR2 = 0;

    smmu.hw->STRTAB_BASE = (st_pa & SMMUV3_STRTAB_BASE_ADDR_MASK) |
        (smmu.coherent ? SMMUV3_STRTAB_BASE_RA : 0);
    /* TODO: a 2-level stream table, when SMMU_IDR0.ST_LEVEL allows it, is the
     * proper fix for a large or sparse StreamID space. The linear table below
     * only covers the IDs the config actually uses. */
    smmu.hw->STRTAB_BASE_CFG = SMMUV3_STRTAB_BASE_CFG_FMT_LINEAR | (uint32_t)smmu.st_log2size;

    smmu.hw->CMDQ_BASE =
        (cmdq_pa & SMMUV3_Q_BASE_ADDR_MASK) |
        (smmu.coherent ? SMMUV3_Q_BASE_RA : 0) | SMMUV3_CMDQ_LOG2SIZE;
    smmu.hw->CMDQ_PROD = 0;
    smmu.hw->CMDQ_CONS = 0;
    smmu.hw->IRQ_CTRL = 0;
    if (smmuv3_poll(&smmu.hw->IRQ_CTRLACK, 7U, 0) != 0) {
        ERROR("smmuv3: failed to disable queue interrupts\n");
    }
    smmu.hw->EVENTQ_BASE = (eventq_pa & SMMUV3_Q_BASE_ADDR_MASK) |
        (smmu.coherent ? SMMUV3_Q_BASE_RA : 0) | SMMUV3_EVENT_LOG2SIZE;
    *smmu.event_prod = 0;
    *smmu.event_cons_reg = 0;
    smmu.event_cons = 0;
    fence_sync_write();

    smmu.hw->CR0 = SMMUV3_CR0_CMDQEN;
    if (smmuv3_poll(&smmu.hw->CR0ACK, SMMUV3_CR0_CMDQEN, SMMUV3_CR0_CMDQEN) != 0) {
        ERROR("smmuv3: CMDQEN not acknowledged\n");
    }

    /* Drop any stale config/TLB the SMMU cached from firmware's stream table. */
    spin_lock(&smmu.lock);
    smmuv3_cmdq_push(CMD_OP_CFGI_STE_RANGE, CMD_CFGI_STE_RANGE_ALL);
    smmuv3_cmdq_push(CMD_OP_TLBI_NSNH_ALL, 0);
    smmuv3_cmdq_sync();
    spin_unlock(&smmu.lock);

    uint32_t active = SMMUV3_CR0_CMDQEN | SMMUV3_CR0_EVENTQEN | SMMUV3_CR0_SMMUEN;
    smmu.hw->CR0 = active;
    if (smmuv3_poll(&smmu.hw->CR0ACK, active, active) != 0) {
        ERROR("smmuv3: SMMUEN not acknowledged\n");
    }

    INFO("smmuv3: enabled, %d stream-table entries\n", (int)smmu.st_entries);
    __atomic_store_n(&smmu.event_ready, true, __ATOMIC_RELEASE);
    INFO("R21_SMMU_EVTQ_READY\n");
}

bool smmuv3_pop_event(uint32_t* sid, uint32_t* type)
{
    const uint32_t index_mask = SMMUV3_Q_IDX_MASK(SMMUV3_EVENT_LOG2SIZE);
    const uint32_t counter_mask = (index_mask << 1) | 1U;
    if (!__atomic_load_n(&smmu.event_ready, __ATOMIC_ACQUIRE)) {
        return false;
    }

    uint32_t prod = *smmu.event_prod;
    if ((prod ^ smmu.event_cons) & SMMUV3_EVENT_OVERFLOW) {
        smmu.event_cons ^= SMMUV3_EVENT_OVERFLOW;
        *smmu.event_cons_reg = smmu.event_cons;
        *sid = UINT32_MAX;
        *type = UINT32_MAX;
        return true;
    }
    if ((prod & counter_mask) == (smmu.event_cons & counter_mask)) {
        return false;
    }

    const uint64_t* event = &smmu.eventq[(smmu.event_cons & index_mask) * SMMUV3_EVENT_DWORDS];
    __asm__ volatile("dsb oshld" ::: "memory");
    if (!smmu.coherent) {
        __asm__ volatile("dc ivac, %0\ndsb sy" :: "r"(event) : "memory");
    }
    uint64_t first = *(const volatile uint64_t*)event;
    *sid = (uint32_t)(first >> 32);
    *type = (uint32_t)first & 0xffU;
    smmu.event_cons = (smmu.event_cons & SMMUV3_EVENT_OVERFLOW) |
        ((smmu.event_cons + 1) & counter_mask);
    __asm__ volatile("dsb oshld" ::: "memory");
    *smmu.event_cons_reg = smmu.event_cons;
    return true;
}

bool smmuv3_write_ste_s2(streamid_t sid, paddr_t root_pt, uint16_t vmid)
{
    if (sid >= smmu.st_entries) {
        INFO("smmuv3: stream id %d exceeds stream table (%d entries)\n", sid, (int)smmu.st_entries);
        return false;
    }

    /* Stage-2 config mirrors the VTCR Bao programs for the VM's stage-2 page
     * table (see vmm_arch_init / smmuv2 smmu_write_ctxbnk): same parange-derived
     * T0SZ / start-level / PS so the SMMU walks the identical tables. */
    size_t t0sz = 64 - parange_table[parange];
    uint64_t sl0 = (parange_table[parange] < 44) ? 0x1ULL : 0x2ULL;
    uint64_t ps = (uint64_t)parange;

    uint64_t cache = smmu.coherent ? STE_W2_WB : 0;
    uint64_t share = smmu.coherent ? STE_W2_ISH : 2;
    uint64_t w2 = ((uint64_t)vmid << STE_W2_S2VMID_OFF) | ((uint64_t)t0sz << STE_W2_S2T0SZ_OFF) |
        (sl0 << STE_W2_S2SL0_OFF) | (cache << STE_W2_S2IR0_OFF) |
        (cache << STE_W2_S2OR0_OFF) | (share << STE_W2_S2SH0_OFF) |
        (STE_W2_TG_4K << STE_W2_S2TG_OFF) | (ps << STE_W2_S2PS_OFF) | STE_W2_S2AA64 |
        STE_W2_S2AFFD | STE_W2_S2R;

    uint64_t w0 = STE_W0_V | (STE_W0_CONFIG_S2 << STE_W0_CONFIG_OFF);
    uint64_t w3 = root_pt & STE_W3_S2TTB_MASK;

    spin_lock(&smmu.lock);
    struct smmuv3_ste* e = &smmu.st[sid];

    if ((e->data[0] & STE_W0_V) != 0) {
        if ((e->data[0] == w0) && (e->data[2] == w2) && (e->data[3] == w3)) {
            spin_unlock(&smmu.lock);
            return true;
        }
        ERROR("smmuv3: stream id %d already bound\n", sid);
    }

    /* Clear valid first so the SMMU never sees a half-written translate STE. */
    e->data[0] = 0;
    smmuv3_publish(e, sizeof(*e));
    smmuv3_cmdq_cfgi_ste(sid);
    smmuv3_cmdq_sync();

    e->data[1] = 0;
    e->data[2] = w2;
    e->data[3] = w3;
    e->data[4] = 0;
    e->data[5] = 0;
    e->data[6] = 0;
    e->data[7] = 0;
    smmuv3_publish(e, sizeof(*e));

    if (!smmu.broadcast_tlbi) {
        smmuv3_cmdq_push(CMD_OP_TLBI_S12_VMALL | ((uint64_t)vmid << 32), 0);
        smmuv3_cmdq_sync();
    }

    e->data[0] = w0;
    smmuv3_publish(e, sizeof(*e));

    /* Config caches are not covered by broadcast TLBI, so the new STE still
     * needs CFGI_STE. Stage-2 TLB invalidation rides on DVM: CR2.PTM is clear
     * and this STE is tagged with the CPU VMID. */
    smmuv3_cmdq_cfgi_ste(sid);
    smmuv3_cmdq_sync();
    spin_unlock(&smmu.lock);

    INFO("smmuv3: stream %d -> stage-2 (vmid %d, s2ttb 0x%lx)\n", sid, vmid, (unsigned long)w3);
    return true;
}
