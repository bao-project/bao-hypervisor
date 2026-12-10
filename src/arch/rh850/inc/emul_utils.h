/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#ifndef __EMUL_UTILS_H__
#define __EMUL_UTILS_H__

#include <bao.h>
#include <cpu.h>
#include <emul.h>
#include <vm.h>

/**
 * Emulate an access the device ignores, such as one to reserved space or to a resource the VM was
 * not given: a load reads 0, a bit operation finds the bit clear (so it sets PSW.Z), and nothing
 * is stored.
 */
static inline void emul_arch_ignore_access(struct emul_access* acc)
{
    if (emul_arch_is_bwop(&acc->arch)) {
        uint8_t zero = 0;
        emul_arch_bwop_emul_acc(&acc->arch, &zero);
    } else if (!acc->write) {
        vcpu_writereg(cpu()->vcpu, acc->reg, 0);
    }
}

#endif /* __EMUL_UTILS_H__ */
