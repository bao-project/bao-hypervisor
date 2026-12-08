/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <drivers/8250_uart.h>

void uart_init(volatile struct uart8250_hw* uart)
{
    /* set baudrate */
    uart->lcr |= UART8250_LCR_DLAB;
    /**
     * should set dll and dlh, to simplify instead lets assume the firmware did this for us.
     * TODO: we should add uart clk and baudrate info to platform descrption and use this to
     * calculate this values in runtime.
     */
    uart->lcr &= (uart8250_reg_t)~UART8250_LCR_DLAB;

    /* configure 8n1 */
    uart->lcr = UART8250_LCR_8BIT;

    /* disable interrupts */
    uart->ier = 0;

    /* no modem */
    uart->mcr = 0;

    /* clear status */
    (void)uart->lsr;
    uart->msr = 0;
}

void uart_enable(volatile struct uart8250_hw* uart)
{
#ifdef UART8250_XSCALE
    /**
     * XScale/PXA-style ports gate the whole UART on the IER Unit Enable (UUE) bit, so it must be
     * set for the unit to operate.
     */
    uart->ier |= UART8250_IER_UUE;
#endif
    uart->fcr = UART8250_FCR_EN;
}

void uart_putc(volatile struct uart8250_hw* uart, int8_t c)
{
#if defined(BAO_RK3588_CPU0_SMOKE_STOP_BEFORE_GIC)
    /* The diagnostic image inherits UART clock/divisor state from U-Boot.
     * Bound TX polling so a missing clock cannot deadlock the smoke test. */
    for (unsigned int i = 0; i < 16384; i++) {
        if (uart->lsr & UART8250_LSR_THRE) {
            uart->thr = (uart8250_reg_t)c;
            return;
        }
    }
    return;
#else
    while (!(uart->lsr & UART8250_LSR_THRE)) { }
    uart->thr = (uart8250_reg_t)c;
#endif
}
