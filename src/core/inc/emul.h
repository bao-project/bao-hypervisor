/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#ifndef __EMUL_H__
#define __EMUL_H__

#include <bao.h>
#include <bit.h>
#include <list.h>
#include <arch/emul.h>

struct emul_access {
    vaddr_t addr;
    bool write;
    bool sign_ext;
    size_t width;
    unsigned long reg;
    unsigned long reg_high;
    bool multi_reg;
    size_t reg_width;
    struct emul_access_arch arch;
};

typedef bool (*emul_handler_t)(struct emul_access*);

struct emul_mem {
    node_t node;
    vaddr_t va_base;
    size_t size;
    emul_handler_t handler;
};

struct emul_reg {
    node_t node;
    vaddr_t addr;
    emul_handler_t handler;
};

static inline unsigned long emul_truncate(unsigned long val, size_t width)
{
    return (width < sizeof(val)) ? bit_extract(val, 0, width * 8) : val;
}

/* Extend the low width bytes of val to reg_width bytes, and zero the bytes above. */
static inline unsigned long emul_extend_load(unsigned long val, size_t width, size_t reg_width,
    bool sign_ext)
{
    unsigned long ext_val = emul_truncate(val, width);

    if (sign_ext && (width < sizeof(val)) && (bit_get(ext_val, (width * 8) - 1) != 0)) {
        ext_val |= ~BIT_MASK(0, width * 8);
    }

    return emul_truncate(ext_val, reg_width);
}

#endif /* __EMUL_H__ */
