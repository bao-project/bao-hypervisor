#ifndef BAO_GUEST_RECOVERY_H
#define BAO_GUEST_RECOVERY_H

_Noreturn void rk3588_guest_recovery(void);
struct vm;
bool rk3588_guest_diag_attach(struct vm* vm);

#endif
