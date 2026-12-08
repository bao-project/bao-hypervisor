/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#ifndef __ASM_H__
#define __ASM_H__

#ifdef __ASSEMBLER__
// clang-format off

#ifdef __GCC_HAVE_DWARF2_CFI_ASM
#define CFI_STARTPROC .cfi_startproc
#define CFI_ENDPROC   .cfi_endproc
.cfi_sections .debug_frame
#else
#define CFI_STARTPROC
#define CFI_ENDPROC
#endif

#define FUNC(name)          \
    .globl name;            \
    .type name, %function;  \
    CFI_STARTPROC;          \
name:

#define ENDFUNC(name)       \
    CFI_ENDPROC;            \
    .size name, . - name

// clang-format on
#endif /* __ASSEMBLER__ */

#endif /* __ASM_H__ */
