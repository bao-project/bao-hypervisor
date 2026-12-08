/* R21: managed logical cores 0/1 are physical CPU0/CPU3.
 * Root DDR: 0x80000000..0x84000000. Guest RAM: 0x90000000..0x98000000
 * and 0x98000000..0xa0000000. This profile has no device passthrough. */
#include <platform.h>

/* CPU0 starts Bao and CPU3 is the secondary core. The RK3588 MPIDR
 * uses Aff1 for the core number, with MT=1 in the observed firmware.
 * The explicit table below maps the two affinities to indices 0 and 1.
 * This reference target leaves the other six cores outside the test.
 */
static size_t cpu0_mpidr_affinity_core_count[1] = { 2 };
/* mpidr_to_cpu_id() runs before the boot path clears BSS (stage L).
 * A zero-only initializer would be emitted into .bss and contain stale RAM
 * at stage B. Keep the architecturally RES1 bit set so this table is emitted
 * into initialized .data; mpidr_to_cpu_id() masks to Aff2:Aff1:Aff0 and still
 * compares this entry as 0x000.
 */
static unsigned long cpu0_mpidr_table[2] = { 0x80000000UL, 0x80000300UL };

struct platform platform = {
    .cpu_num = 2,
    .region_num = 3,
    .regions = (struct mem_region[]) {
        { .base = 0x80000000ULL, .size = 0x04000000ULL },
        { .base = 0x90000000ULL, .size = 0x10000000ULL },
        { .base = 0xa0000000ULL, .size = 0x3024000ULL },
    },
    .console = { .base = 0xFEB50000ULL },
    .arch = {
        .clusters = {
            .num = 1,
            .core_num = cpu0_mpidr_affinity_core_count,
        },
        .mpidr_table = { .table = cpu0_mpidr_table },
        .gic = {
            .gicd_addr = 0xFE600000ULL,
            .gicr_addr = 0xFE680000ULL,
            .maintenance_id = 25,
        },
    },
};
