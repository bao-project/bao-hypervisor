/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#ifndef __ARCH_PLATFORM_H__
#define __ARCH_PLATFORM_H__

#include <bao.h>
#ifdef MEM_PROT_MMU
#include <arch/smmu.h>
#endif

struct arch_platform {
    struct gic_dscrp {
        paddr_t gicc_addr;
        paddr_t gich_addr;
        paddr_t gicv_addr;
        paddr_t gicd_addr;
        paddr_t gicr_addr;

        irqid_t maintenance_id;
    } gic;

#ifdef MEM_PROT_MMU
    struct {
        paddr_t base;
        irqid_t interrupt_id;
        /* SMMUv2 stream-match don't-care bits. SMMUv3 indexes by StreamID. */
#if (SMMU_VERSION != 3)
        streamid_t global_mask;
#endif
    } smmu;
#endif

    struct {
        paddr_t base_addr;
        uint32_t fixed_freq;
        irqid_t interrupt_id;
    } generic_timer;

    struct {
        irqid_t interrupt_id;
    } events;

    struct clusters {
        size_t num;
        size_t* core_num;
    } clusters;

    struct mpidr_table {
        unsigned long* table;
    } mpidr_table;
};

struct platform;
unsigned long platform_arch_cpuid_to_mpidr(const struct platform* plat, cpuid_t cpuid);
#endif /* __ARCH_PLATFORM_H__ */
