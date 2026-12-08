/* SPDX-License-Identifier: Apache-2.0
 * RK3588 UART2 8250: DW APB UART registers are 32-bit with stride 4.
 * AUDIT-ONLY: DT reports UART2 disabled. Ownership, baud and clocks unverified.
 */
#ifndef RK3588_AD_C58_BAO_PLATFORM_H
#define RK3588_AD_C58_BAO_PLATFORM_H
#define UART8250_REG_WIDTH 4
#include <drivers/8250_uart.h>
#endif
