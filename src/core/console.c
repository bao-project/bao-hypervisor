/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <bao.h>
#include <console.h>

#include <platform.h>
#include <cpu.h>
#include <mem.h>
#include <fences.h>
#include <spinlock.h>
#include <printk.h>
#include <util.h>

#if defined(BAO_RK3588_CPU0_SMOKE_STOP_BEFORE_GIC)
static void rk3588_console_mark(char mark)
{
    volatile unsigned int* const uart_lsr =
        (volatile unsigned int*)(unsigned long)(0xfd8000350014ULL);
    volatile unsigned int* const uart_thr =
        (volatile unsigned int*)(unsigned long)(0xfd8000350000ULL);
    for (unsigned int i = 0; i < 16384; i++) {
        if ((*uart_lsr & 0x20U) != 0U) {
            *uart_thr = (unsigned int)mark;
            __asm__ volatile("dsb sy" ::: "memory");
            break;
        }
    }
}
#define RK3588_CONSOLE_MARK(x) rk3588_console_mark(x)
#else
#define RK3588_CONSOLE_MARK(x) do {} while (0)
#endif

static volatile bao_uart_t* uart;
static bool console_ready = false;
static spinlock_t console_lock = SPINLOCK_INITVAL;

void console_init(void)
{
    if (cpu_is_master()) {
        if ((platform.console.base & PAGE_OFFSET_MASK) != 0) {
            WARNING("console base must be page aligned\n");
        }

        RK3588_CONSOLE_MARK('b');
        uart = (void*)mem_alloc_map_dev(&cpu()->as, SEC_HYP_GLOBAL, INVALID_VA,
            platform.console.base, NUM_PAGES(sizeof(*uart)));
        RK3588_CONSOLE_MARK('c');

        fence_sync_write();

        uart_init(uart);
        RK3588_CONSOLE_MARK('d');
        uart_enable(uart);
        RK3588_CONSOLE_MARK('e');

        console_ready = true;
    }

    cpu_sync_and_clear_msgs(&cpu_glb_sync);
    RK3588_CONSOLE_MARK('f');
}

void console_write(const char* buf, size_t n)
{
    while (!console_ready)
        ;
    for (size_t i = 0; i < n; i++) {
        if (buf[i] == '\n') {
            uart_putc(uart, '\r');
        }
        uart_putc(uart, (int8_t)buf[i]);
    }
}

#define PRINTF_BUFFER_LEN (256)
static char console_bufffer[PRINTF_BUFFER_LEN];

__attribute__((format(printf, 1, 2))) void console_printk(const char* fmt, ...)
{
    va_list args;
    size_t chars_writen;
    const char* fmt_it = fmt;

    va_start(args, fmt);
    spin_lock(&console_lock);
    while (*fmt_it != '\0') {
        chars_writen = vsnprintk(console_bufffer, PRINTF_BUFFER_LEN, &fmt_it, &args);
        console_write(console_bufffer, min(PRINTF_BUFFER_LEN, chars_writen));
    }
    spin_unlock(&console_lock);
    va_end(args);
}
