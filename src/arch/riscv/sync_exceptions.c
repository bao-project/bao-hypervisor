/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <bao.h>
#include <cpu.h>
#include <vm.h>
#include <arch/encoding.h>
#include <arch/csrs.h>
#include <arch/instructions.h>

/**
 * VM_EXIT stores x1 to x31 and not x0, so gprs[0] holds x1. HYP_GPRS_X1 is a register number, the
 * number of the register in gprs[0], not an index into gprs: gprs[n - HYP_GPRS_X1] is x<n>.
 */
#define HYP_GPRS_X1    (1)
#define HYP_GPRS_X_NUM (31)

static void internal_exception_handler(unsigned long gprs[])
{
    for (size_t i = 0; i < HYP_GPRS_X_NUM; i++) {
        console_printk("x%zu:\t\t0x%0lx\n", i + HYP_GPRS_X1, gprs[i]);
    }
    console_printk("sstatus:\t0x%0lx\n", csrs_sstatus_read());
    console_printk("scause:\t\t0x%0lx\n", csrs_scause_read());
    console_printk("stval:\t\t0x%0lx\n", csrs_stval_read());
    console_printk("sepc:\t\t0x%0lx\n", csrs_sepc_read());
    ERROR("cpu%lu internal hypervisor abort - PANIC\n", cpu()->id);
}

static uint32_t read_ins(uintptr_t ins_addr)
{
    uint32_t ins = 0;

    if (ins_addr & 0x1) {
        ERROR("trying to read guest unaligned instruction\n");
    }

    /**
     * Read 16 bits at a time to make sure the access is aligned. If the instruction is not
     * compressed, read the following 16-bits.
     */
    ins = (uint32_t)hlvxhu(ins_addr);
    if ((ins & 0x3) == 3) {
        ins |= ((uint32_t)hlvxhu(ins_addr + 2)) << 16;
    }

    return ins;
}

typedef size_t (*sync_handler_t)(void);

extern size_t sbi_vs_handler(void);

static inline bool ins_ldst_decode(vaddr_t ins, struct emul_access* emul)
{
    if (INS_COMPRESSED(ins)) {
        if (INS_C_OPCODE(ins) != MATCH_C_LOAD && INS_C_OPCODE(ins) != MATCH_C_STORE) {
            return false;
        }

        emul->width = 4;
        emul->reg_width = REGLEN;
        emul->write = (INS_C_OPCODE(ins) == MATCH_C_STORE);
        emul->reg = INS_C_RD_RS2(ins) + 8;
        emul->sign_ext = true;
    } else {
        if (INS_OPCODE(ins) != MATCH_LOAD && INS_OPCODE(ins) != MATCH_STORE) {
            return false;
        }

        unsigned funct3 = INS_FUNCT3(ins);
        emul->width = (funct3 & 3) == 0 ? 1 : (funct3 & 3) == 1 ? 2 : (funct3 & 3) == 2 ? 4 : 8;
        emul->reg_width = REGLEN;
        emul->write = (INS_OPCODE(ins) == MATCH_STORE);
        emul->reg = emul->write ? INS_RS2(ins) : INS_RD(ins);
        emul->sign_ext = !(funct3 & 0x4);
    }

    return true;
}

static inline bool is_pseudo_ins(uint32_t ins)
{
    return ins == TINST_PSEUDO_STORE || ins == TINST_PSEUDO_LOAD;
}

static size_t guest_page_fault_handler(void)
{
    vaddr_t addr = (csrs_htval_read() << 2) | (csrs_stval_read() & 0x3);

    emul_handler_t handler = vm_emul_get_mem(cpu()->vcpu->vm, addr);
    if (handler != NULL) {
        unsigned long ins = csrs_htinst_read();
        size_t ins_size;
        if (ins == 0) {
            /**
             * If htinst does not provide information about the trap, we must read the instruction
             * from the guest's memory manually.
             */
            vaddr_t ins_addr = csrs_sepc_read();
            ins = read_ins(ins_addr);
            ins_size = INS_SIZE(ins);
        } else if (is_pseudo_ins((uint32_t)ins)) {
            // TODO: we should reinject this in the guest as a fault access
            ERROR("fault on 1st stage page table walk\n");
        } else {
            /**
             * If htinst is valid and is not a pseudo isntruction make sure the opcode is valid
             * even if it was a compressed instruction, but before save the real instruction size.
             */
            ins_size = TINST_INS_SIZE(ins);
            ins = ins | 0x2;
        }

        struct emul_access emul;
        if (!ins_ldst_decode(ins, &emul)) {
            ERROR("cant decode ld/st instruction\n");
        }
        emul.addr = addr;

        /**
         * TODO: check if the access is aligned. If not, inject an exception in the vm.
         */

        if (handler(&emul)) {
            /**
             * Loaded values are written by handlers without sign extension. A Remote I/O
             * read only completes later, and applies sign extension then.
             */
            if (!emul.write) {
                unsigned long val = vcpu_readreg(cpu()->vcpu, emul.reg);
                vcpu_writereg(cpu()->vcpu, emul.reg,
                    emul_extend_load(val, emul.width, emul.reg_width, emul.sign_ext));
            }
            return ins_size;
        } else {
            ERROR("emulation handler failed (0x%lx at 0x%lx)\n", (unsigned long)addr,
                csrs_sepc_read());
        }
    } else {
        ERROR("no emulation handler for abort(0x%lx at 0x%lx)\n", (unsigned long)addr,
            csrs_sepc_read());
    }
}

sync_handler_t sync_handler_table[] = {
    [SCAUSE_CODE_ECV] = sbi_vs_handler,
    [SCAUSE_CODE_LGPF] = guest_page_fault_handler,
    [SCAUSE_CODE_SGPF] = guest_page_fault_handler,
};

static const size_t sync_handler_table_size = sizeof(sync_handler_table) / sizeof(sync_handler_t);

void sync_exception_handler(void);
void sync_exception_handler(void)
{
    size_t pc_step = 0;
    unsigned long _scause = csrs_scause_read();

    if (!(csrs_hstatus_read() & HSTATUS_SPV)) {
        internal_exception_handler(&cpu()->vcpu->regs.x[0]);
    }

    // TODO: Do we need to check call comes from VS-mode and not VU-mode or U-mode ?

    if (_scause < sync_handler_table_size && sync_handler_table[_scause]) {
        pc_step = sync_handler_table[_scause]();
    } else {
        ERROR("unknown synchronous exception (%lu)\n", _scause);
    }

    vcpu_writepc(cpu()->vcpu, vcpu_readpc(cpu()->vcpu) + pc_step);
    if (vcpu_arch_is_on(cpu()->vcpu) && !cpu()->vcpu->active) {
        cpu_standby();
    }
}
