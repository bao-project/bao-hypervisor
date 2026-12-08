/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#ifndef __CPU_H__
#define __CPU_H__

#include <bao.h>
#include <arch/cpu.h>
#include <platform_defs.h>
#include <r8_smp.h>

#include <spinlock.h>
#include <mem.h>
#include <circular_queue.h>

#ifndef __ASSEMBLER__

struct cpu_msg {
    uint32_t handler;
    uint32_t event;
    uint64_t data;
};

/*
 * Default keeps struct cpuif within a single 4K page:
 *   253 * sizeof(struct cpu_msg) + sizeof(struct circular_queue)
 *   = 253 * 16 + 48 = 4096 bytes
 *
 * Override on platforms with tighter memory constraints or that need a
 * deeper queue, e.g. -DIPI_MAX_EVENTS=64.
 */
#define IPI_MAX_EVENTS_DEFAULT (253)
#ifndef IPI_MAX_EVENTS
#define IPI_MAX_EVENTS IPI_MAX_EVENTS_DEFAULT
#endif

_Static_assert((IPI_MAX_EVENTS) > 0 && (IPI_MAX_EVENTS) < INT_MAX,
    "IPI_MAX_EVENTS must be positive and fit the int indexes of the message queue");

struct cpuif {
    CQ_DEFINE(struct cpu_msg, msgs, IPI_MAX_EVENTS);
} __attribute__((aligned(PAGE_SIZE)));

struct vcpu;

struct cpu {
    cpuid_t id;

    bool handling_msgs;

    struct addr_space as;

    struct vcpu* vcpu;

    struct cpu_arch arch;

    struct cpuif* interface;

    uint8_t stack[STACK_SIZE] __attribute__((aligned(PAGE_SIZE)));

} __attribute__((aligned(PAGE_SIZE)));

_Static_assert((STACK_SIZE % SP_ALIGNMENT) == 0, "STACK_SIZE must be a multiple of SP_ALIGNMENT");

bool cpu_try_send_msg(cpuid_t trgtcpu, struct cpu_msg* msg);
void cpu_send_msg(cpuid_t cpu, struct cpu_msg* msg);

typedef void (*cpu_msg_handler_t)(uint32_t event, uint64_t data);

#define CPU_MSG_HANDLER(handler, handler_id)                           \
    __attribute__((section(".ipi_cpumsg_handlers"),                    \
        used)) cpu_msg_handler_t __cpumsg_handler_##handler = handler; \
    __attribute__((section(".ipi_cpumsg_handlers_id"), used)) volatile const size_t handler_id;

struct cpu_synctoken {
    spinlock_t lock;
    volatile size_t n;
    volatile bool ready;
    volatile size_t count;
};

extern struct cpu_synctoken cpu_glb_sync;

void cpu_init(cpuid_t cpu_id);
void cpu_send_msg(cpuid_t cpu, struct cpu_msg* msg);
bool cpu_get_msg(struct cpu_msg* msg);
void cpu_msg_handler(void);
void cpu_msg_set_handler(cpuid_t id, cpu_msg_handler_t handler);
void cpu_standby(void);
void cpu_powerdown(void);
void cpu_standby_wakeup(void);
void cpu_powerdown_wakeup(void);

void cpu_arch_init(cpuid_t cpu_id, paddr_t load_addr);
void cpu_arch_standby(void);
void cpu_arch_powerdown(void);

extern struct cpuif cpu_interfaces[];
static inline struct cpuif* cpu_if(cpuid_t cpu_id)
{
    return cpu_id < PLAT_CPU_NUM ? &cpu_interfaces[cpu_id] : NULL;
}

static inline bool cpu_is_master(void)
{
    return cpu()->id == CPU_MASTER;
}

static inline void cpu_sync_init(struct cpu_synctoken* token, size_t n)
{
    token->lock = SPINLOCK_INITVAL;
    token->n = n;
    token->count = 0;
    __atomic_store_n(&token->ready, true, __ATOMIC_RELEASE);
}

static inline void cpu_sync_barrier(struct cpu_synctoken* token)
{
    // TODO: no fence/barrier needed in this function?

    size_t next_count = 0;

    while (!__atomic_load_n(&token->ready, __ATOMIC_ACQUIRE)) { r8_wait_poll(); }

    spin_lock(&token->lock);
    token->count++;
    next_count = ALIGN(token->count, token->n);
    spin_unlock(&token->lock);

    while (__atomic_load_n(&token->count, __ATOMIC_ACQUIRE) < next_count) { r8_wait_poll(); }
}

static inline void cpu_sync_and_clear_msgs(struct cpu_synctoken* token)
{
    size_t next_count = 0;

    while (!__atomic_load_n(&token->ready, __ATOMIC_ACQUIRE)) { r8_wait_poll(); }

    spin_lock(&token->lock);
    token->count++;
    next_count = ALIGN(token->count, token->n);
    spin_unlock(&token->lock);

    while (__atomic_load_n(&token->count, __ATOMIC_ACQUIRE) < next_count) {
        r8_wait_poll();
        if (!cpu()->handling_msgs) {
            cpu_msg_handler();
        }
    }

    if (!cpu()->handling_msgs) {
        cpu_msg_handler();
    }

    cpu_sync_barrier(token);
}

#endif /* __ASSEMBLER__ */

#endif /* __CPU_H__ */
