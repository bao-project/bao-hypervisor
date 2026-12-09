/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#ifndef __PLAT_PLATFORM_H__
#define __PLAT_PLATFORM_H__

/* RK3588 UART2 uses 32-bit registers with a stride of four bytes. */
#define UART8250_REG_WIDTH (4)

#include <drivers/8250_uart.h>

#endif /* __PLAT_PLATFORM_H__ */
