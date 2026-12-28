/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <platform.h>

struct platform platform = {

    .cpu_num = 4,

    .region_num = 1,
    .regions = (struct mem_region[]) {
        {
            /**
             * The board has 2 GiB of DRAM starting at 0x0. OpenSBI is loaded at 0x0 and the
             * first 2 MiB are left to it.
             */
            .base = 0x200000,
            .size = 0x7fe00000,
        },
    },

    .arch = {
        /* Supervisor-level APLIC domain and interrupt files. */
        .irqc.aia.aplic.base = 0xe4408000,
        .irqc.aia.imsic.base = 0xc4100000,
        .irqc.aia.imsic.num_msis = 63,
        /* riscv,guest-index-bits = <2>: three guest interrupt files per hart. */
        .irqc.aia.imsic.num_guest_files = 3,
    },

};
