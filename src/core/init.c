/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <bao.h>

#include <cpu.h>
#include <mem.h>
#include <interrupts.h>
#include <console.h>
#include <printk.h>
#include <platform.h>
#include <vmm.h>
#include <cache.h>
#include <string.h>
#include <arch/page_table.h>
#include <arch/tlb.h>
#include <arch/gic.h>
#include <arch/smc.h>
#include <guest_recovery.h>
#include <config.h>
#include <r6_guest.h>
#include <r8_smp.h>
#include <r19_guest.h>

/* Offline-only RK3588 CPU0 single-core instrumentation. The diagnostic UART2
 * alias is created as VA 0xfd8000350000 by boot.S at EL2. This is NOT a
 * permanent memory mapping or a functional console driver. A missing marker
 * is inconclusive if later memory setup remaps that temporary VA. The bounded
 * loop avoids waiting forever on a disabled UART clock. */
#if defined(BAO_RK3588_CPU0_SMOKE_STOP_BEFORE_GIC)
static void rk3588_pre_console_mark(char mark)
{
    uint64_t aff;__asm__ volatile("mrs %0,MPIDR_EL1":"=r"(aff));
    if(aff&0xffffffUL)return;
    volatile unsigned int* const uart_lsr =
        (volatile unsigned int*)(unsigned long)(0xfd8000350014ULL);
    volatile unsigned int* const uart_thr =
        (volatile unsigned int*)(unsigned long)(0xfd8000350000ULL);
    for (unsigned int i = 0; i < 16384; i++) {
        if ((*uart_lsr & 0x20U) != 0U) {
            *uart_thr = (unsigned int)mark;
            __asm__ volatile("dsb sy" ::: "memory");
            break;
        }
    }
}
#define RK3588_INIT_MARK(x) rk3588_pre_console_mark(x)

extern volatile unsigned int rk3588_cpu0_irq_observed;
extern uint8_t root_l1_flat_pt;
extern void rk3588_raw_copy_handoff(vaddr_t, vaddr_t, size_t, paddr_t);
extern uint8_t rk3588_raw_copy_handoff_end;
extern void rk3588_debug_fault_test(void);
static bool timer_writes_locked;
static bool linux_gic_initialized;
static vaddr_t rk3588_raw_linux_dst_va = INVALID_VA;
static vaddr_t rk3588_raw_linux_image_va = INVALID_VA;
static bool rk3588_raw_linux_copy_ready;
static uint32_t rk3588_raw_linux_received_crc;
static bool external_guest_ready;
static bool linux_launch_attempted;
static bool el2_control_ready;
static bool dist_ro_attempted;
static bool rw_attempted;
static vaddr_t dist_ro_va = INVALID_VA;
static vaddr_t dist_rw_va = INVALID_VA;
static vaddr_t cpu0_sgi_rw_va = INVALID_VA;

static vaddr_t map_ro(paddr_t pa)
{
    static struct { paddr_t pa; vaddr_t va; } mappings[17];
    static size_t count;
    for (size_t i = 0; i < count; i++) {
        if (mappings[i].pa == pa) {
            return mappings[i].va;
        }
    }
    if (count == sizeof(mappings) / sizeof(mappings[0])) {
        return INVALID_VA;
    }
    struct ppages page = mem_ppages_get(pa, 1);
    const mem_flags_t flags = (PTE_HYP_DEV_FLAGS & ~PTE_AP_MSK) | PTE_AP_RO_PRIV;
    vaddr_t va = mem_alloc_map(&cpu()->as, SEC_HYP_GLOBAL, &page, INVALID_VA, 1, flags);
    mappings[count].pa = pa;
    mappings[count++].va = va;
    return va;
}

static unsigned int read_reg(vaddr_t page, unsigned int offset)
{
    return *(volatile const unsigned int*)(page + offset);
}

/* The firmware config aperture is transient. Read only the root APB and DBI. */
void r21_pcie_handoff_probe(void)
{
    vaddr_t apb = map_ro(0xfe170000ULL);
    vaddr_t dbi = map_ro(0xa40800000ULL);
    if (apb == INVALID_VA || dbi == INVALID_VA) {
        console_printk("R21_PCIE_HANDOFF_MAP_FAILED\n");
        return;
    }
    unsigned int ltssm = read_reg(apb, 0x300);
    unsigned int buses = read_reg(dbi, 0x18);
    unsigned int command = read_reg(dbi, 0x04) & 0xffffU;
    unsigned int sid = ((buses >> 8) & 0xffU) << 8;
    bool ready = (ltssm & 0x3003fU) == 0x30011U &&
        (buses & 0xffffffU) == 0x010100U && !(command & 4U);
    console_printk("R21_PCIE_HANDOFF LTSSM=0x%x BUSES=0x%x CMD=0x%x RID=0x%x READY=%u\n",
        ltssm, buses, command, sid, ready ? 1U : 0U);
}

static bool snapshot_clear(vaddr_t dist, unsigned int ctl, const vaddr_t rd[8],
    const vaddr_t sgi[8], bool report)
{
    unsigned int typer = read_reg(dist, 4);
    if (typer == ~0U || (typer & 0x100U) || read_reg(dist, 0) != ctl) {
        console_printk("COMBINED_GICD_VIEW_STOP\n");
        return false;
    }
    bool clear = true;
    unsigned int routes = 0;
    for (unsigned int bank = 1; bank <= (typer & 31U); bank++) {
        unsigned int off = bank * 4;
        unsigned int en = read_reg(dist, 0x100 + off);
        unsigned int pending = read_reg(dist, 0x200 + off);
        unsigned int active = read_reg(dist, 0x300 + off);
        if (en | pending | active) {
            console_printk("COMBINED_SPI BANK=%u EN=0x%x PEND=0x%x ACTIVE=0x%x GROUP=0x%x\n",
                bank, en, pending, active, read_reg(dist, 0x80 + off));
        }
        clear &= !(en | active);
        for (unsigned int bit = 0; bit < 32 && routes < 32; bit++) {
            unsigned int intid = bank * 32U + bit;
            if (intid < 1020 && ((en | pending | active) & (1U << bit))) {
                unsigned int route = 0x6000U + intid * 8U;
                console_printk("COMBINED_SPI_ROUTE INTID=%u HI=0x%x LO=0x%x\n", intid,
                    read_reg(dist, route + 4), read_reg(dist, route));
                routes++;
            }
        }
    }
    for (unsigned int core = 0; core < 8; core++) {
        unsigned int waker = read_reg(rd[core], 0x14);
        unsigned int en = read_reg(sgi[core], 0x100);
        unsigned int pending = read_reg(sgi[core], 0x200);
        unsigned int active = read_reg(sgi[core], 0x300);
        bool timer_pending = core == 0 && (pending & (1U << 26));
        bool ok = read_reg(rd[core], 0xc) == core * 0x100U && waker != ~0U &&
            (core != 0 || !(waker & 6U)) && !(en | active) && !timer_pending;
        if (report || !ok) {
            console_printk("COMBINED_LOCAL CPU=%u WAKER=0x%x EN=0x%x PEND=0x%x ACTIVE=0x%x\n",
                core, waker, en, pending, active);
        }
        clear &= ok;
    }
    return clear;
}

static bool consent(unsigned long hz, const char* prompt)
{
    vaddr_t uart = map_ro(0xfeb50000ULL);
    if (uart == INVALID_VA) {
        return false;
    }
    /* Discard pre-existing input. Only a newly typed capital Y is accepted. */
    for (unsigned int i = 0; i < 64 && (read_reg(uart, 0x14) & 1U); i++) {
        (void)read_reg(uart, 0);
    }
    if (read_reg(uart, 0x14) & 1U) {
        return false;
    }
    console_printk("%s\n", prompt);
    unsigned long start, now;
    __asm__ volatile("mrs %0, CNTPCT_EL0" : "=r"(start));
    do {
        unsigned int lsr = read_reg(uart, 0x14);
        if (lsr & 1U) {
            return !(lsr & 0x1eU) && (read_reg(uart, 0) & 0xffU) == 'Y';
        }
        __asm__ volatile("mrs %0, CNTPCT_EL0" : "=r"(now));
    } while (now - start < hz * 90UL);
    return false;
}

static bool dist_commit(volatile unsigned int* reg, unsigned int ctl, unsigned int group_bit)
{
    *reg = ctl;
    __asm__ volatile("dsb sy" ::: "memory");
    for (unsigned int i = 0; i < 100000U; i++) {
        unsigned int observed = *reg;
        if (!(observed & (1U << 31))) {
            return (observed & group_bit) == (ctl & group_bit) && observed == ctl;
        }
    }
    return false;
}

static bool redistributor_idle(vaddr_t rd)
{
    for (unsigned int i = 0; i < 100000U; i++) {
        if (!(read_reg(rd, 0) & (1U << 3))) {
            return true;
        }
    }
    return false;
}

static void rk3588_cpu0_timer_probe(bool run_timer)
{
    const unsigned int timer_bit = 1U << 26;
    const mem_flags_t ro_device = (PTE_HYP_DEV_FLAGS & ~PTE_AP_MSK) | PTE_AP_RO_PRIV;
    vaddr_t dist = dist_ro_va;
    vaddr_t sgi = map_ro(0xfe690000ULL);
    if (!dist_ro_attempted) {
        dist_ro_attempted = true;
        struct ppages dist_page = mem_ppages_get(0xfe600000ULL, 16);
        dist = mem_alloc_map(&cpu()->as, SEC_HYP_GLOBAL, &dist_page, INVALID_VA, 16, ro_device);
        dist_ro_va = dist;
    }
    if (dist == INVALID_VA || sgi == INVALID_VA) {
        console_printk("TIMER_PROBE_MAP_FAILED\n");
        return;
    }
    unsigned int dist_ctl = *(volatile const unsigned int*)dist;
    volatile const unsigned int* group = (volatile const unsigned int*)(sgi + 0x80);
    volatile unsigned int* enable = (volatile unsigned int*)(sgi + 0x100);
    volatile unsigned int* disable = (volatile unsigned int*)(sgi + 0x180);
    volatile const unsigned int* pending = (volatile const unsigned int*)(sgi + 0x200);
    volatile const unsigned int* active = (volatile const unsigned int*)(sgi + 0x300);
    volatile unsigned int* clear_pending = (volatile unsigned int*)(sgi + 0x280);
    volatile unsigned char* priority = (volatile unsigned char*)(sgi + 0x400 + 26);
    unsigned int old_enabled = *enable;
    unsigned long timer_ctl, timer_cval, hz;
    __asm__ volatile("mrs %0, CNTHP_CTL_EL2" : "=r"(timer_ctl));
    __asm__ volatile("mrs %0, CNTHP_CVAL_EL2" : "=r"(timer_cval));
    __asm__ volatile("mrs %0, CNTFRQ_EL0" : "=r"(hz));
    console_printk("TIMER_PRECHECK GICD_CTLR=0x%x ENABLE=0x%x IGROUPR_NS_VIEW=0x%x\n", dist_ctl,
        old_enabled, *group);
    /* GICD_CTLR: DS or Non-secure affinity routing selects bit 1. */
    const unsigned int group_enable = (dist_ctl & ((1U << 6) | (1U << 4))) ? 2U : 1U;
    if (run_timer && (dist_ctl != 0x10U || old_enabled != 0 ||
        (*pending & timer_bit) || (*active & timer_bit) || (timer_ctl & 1U) ||
        hz < 1000000UL || hz > 1000000000UL)) {
        console_printk("TIMER_PROBE_PRECONDITION_STOP\n");
        return;
    }
    unsigned long sre, pmr, grp1, hcr;
    __asm__ volatile("mrs %0, ICC_SRE_EL2" : "=r"(sre));
    __asm__ volatile("mrs %0, HCR_EL2" : "=r"(hcr));
    vaddr_t rd_pages[8], sgi_pages[8];
    for (unsigned int core = 0; core < 8; core++) {
        paddr_t pa = 0xfe680000ULL + core * 0x20000ULL;
        rd_pages[core] = map_ro(pa);
        sgi_pages[core] = map_ro(pa + 0x10000ULL);
        if (rd_pages[core] == INVALID_VA || sgi_pages[core] == INVALID_VA) {
            console_printk("COMBINED_LOCAL_MAP_STOP CPU=%u\n", core);
            return;
        }
    }
    bool clear = snapshot_clear(dist, dist_ctl, rd_pages, sgi_pages, true);
    if (!run_timer) {
        console_printk("MENU_SNAPSHOT_COMPLETE SNAPSHOT_CLEAR=%u\n", (unsigned int)clear);
        return;
    }
    if (timer_writes_locked) {
        console_printk("MENU_TIMER_LOCKED_RESTORE_UNCONFIRMED\n");
        return;
    }
    if (!clear) {
        console_printk("COMBINED_SNAPSHOT_STOP\n");
        return;
    }
    if (!(sre & 1U) || (hcr & (1UL << 27))) {
        console_printk("TIMER_PROBE_CPU_INTERFACE_STOP\n");
        return;
    }
    __asm__ volatile("mrs %0, ICC_PMR_EL1" : "=r"(pmr));
    __asm__ volatile("mrs %0, ICC_IGRPEN1_EL1" : "=r"(grp1));
    if (!consent(hz, "COMBINED_TYPE_Y_TO_ENABLE_GROUP1_AND_TEST_PPI26")) {
        console_printk("COMBINED_NO_CONSENT\n");
        return;
    }
    if (!snapshot_clear(dist, dist_ctl, rd_pages, sgi_pages, false)) {
        console_printk("COMBINED_STATE_CHANGED_STOP\n");
        return;
    }
    if (!rw_attempted) {
        rw_attempted = true;
        dist_rw_va = mem_alloc_map_dev(&cpu()->as, SEC_HYP_GLOBAL, INVALID_VA, 0xfe600000ULL, 1);
        cpu0_sgi_rw_va = mem_alloc_map_dev(&cpu()->as, SEC_HYP_GLOBAL, INVALID_VA, 0xfe690000ULL, 1);
    }
    if (dist_rw_va == INVALID_VA || cpu0_sgi_rw_va == INVALID_VA || read_reg(dist, 0) != dist_ctl ||
        *enable != old_enabled || ((*pending | *active) & timer_bit)) {
        console_printk("COMBINED_GICD_WRITE_GUARD_STOP\n");
        return;
    }
    enable = (volatile unsigned int*)(cpu0_sgi_rw_va + 0x100);
    disable = (volatile unsigned int*)(cpu0_sgi_rw_va + 0x180);
    clear_pending = (volatile unsigned int*)(cpu0_sgi_rw_va + 0x280);
    priority = (volatile unsigned char*)(cpu0_sgi_rw_va + 0x400 + 26);
    volatile unsigned int* gicd_ctlr = (volatile unsigned int*)dist_rw_va;
    timer_writes_locked = true;
    /* This loader's audited BL31 assigns PPI 26 to G1NS. IGROUPR0 is not
     * a valid Non-secure EL2 readback for that assignment. */
    *enable = timer_bit;
    __asm__ volatile("dsb sy" ::: "memory");
    unsigned int test_enable = *enable;
    *disable = timer_bit;
    __asm__ volatile("dsb sy" ::: "memory");
    bool test_idle = redistributor_idle(rd_pages[0]);
    unsigned int test_restore = *enable;
    bool test_restored = test_idle && test_restore == old_enabled;
    timer_writes_locked = !test_restored;
    console_printk("PPI26_ENABLE_CHECK BEFORE=0x%x SET=0x%x RESTORED=0x%x OK=%u\n",
        old_enabled, test_enable, test_restore, (unsigned int)test_restored);
    if (!test_restored || test_enable != timer_bit ||
        !snapshot_clear(dist, dist_ctl, rd_pages, sgi_pages, false)) {
        console_printk("PPI26_ENABLE_CHECK_STOP\n");
        return;
    }
    timer_writes_locked = true;
    if (!dist_commit(gicd_ctlr, dist_ctl | group_enable, group_enable)) {
        bool restored = dist_commit(gicd_ctlr, dist_ctl, group_enable);
        timer_writes_locked = !restored;
        console_printk("COMBINED_GROUP_ENABLE_FAILED RESTORE=%u CTLR=0x%x\n",
            (unsigned int)restored, *gicd_ctlr);
        return;
    }
    unsigned int old_priority = *priority;
    *priority = 0x80U;
    *enable = timer_bit;
    __asm__ volatile("dsb sy" ::: "memory");
    bool armed = *enable == timer_bit;
    const unsigned long irq_to_el2 = 1UL << 4;
    unsigned long probe_hcr = hcr | irq_to_el2;
    unsigned long timer_status, hppir, active_hcr, elapsed;
    unsigned int ppi_pending;
    if (armed) {
        unsigned long start, now;
        unsigned long allow = 1, priority_mask = 0xf0;
        unsigned long delay = hz / 100;
        __asm__ volatile("msr ICC_PMR_EL1, %0\nmsr ICC_IGRPEN1_EL1, %1\nisb"
            :: "r"(priority_mask), "r"(allow) : "memory");
        rk3588_cpu0_irq_observed = ~0U;
        console_printk("TIMER_PROBE_ARM_PPI26\n");
        __asm__ volatile("msr HCR_EL2, %0\nisb" :: "r"(probe_hcr) : "memory");
        __asm__ volatile("mrs %0, CNTPCT_EL0" : "=r"(start));
        __asm__ volatile("msr CNTHP_TVAL_EL2, %0\nmsr CNTHP_CTL_EL2, %1\nisb\nmsr DAIFClr, #2"
            :: "r"(delay), "r"(allow) : "memory");
        for (unsigned int i = 0; i < 10000000U; i++) {
            __asm__ volatile("mrs %0, CNTPCT_EL0" : "=r"(now));
            if (rk3588_cpu0_irq_observed != ~0U || now - start >= hz / 4) {
                break;
            }
        }
        __asm__ volatile("msr DAIFSet, #2\nisb\nmrs %0, CNTHP_CTL_EL2\n"
            "mrs %1, ICC_HPPIR1_EL1\nmrs %2, HCR_EL2"
            : "=r"(timer_status), "=r"(hppir), "=r"(active_hcr) :: "memory");
        ppi_pending = (*pending & timer_bit) != 0;
        elapsed = now - start;
        __asm__ volatile("msr CNTHP_CTL_EL2, xzr\nisb" ::: "memory");
        __asm__ volatile("msr HCR_EL2, %0\nisb" :: "r"(hcr) : "memory");
        __asm__ volatile("msr CNTHP_CVAL_EL2, %0\nmsr CNTHP_CTL_EL2, %1\nisb"
            :: "r"(timer_cval), "r"(timer_ctl & 2UL) : "memory");
        __asm__ volatile("msr ICC_IGRPEN1_EL1, %0\nmsr ICC_PMR_EL1, %1\nisb"
            :: "r"(grp1), "r"(pmr) : "memory");
    }
    *disable = timer_bit;
    __asm__ volatile("dsb sy" ::: "memory");
    bool local_idle = redistributor_idle(rd_pages[0]);
    if ((*pending & timer_bit) && !(*active & timer_bit)) {
        *clear_pending = timer_bit;
    }
    *priority = (unsigned char)old_priority;
    __asm__ volatile("dsb sy" ::: "memory");
    bool restored = dist_commit(gicd_ctlr, dist_ctl, group_enable);
    unsigned long final_ctl, final_cval, final_pmr, final_grp1;
    __asm__ volatile("mrs %0, CNTHP_CTL_EL2\nmrs %1, CNTHP_CVAL_EL2\n"
        "mrs %2, ICC_PMR_EL1\nmrs %3, ICC_IGRPEN1_EL1"
        : "=r"(final_ctl), "=r"(final_cval), "=r"(final_pmr), "=r"(final_grp1));
    bool timer_restored = (final_ctl & 3UL) == (timer_ctl & 3UL) && final_cval == timer_cval;
    unsigned long final_hcr;
    __asm__ volatile("mrs %0, HCR_EL2" : "=r"(final_hcr));
    bool interface_restored = final_pmr == pmr && final_grp1 == grp1 && final_hcr == hcr;
    bool local_restored = local_idle && *enable == old_enabled &&
        *priority == old_priority && !((*pending | *active) & timer_bit);
    console_printk("COMBINED_RESTORE_CHECK DIST=%u TIMER=%u INTERFACE=%u LOCAL=%u\n",
        (unsigned int)restored, (unsigned int)timer_restored, (unsigned int)interface_restored,
        (unsigned int)local_restored);
    restored &= timer_restored && interface_restored && local_restored;
    timer_writes_locked = !restored;
    console_printk("COMBINED_RESTORE=%u CTLR=0x%x EN=0x%x\n",
        (unsigned int)restored, *gicd_ctlr, *enable);
    if (armed) {
        console_printk("TIMER_PROBE_INTID=0x%x\n", rk3588_cpu0_irq_observed);
        console_printk("TIMER_PROBE_STATE CTL=0x%lx PENDING=%u HPPIR=0x%lx HCR=0x%lx TICKS=%lu HZ=%lu\n",
            timer_status, ppi_pending, hppir, active_hcr, elapsed, hz);
        console_printk("TIMER_PROBE_HCR BEFORE=0x%lx REQUESTED=0x%lx RESTORED=0x%lx\n",
            hcr, probe_hcr, final_hcr);
    } else {
        console_printk("TIMER_PROBE_PPI_CONFIG_FAILED\n");
    }
}

static void rk3588_menu_reboot(vaddr_t uart)
{
    const unsigned long psci_features = 0x8400000aUL;
    const unsigned long psci_system_reset = 0x84000009UL;
    int32_t available = (int32_t)smc_call(psci_features, psci_system_reset, 0, 0, NULL);
    if (available < 0) {
        console_printk("MENU_RESET_UNAVAILABLE PSCI=0x%x\n", (unsigned int)available);
        return;
    }
    unsigned long hz;
    __asm__ volatile("mrs %0, CNTFRQ_EL0" : "=r"(hz));
    if (hz < 1000000UL || hz > 1000000000UL ||
        !consent(hz, "MENU_TYPE_Y_TO_REBOOT_BOARD")) {
        console_printk("MENU_RESET_CANCELLED\n");
        return;
    }
    console_printk("MENU_RESET_REQUESTED\n");
    for (unsigned int i = 0; i < 100000U; i++) {
        if (read_reg(uart, 0x14) & (1U << 6)) {
            break;
        }
    }
    __asm__ volatile("dsb sy" ::: "memory");
    unsigned int ret = (unsigned int)smc_call(psci_system_reset, 0, 0, 0, NULL);
    console_printk("MENU_RESET_RETURNED PSCI=0x%x\n", ret);
}

/* Volatile-only transport for the large Linux Bao image. Tera Term sends the
 * file as raw binary after the READY marker; no X/YMODEM framing is involved.
 * The receiver writes the pre-reserved 0x90000000 DDR window and returns to
 * the menu. This is deliberately RAM-only and accepts an exact byte count. */
static uint32_t rk3588_raw_crc32_byte(uint32_t crc, uint8_t byte)
{
    crc ^= byte;
    for (unsigned int bit = 0; bit < 8; bit++) {
        crc = (crc >> 1) ^ (0xedb88320U & (uint32_t)-(int32_t)(crc & 1U));
    }
    return crc;
}

static bool rk3588_raw_receive(size_t size, const char* name)
{
    vaddr_t uart = map_ro(0xfeb50000ULL);
    if (uart == INVALID_VA || size == 0 || size > 0x08000000ULL) {
        console_printk("RAW_RX_MAP_STOP\n");
        return false;
    }
    size_t pages = NUM_PAGES(size);
    struct ppages target = mem_ppages_get(0x90000000ULL, pages);
    vaddr_t dst_va = (size == 50441728U) ? rk3588_raw_linux_dst_va : INVALID_VA;
    if (dst_va == INVALID_VA) {
        dst_va = mem_alloc_map(&cpu()->as, SEC_HYP_GLOBAL, &target, INVALID_VA,
            pages, PTE_HYP_FLAGS);
    }
    if (dst_va == INVALID_VA) {
        console_printk("RAW_RX_TARGET_MAP_FAILED SIZE=%lu\n", (unsigned long)size);
        return false;
    }
    console_printk("RAW_READY NAME=%s SIZE=%lu\n", name, (unsigned long)size);
    if (size == 50441728U) {
        rk3588_raw_linux_copy_ready = false;
        rk3588_raw_linux_received_crc = 0;
    }
    volatile uint8_t* dst = (volatile uint8_t*)(unsigned long)dst_va;
    uint32_t crc = 0xffffffffU;
    for (size_t i = 0; i < size; i++) {
        unsigned int lsr;
        unsigned long start, now;
        __asm__ volatile("mrs %0, CNTPCT_EL0" : "=r"(start));
        do {
            lsr = read_reg(uart, 0x14);
            if (!(lsr & 1U)) {
                __asm__ volatile("yield");
                __asm__ volatile("mrs %0, CNTPCT_EL0" : "=r"(now));
                if (now - start > 24000000UL * 5UL) {
                    console_printk("RAW_RX_TIMEOUT BYTES=%lu MENU_AVAILABLE=1\n", (unsigned long)i);
                    return false;
                }
            }
        } while (!(lsr & 1U));
        uint8_t byte = (uint8_t)(read_reg(uart, 0) & 0xffU);
        dst[i] = byte;
        crc = rk3588_raw_crc32_byte(crc, byte);
    }
    __asm__ volatile("dsb sy" ::: "memory");
    cache_flush_range((vaddr_t)(unsigned long)dst, size);
    if (size == 50441728U) {
        rk3588_raw_linux_dst_va = dst_va;
        rk3588_raw_linux_copy_ready = false;
        rk3588_raw_linux_received_crc = crc ^ 0xffffffffU;
    }
    console_printk("RAW_DONE NAME=%s SIZE=%lu CRC=0x%x\n", name, (unsigned long)size,
        crc ^ 0xffffffffU);
    return true;
}

static bool rk3588_raw_linux_map_target(void)
{
    const size_t image_size = 50441728U;
    const size_t image_pages = NUM_PAGES(image_size);

    if (rk3588_raw_linux_dst_va == INVALID_VA) {
        console_printk("RAW_COPY_ONLY_TARGET_UNKNOWN\n");
        return false;
    }
    if (rk3588_raw_linux_image_va == INVALID_VA) {
        struct ppages image = mem_ppages_get(0x80000000ULL, image_pages);
        rk3588_raw_linux_image_va = mem_alloc_map(&cpu()->as, SEC_HYP_GLOBAL, &image,
            INVALID_VA, image_pages, PTE_HYP_FLAGS);
        if (rk3588_raw_linux_image_va == INVALID_VA) {
            console_printk("RAW_BOOT_IMAGE_MAP_FAILED\n");
            return false;
        }
    }
    /* AT probes fail without raising an exception. Check every page before
     * any write and report errors while the menu is still intact. */
    for (size_t i = 0; i < image_pages; i++) {
        paddr_t pa = 0;
        if (!mem_translate(&cpu()->as, rk3588_raw_linux_image_va + i * PAGE_SIZE, &pa) ||
            pa != 0x80000000ULL + i * PAGE_SIZE) {
            console_printk("RAW_MAP_CHECK_FAILED PAGE=%lu PA=0x%lx\n", (unsigned long)i, pa);
            return false;
        }
    }
    console_printk("RAW_MAP_CHECK_PASS PAGES=%lu\n", (unsigned long)image_pages);
    return true;
}

static uint32_t rk3588_raw_linux_crc32_va(vaddr_t va, size_t size)
{
    volatile const uint8_t* bytes = (volatile const uint8_t*)(unsigned long)va;
    uint32_t crc = 0xffffffffU;
    for (size_t i = 0; i < size; i++) {
        crc = rk3588_raw_crc32_byte(crc, bytes[i]);
    }
    return crc ^ 0xffffffffU;
}

static void external_guest_verify(void)
{
 static vaddr_t image_va[2]={INVALID_VA,INVALID_VA};
 const size_t sizes[2]={50479104U,50479104U};
 const uint32_t crcs[2]={0x651bc090U,0x8cd251d3U};
 external_guest_ready=false;
 for(unsigned n=0;n<2;n++){
  paddr_t source=config.vmlist[n].image.load_addr;
  bool valid=source==(n==0?0x80018000UL:0xa0000000UL) &&
   config.vmlist[n].image.separately_loaded && config.vmlist[n].image.size==sizes[n];
  if(!valid){console_printk("R19_GUEST_SOURCE_INVALID VM=%u\n",n);return;}
  size_t pages=NUM_PAGES(sizes[n]);
  if(image_va[n]==INVALID_VA){struct ppages pp=mem_ppages_get(source,pages);
   image_va[n]=mem_alloc_map(&cpu()->as,SEC_HYP_GLOBAL,&pp,INVALID_VA,pages,PTE_HYP_FLAGS);}
  if(image_va[n]==INVALID_VA)return;
  for(size_t i=0;i<pages;i++){paddr_t pa=0;
   if(!mem_translate(&cpu()->as,image_va[n]+i*PAGE_SIZE,&pa)||pa!=source+i*PAGE_SIZE)return;}
  uint32_t crc=rk3588_raw_linux_crc32_va(image_va[n],sizes[n]);
  bool ok=crc==crcs[n] && config.vmlist[n].image.reserved;
  console_printk("R19_GUEST_CHECK VM=%u SIZE=%lu CRC=0x%x READY=%u\n",n,(unsigned long)sizes[n],crc,ok?1U:0U);
  if(!ok)return;
 }
 external_guest_ready=true;
 console_printk("R19_BOTH_GUEST_CRC_READY=1\n");
}

/* Copy the staged Linux image into its final volatile address, verify it, and
 * deliberately return to the Bao menu. This separates copy/address failures
 * from the final one-way branch and keeps R=REBOOT available. */
static bool rk3588_raw_linux_copy_only(void)
{
    const size_t image_size = 50441728U;
    rk3588_raw_linux_copy_ready = false;
    bool reserved = config.shmemlist_size == 3;
    for (size_t i = 0; i < config.shmemlist_size; i++) reserved &= config.shmemlist[i].reserved;
    if (!reserved) { console_printk("RAW_COPY_STOP RESERVATIONS_MISSING\n"); return false; }
    if (rk3588_raw_linux_received_crc != 0xc8c6c11fU) {
        console_printk("RAW_COPY_STOP NEED_VALID_RECEIVE\n");
        return false;
    }
    if (!rk3588_raw_linux_map_target()) {
        return false;
    }
    console_printk("RAW_COPY_ONLY_BEGIN SRC=0x90000000 DST=0x80000000 SIZE=%u\n",
        (unsigned int)image_size);
    for (size_t offset = 0; offset < image_size; offset += PAGE_SIZE) {
        size_t count = image_size - offset;
        if (count > PAGE_SIZE) count = PAGE_SIZE;
        memcpy((void*)(unsigned long)(rk3588_raw_linux_image_va + offset),
            (const void*)(unsigned long)(rk3588_raw_linux_dst_va + offset), count);
        if ((offset & 0xfffffU) == 0) {
            console_printk("RAW_COPY_PROGRESS OFFSET=0x%lx\n", (unsigned long)offset);
            vaddr_t uart = map_ro(0xfeb50000ULL);
            if (uart != INVALID_VA && (read_reg(uart, 0x14) & 1U)) {
                unsigned int key = read_reg(uart, 0) & 0xffU;
                if (key == 'A') { console_printk("RAW_COPY_CANCELLED\n"); return false; }
                if (key == 'R') { rk3588_menu_reboot(uart); return false; }
            }
        }
    }
    cache_flush_range(rk3588_raw_linux_image_va, image_size);
    uint32_t crc = rk3588_raw_linux_crc32_va(rk3588_raw_linux_image_va, image_size);
    rk3588_raw_linux_copy_ready = (crc == 0xc8c6c11fU);
    console_printk("RAW_COPY_ONLY_DONE SRC=0x90000000 DST=0x80000000 SIZE=%u CRC=0x%x EXPECTED=0xc8c6c11f READY=%u\n",
        (unsigned int)image_size, crc, rk3588_raw_linux_copy_ready ? 1U : 0U);
    return rk3588_raw_linux_copy_ready;
}

#if !defined(BAO_RAW_DEBUG_SAFE)
static void rk3588_raw_linux_boot(void)
{
    const size_t image_size = 50441728U;
    if (!rk3588_raw_linux_map_target()) {
        return;
    }

    /* Keep the receiver's image/page tables at 0x83800000 intact while the
     * new Bao image overwrites 0x80000000..0x8301ae00. */
    struct ppages trampoline = mem_ppages_get(0x85000000ULL, 1);
    vaddr_t trampoline_va = mem_alloc_map(&cpu()->as, SEC_HYP_GLOBAL, &trampoline,
        INVALID_VA, 1, PTE_HYP_FLAGS);
    size_t trampoline_size = (size_t)((uintptr_t)&rk3588_raw_copy_handoff_end -
        (uintptr_t)&rk3588_raw_copy_handoff);
    if (trampoline_va == INVALID_VA || trampoline_size == 0 || trampoline_size > PAGE_SIZE) {
        console_printk("RAW_BOOT_TRAMPOLINE_MAP_FAILED SIZE=%lu\n",
            (unsigned long)trampoline_size);
        return;
    }
    memcpy((void*)(unsigned long)trampoline_va, (const void*)(unsigned long)&rk3588_raw_copy_handoff,
        trampoline_size);
    cache_flush_range(trampoline_va, trampoline_size);
    __asm__ volatile("ic iallu\n\tdsb sy\n\tisb\n" ::: "memory");

    paddr_t flat_map_pa;
    if (!mem_translate(&cpu()->as, (vaddr_t)&root_l1_flat_pt, &flat_map_pa)) {
        console_printk("RAW_BOOT_IDENTITY_FLAT_MAP_UNKNOWN\n");
        return;
    }
    pte_t* root = cpu()->as.pt.root;
    /* 0x80000000 is in the first 512 GiB root entry on this 4-level layout. */
    pte_set(&root[0], flat_map_pa, PTE_TABLE, PTE_HYP_FLAGS);
    tlb_hyp_inv_all();

    console_printk("RAW_BOOT_CACHE_READY VA=0x%lx SIZE=%u COPY_READY=%u\n",
        (unsigned long)rk3588_raw_linux_dst_va, (unsigned int)image_size,
        rk3588_raw_linux_copy_ready ? 1U : 0U);
    console_printk("RAW_BOOT_HANDOFF_READY TRAMPOLINE_VA=0x%lx IMAGE_VA=0x%lx IDENTITY=ON\n",
        (unsigned long)trampoline_va, (unsigned long)rk3588_raw_linux_image_va);
    __asm__ volatile("dsb sy\nisb\n" ::: "memory");
    console_printk("RAW_BOOT_BRANCH ENTRY=0x80000000 VIA=IDENTITY\n");
    ((void (*)(vaddr_t, vaddr_t, size_t, paddr_t))(unsigned long)trampoline_va)(
        rk3588_raw_linux_dst_va, rk3588_raw_linux_image_va,
        rk3588_raw_linux_copy_ready ? 0U : image_size, 0x80000000ULL);
    console_printk("RAW_BOOT_RETURNED\n");
}
#endif

_Noreturn void rk3588_guest_recovery(void)
{
    if(cpu()->id!=0)r8_fail(12);
    __asm__ volatile("msr daifset, #0xf" ::: "memory");
    vaddr_t uart = map_ro(0xfeb50000ULL);
    if (uart == INVALID_VA) {
        for (;;) {
            __asm__ volatile("wfe");
        }
    }
    for (;;) {
        console_printk("GUEST_RECOVERY_READY R=REBOOT\n");
        for (;;) {
            unsigned int lsr = read_reg(uart, 0x14);
            if ((lsr & 1U) != 0U) {
                unsigned int command = read_reg(uart, 0) & 0xffU;
                if ((lsr & 0x1eU) == 0U && command == 'R') {
                    break;
                }
            }
            __asm__ volatile("yield");
        }
        rk3588_menu_reboot(uart);
    }
}

static void rk3588_gic_menu(void)
{
    vaddr_t uart = map_ro(0xfeb50000ULL);
    if (uart == INVALID_VA) {
        console_printk("MENU_UART_MAP_FAILED\n");
        return;
    }
    console_printk("DBG_R19_DUAL_GUEST LINUX_CPU0_FREERTOS_CPU3 N_REQUIRES_NORMAL_SMP\n");
    console_printk("DBG_MENU_READY F=FAULT V=LAYOUT G=CRC K=CONTROL P=SMP N=DUAL R=REBOOT\n");
    console_printk("MENU_READY R19 F=FAULT V=LAYOUT G=CRC K=CONTROL P=SMP N=DUAL R=REBOOT\n");
    for (;;) {
        unsigned int lsr = read_reg(uart, 0x14);
        if (!(lsr & 1U)) {
            __asm__ volatile("yield");
            continue;
        }
        unsigned int command = read_reg(uart, 0) & 0xffU;
        if ((lsr & 0x1eU) || command == '\r' || command == '\n') {
            continue;
        }
        if (command != 'F' && command != 'V' && command != 'G' &&
            command != 'K' && command != 'N' && command != 'R' && command != 'P') {
            console_printk("R6_COMMAND_LOCKED\n"); continue;
        }
        switch (command) {
        case 'G':
            external_guest_verify();
            break;
        case 'K':
            el2_control_ready=r19_control_test();
            break;
        case 'F':
            console_printk("DBG_FAULT_TEST_BEGIN\n");
            rk3588_debug_fault_test();
            console_printk("DBG_FAULT_TEST_RETURNED\n");
            break;
        case 'V': {
            paddr_t root_pa = 0;
            bool ok = mem_translate(&cpu()->as, (vaddr_t)cpu()->as.pt.root, &root_pa);
            bool safe = config.shmemlist_size == 7 && config.vmlist_size == 2;
            safe &= config.shmemlist[6].phys==0x837c0000UL && config.shmemlist[6].size==0x20000UL;
            for (size_t i = 0; i < 7; i++) safe &= config.shmemlist[i].reserved;
            for(size_t i=3;i<6;i++)safe &= config.shmemlist[i].place_phys &&
                config.shmemlist[i].phys==0x83780000UL+(i-3)*0x10000UL && config.shmemlist[i].size==0x10000UL;
            safe &= config.vmlist[0].image.reserved && config.vmlist[1].image.reserved;
            safe &= config.vmlist[0].cpu_affinity==1 && config.vmlist[1].cpu_affinity==2;
            safe &= ok && root_pa >= 0x83400000ULL && root_pa < 0x84000000ULL;
            console_printk("DBG_LAYOUT ROOT_PA=0x%lx RESERVATIONS=%u SAFE=%u\n", root_pa,
                (unsigned int)config.shmemlist_size, safe ? 1U : 0U);
            break;
        }
#if defined(BAO_CPU0_LINUX_LOCAL_GIC)
        case 'I':
            if (!linux_gic_initialized && consent(24000000UL,
                    "MENU_TYPE_Y_TO_INIT_LOCAL_GIC")) {
                console_printk("LINUX_GIC_INIT_BEGIN\n");
                interrupts_init();
                linux_gic_initialized = true;
                console_printk("LINUX_GIC_INIT_DONE\n");
            }
            break;
        case 'N':
            if (linux_launch_attempted) {
                console_printk("FREERTOS_LAUNCH_STOP REBOOT_REQUIRED\n");
                break;
            }
            if (!external_guest_ready || !el2_control_ready || !r8_normal_ready()) {
                console_printk("FREERTOS_LAUNCH_STOP NEED_GUEST_CRC_CONTROL_AND_NORMAL_SMP\n");
                break;
            }
            if (consent(24000000UL, "MENU_TYPE_Y_TO_START_DUAL_GUEST")) {
                if (!linux_gic_initialized) {
                    console_printk("LINUX_GIC_INIT_BEGIN\n");
                    interrupts_init();
                    linux_gic_initialized = true;
                    console_printk("LINUX_GIC_INIT_DONE\n");
                }
                if (!r19_control_arm()) { console_printk("EL2_CONTROL_ARM_FAILED\n"); break; }
                console_printk("EL2_UART_CONTROL_ARMED PERIOD_MS=100 R_THEN_Y=RESET\n");
                console_printk("R19_LINUX_CPU0_LINUX_CPU3_VMM_INIT_BEGIN\n");
                linux_launch_attempted = true;
                r8_release_vmm();
                vmm_init();
                __asm__ volatile("msr CNTHP_CTL_EL2, xzr\nisb" ::: "memory");
            }
            break;
#endif
        case 'P':
            r8_print();
            break;
        case 'D':
            (void)rk3588_raw_receive(50441728U, "LINUX");
            break;
        case 'C':
            (void)rk3588_raw_linux_copy_only();
            break;
        case 'X':
            console_printk("DBG_EXECUTION_LOCKED\n");
            break;
#if !defined(BAO_RAW_DEBUG_SAFE)
            if (consent(24000000UL, "MENU_TYPE_Y_TO_BOOT_RAW_LINUX")) {
                rk3588_raw_linux_boot();
            }
            break;
#endif
        case 'S':
            rk3588_cpu0_timer_probe(false);
            break;
        case 'T':
            rk3588_cpu0_timer_probe(true);
            break;
        case 'R':
            rk3588_menu_reboot(uart);
            break;
        case 'Q':
            console_printk("MENU_EXIT\n");
            return;
        default:
            break;
        }
        console_printk("MENU_READY R19 F=FAULT V=LAYOUT G=CRC K=CONTROL P=SMP N=DUAL R=REBOOT\n");
    }
}

static void rk3588_cpu0_gic_wake_probe(void)
{
    const mem_flags_t ro_device = (PTE_HYP_DEV_FLAGS & ~PTE_AP_MSK) | PTE_AP_RO_PRIV;
    struct ppages pidr_page = mem_ppages_get(0xfe60f000ULL, 1);
    struct ppages rd_page = mem_ppages_get(0xfe680000ULL, 1);

    console_printk("GIC_RO_BEGIN\n");
    vaddr_t pidr = mem_alloc_map(&cpu()->as, SEC_HYP_GLOBAL, &pidr_page, INVALID_VA, 1, ro_device);
    if (pidr == INVALID_VA) {
        console_printk("GIC_RO_GICD_MAP_FAILED\n");
        return;
    }
    console_printk("GIC_RO_READ_GICD_PIDR2\n");
    unsigned int pidr2 = *(volatile const unsigned int*)(pidr + 0xfe8);
    console_printk("GICD_PIDR2=0x%x\n", pidr2);

    vaddr_t rd = mem_alloc_map(&cpu()->as, SEC_HYP_GLOBAL, &rd_page, INVALID_VA, 1, ro_device);
    if (rd == INVALID_VA) {
        console_printk("GIC_RO_GICR_MAP_FAILED\n");
        return;
    }
    console_printk("GIC_RO_READ_CPU0_GICR_TYPER\n");
    unsigned long typer = *(volatile const unsigned long*)(rd + 8);
    unsigned int affinity = (unsigned int)(typer >> 32);
    console_printk("CPU0_GICR_TYPER_HI=0x%x LO=0x%x\n", affinity, (unsigned int)typer);
    if (affinity != 0 || (unsigned int)typer == 0 ||
        (unsigned int)typer == ~0U || (pidr2 & 0xf0U) != 0x30U) {
        console_printk("GIC_WAKE_IDENTITY_MISMATCH\n");
        return;
    }

    const unsigned int sleep_bits =
        GICR_WAKER_ProcessorSleep_BIT | GICR_WAKER_ChildrenASleep_BIT;
    volatile const unsigned int* waker_ro = (volatile const unsigned int*)(rd + 0x14);
    unsigned int state = *waker_ro;
    console_printk("GIC_WAKE_WAKER_BEFORE=0x%x\n", state);
    if (state == ~0U) {
        console_printk("GIC_WAKE_INVALID_WAKER\n");
        return;
    }
    if ((state & sleep_bits) == 0) {
        console_printk("GIC_WAKE_ALREADY_AWAKE\n");
        rk3588_gic_menu();
        return;
    }
    console_printk("COMBINED_CPU0_NOT_AWAKE_STOP\n");
}
#else
#define RK3588_INIT_MARK(x) do {} while (0)
#endif

void init(cpuid_t cpu_id)
{
    r8_enter(cpu_id);
    RK3588_INIT_MARK('N'); /* C init reached */
    /**
     * These initializations must be executed first and in fixed order.
     */

    cpu_init(cpu_id);
    r8_note(2);
    RK3588_INIT_MARK('O'); /* CPU init returned */
    mem_init();
    r8_note(3);
    RK3588_INIT_MARK('P'); /* memory init returned, temporary alias may be remapped */

    /* -------------------------------------------------------------- */

    platform_init();
    RK3588_INIT_MARK('Q'); /* platform init returned */

    console_init();
    r8_note(4);
    interrupts_init();
#if defined(BAO_RK3588_CPU0_SMOKE_STOP_BEFORE_GIC)
    linux_gic_initialized = true;
#endif
    r8_note(5);
    cpu_sync_barrier(&cpu_glb_sync);
    if(!cpu_is_master())r8_secondary_wait();
    r8_print();
    if(!r8_normal_ready())r8_fail(10);
    RK3588_INIT_MARK('R'); /* console init returned */

    if (cpu_is_master()) {
        console_printk("Bao Hypervisor %s (%s - %s)\n\r", BAO_VERSION, __DATE__, __TIME__);
    }

#if defined(BAO_RK3588_CPU0_SMOKE_STOP_BEFORE_GIC)
    /*
     * BOARD PROTOTYPE / NOT RUN: reach the Bao console only, and stop
     * before reinitializing the GIC distributor or performing VM/PSCI work.
     * This is intentionally non-returning: low-level Bao already replaced
     * its own SP, EL2 mappings and boot-time cache state.
     * Physical cold reset is required to restore stock board boot.
     */
    if (cpu_is_master()) {
        console_printk("BAO_RK3588_CPU0_SMOKE_REACHED_CONSOLE_BEFORE_GIC\n");
        rk3588_cpu0_gic_wake_probe();
    }
    for (;;) {
        __asm__ volatile("wfe");
    }
#else
    interrupts_init();

    vmm_init();
#endif

    /* Should never reach here */
    while (1) { }
}
