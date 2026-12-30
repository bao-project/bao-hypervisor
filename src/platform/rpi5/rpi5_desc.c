/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <platform.h>

struct platform platform = {
    .cpu_num = 4,
    .region_num = (RPI5_MEM_GB > 1) ? 2 : 1,
    .regions =  (struct mem_region[]) {
        {
            /*
             * - 0x80000 (512 KiB) at the bottom reserved for TF-A
             * - 0x800000 (8 MiB) at the top of the first GiB reserved for the VideoCore firmware
             */
            .base = 0x80000,
            .size = 0x40000000 - 0x80000 - 0x800000,
        },
        {
            .base = 0x40000000,
            .size = (RPI5_MEM_GB - 1) * 0x40000000ULL,
        },
    },

    .console = {
        .base = 0x107d001000,
    },

    .arch = {
        .gic = {
            .gicd_addr = 0x107fff9000,
            .gicc_addr = 0x107fffa000,
            .gich_addr = 0x107fffc000,
            .gicv_addr = 0x107fffe000,
            .maintenance_id = 25,
        },
    },
};
