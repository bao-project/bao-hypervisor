#ifndef R19_GUEST_H
#define R19_GUEST_H
#include <bao.h>
#include <interrupts.h>
struct vm;
bool r19_control_arm(void);
bool r19_control_test(void);
bool r19_guest_diag_attach(struct vm*);
void r19_guest_enter(void);
void r21_pcie_handoff_probe(void);
bool r19_guest_hvc(uint64_t,size_t);
void r19_guest_irq27(void);
void r19_pcie_irq_seen(void);
bool r19_guest_doorbell(void);
bool r19_guest_reply_doorbell(void);
void r19_ipc_delivered(size_t,size_t,irqid_t);
void r19_ipi_seen(void);
#endif
