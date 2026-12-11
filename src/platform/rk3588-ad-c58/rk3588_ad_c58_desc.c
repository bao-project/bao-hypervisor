/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <platform.h>

struct platform platform = {
    .cpu_num = 8,
    .cpu_master_fixed = true,
    .cpu_master = 0,
    .region_num = 2,
    .regions = (struct mem_region[]) {
        { .base = 0x80000000ULL, .size = 0x04000000ULL },
        { .base = 0x90000000ULL, .size = 0x10000000ULL },
    },
    .console = { .base = 0xfeb50000ULL },
    .arch = {
        /* RK3588 encodes CPU0-CPU7 as consecutive Aff1 values. */
        .clusters = { .num = 1, .core_num = (size_t[]) { 8 } },
        .gic = {
            .gicd_addr = 0xfe600000ULL,
            .gicr_addr = 0xfe680000ULL,
            .maintenance_id = 25,
        },
    },
};
