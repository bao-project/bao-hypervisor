/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved
 */

#ifndef __PLAT_CPU_EXT_H__
#define __PLAT_CPU_EXT_H__

/*
 * Extensions of the AX66 harts that Bao tracks, taken from the vendor device tree
 * (rv64imadcbvh, plus zicbom, zicboz, svpbmt, smstateen, smaia, ssaia, sscsrind, sstc, ...).
 *
 * The harts also implement pointer masking (Ssnpm). Bao has no support for it, so henvcfg.PMM
 * stays zero and guests must not be told about it: remove ssnpm, smnpm and supm from the guest
 * device tree.
 */
#define CPU_EXT_SSTC      1 /* supervisor timer (stimecmp) */
#define CPU_EXT_F         1 /* f + d: guests use the FPU (sstatus.FS) */
#define CPU_EXT_V         1 /* vector unit (sstatus.VS) */
#define CPU_EXT_ZICBOM    1 /* cbo.clean, cbo.flush and cbo.inval */
#define CPU_EXT_ZICBOZ    1 /* cbo.zero */
#define CPU_EXT_SVPBMT    1 /* page-based memory types */
#define CPU_EXT_SSSTATEEN 1 /* smstateen + H: hstateen CSRs */
#define CPU_EXT_SSCSRIND  1 /* indirect CSRs (siselect/sireg), required by AIA */
#define CPU_EXT_C         1 /* hstateen0.C: guests access the Andes custom CSRs */

#endif
