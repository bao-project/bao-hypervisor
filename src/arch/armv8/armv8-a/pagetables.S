/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <arch/page_table.h>

.section .glb_page_tables, "aw", %nobits

.globl root_l1_pt
.balign PAGE_SIZE, 0
root_l1_pt:
    .skip PAGE_SIZE

.globl root_l2_pt
.balign PAGE_SIZE, 0
root_l2_pt:
    .skip PAGE_SIZE

.globl root_l3_pt
.balign PAGE_SIZE, 0
root_l3_pt:
    .skip PAGE_SIZE

.globl root_l1_flat_pt
.balign PAGE_SIZE, 0
root_l1_flat_pt:
    .skip PAGE_SIZE

#if defined(BAO_RK3588_CPU0_SMOKE_STOP_BEFORE_GIC)
/* Single debug-only second-level table. Identity-map UART2's 2 MiB
 * device region while testing EL2 page table handoff. Not a guest mapping. */
.globl root_l2_uart_probe_pt
.balign PAGE_SIZE, 0
root_l2_uart_probe_pt:
    .skip PAGE_SIZE

#endif
