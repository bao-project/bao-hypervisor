/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <cpu.h>
#include <r8_smp.h>
#include <platform.h>
#include <arch/psci.h>
#include <arch/sysregs.h>

void cpu_arch_profile_init(cpuid_t cpuid, paddr_t load_addr)
{
    if (cpuid == CPU_MASTER) r8_start_secondary(load_addr);
}

void cpu_arch_profile_standby()
{
    int32_t err = psci_standby();
    if (err) {
        ERROR("PSCI cpu%lu standby failed with error %ld\n", cpu()->id, (long)err);
    }
}

void cpu_arch_profile_powerdown()
{
    int32_t err = psci_power_down();
    if (err) {
        ERROR("PSCI cpu%lu power down failed with error %ld\n", cpu()->id, (long)err);
    }

    /**
     * Power down was sucessful but did not jump to requested entry point. Just return to the
     * architectural
     */
}
