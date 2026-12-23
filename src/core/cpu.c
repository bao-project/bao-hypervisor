/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <cpu.h>
#include <interrupts.h>
#include <platform.h>
#include <vm.h>
#include <fences.h>

struct cpu_synctoken cpu_glb_sync = { .ready = false };

extern cpu_msg_handler_t ipi_cpumsg_handlers[];
extern size_t _ipi_cpumsg_handlers_id_start[];
extern size_t _ipi_cpumsg_handlers_id_end[];
static size_t ipi_cpumsg_handler_num;

struct cpuif cpu_interfaces[PLAT_CPU_NUM];

_Static_assert(PLAT_CPU_NUM <= sizeof(cpumap_t) * 8, "PLAT_CPU_NUM exceeds the bits of cpumap_t");

_Noreturn void cpu_panic(void)
{
    while (true) { }
}

static size_t nested_append_str(char* dst, size_t pos, const char* str)
{
    while (*str != '\0') {
        dst[pos++] = *str++;
    }
    return pos;
}

static size_t nested_append_hex(char* dst, size_t pos, unsigned long val)
{
    static const char hex[] = "0123456789abcdef";
    char digits[sizeof(unsigned long) * 2];
    size_t dlen = 0;

    dst[pos++] = '0';
    dst[pos++] = 'x';
    do {
        digits[dlen++] = hex[val & 0xfUL];
        val >>= 4;
    } while (val != 0UL);
    while (dlen > 0) {
        dst[pos++] = digits[--dlen];
    }
    return pos;
}

/**
 * Entered on a nested hypervisor trap after the per-CPU trap depth exceeded 1. Avoids console_lock,
 * vsnprintk() and cpu_panic() so that a fault inside the abort dump or console path still prints a
 * minimal diagnostic and parks without looping.
 */
_Noreturn void cpu_nested_hyp_trap(unsigned long pc, unsigned long cause)
{
    char msg[128];
    char digits[20];
    cpuid_t id = cpu()->id;
    size_t pos = 0;
    size_t dlen = 0;

    pos = nested_append_str(msg, pos, "BAO ERROR: cpu");
    do {
        digits[dlen++] = (char)('0' + (id % 10UL));
        id /= 10UL;
    } while (id != 0UL);
    while (dlen > 0) {
        msg[pos++] = digits[--dlen];
    }
    pos = nested_append_str(msg, pos, " nested hypervisor trap (pc=");
    pos = nested_append_hex(msg, pos, pc);
    pos = nested_append_str(msg, pos, ", cause=");
    pos = nested_append_hex(msg, pos, cause);
    pos = nested_append_str(msg, pos, ") - PANIC\n");

    console_write_emergency(msg, pos);

    while (true) { }
}

void cpu_init(cpuid_t cpu_id)
{
    cpu()->id = cpu_id;
    cpu()->hyp_trap_depth = 0;
    cpu()->handling_msgs = false;
    cpu()->interface = cpu_if(cpu()->id);

    cpu_arch_init(cpu_id, img_addr);

    CQ_INIT(cpu()->interface, msgs);

    if (cpu_is_master()) {
        cpu_sync_init(&cpu_glb_sync, platform.cpu_num);

        ipi_cpumsg_handler_num =
            (size_t)(_ipi_cpumsg_handlers_id_end - _ipi_cpumsg_handlers_id_start);
        for (size_t i = 0; i < ipi_cpumsg_handler_num; i++) {
            ((size_t*)_ipi_cpumsg_handlers_id_start)[i] = i;
        }
    }

    cpu_sync_barrier(&cpu_glb_sync);
}

void cpu_send_msg(cpuid_t trgtcpu, struct cpu_msg* msg)
{
    struct cpuif* trgt_if = cpu_if(trgtcpu);
    bool ok = trgt_if != NULL && circular_queue_push(&trgt_if->msgs, msg);
    if (ok) {
        fence_sync_write();
        interrupts_cpu_sendipi(trgtcpu);
    } else {
        WARNING("Can't add message to target cpu (%lu) interface\n", trgtcpu);
    }
}

bool cpu_get_msg(struct cpu_msg* msg)
{
    return circular_queue_pop(&cpu()->interface->msgs, msg);
}

void cpu_msg_handler(void)
{
    cpu()->handling_msgs = true;
    struct cpu_msg msg;
    while (cpu_get_msg(&msg)) {
        if (msg.handler < ipi_cpumsg_handler_num && ipi_cpumsg_handlers[msg.handler]) {
            ipi_cpumsg_handlers[msg.handler](msg.event, msg.data);
        }
    }
    cpu()->handling_msgs = false;
}

void cpu_standby(void)
{
    cpu_arch_standby();

    /**
     * Should not return here. cpu should "wake up" from standby in cpu_standby_wakeup with a
     * rewinded stack.
     */
    ERROR("Spurious standby wake up\n");
}

void cpu_powerdown(void)
{
    cpu_arch_powerdown();

    /**
     * Should not return here. cpu should "wake up" from powerdown in cpu_powerdown_wakeup with a
     * rewinded stack.
     */
    ERROR("Spurious powerdown wake up\n");
}

void cpu_standby_wakeup(void)
{
    if (interrupts_ipi_check()) {
        interrupts_ipi_clear();
        cpu_msg_handler();
    }

    if (cpu()->vcpu != NULL) {
        vcpu_run(cpu()->vcpu);
    } else {
        cpu_standby();
    }
}

void cpu_powerdown_wakeup(void)
{
    if (interrupts_ipi_check()) {
        interrupts_ipi_clear();
        cpu_msg_handler();
    }

    if (cpu()->vcpu != NULL) {
        vcpu_run(cpu()->vcpu);
    } else {
        cpu_powerdown();
    }
}
