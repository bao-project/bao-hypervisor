/* SPDX-License-Identifier: Apache-2.0
 * AUDIT-ONLY conservative PSCI placeholder borrowed from Bao QEMU port.
 * Actual RK3588 BL31/PSCI power-state encodings NOT YET VERIFIED.
 * Deliberately disables PSCI powerdown at this stage.
 */
#ifndef RK3588_AD_C58_AUDIT_PSCI_H
#define RK3588_AD_C58_AUDIT_PSCI_H
#define PSCI_POWER_STATE_LVL_0            0x0000000
#define PSCI_POWER_STATE_LVL_1            0x1000000
#define PSCI_POWER_STATE_LVL_2            0x2000000
#define PSCI_STATE_TYPE_STANDBY           0x1
#define PSCI_STATE_TYPE_BIT               (1UL << 16)
#define PSCI_STATE_ID_RETENTION           0x2
#define PSCI_STATE_TYPE_POWERDOWN         (PSCI_STATE_TYPE_BIT | PSCI_STATE_ID_RETENTION)
#define PLAT_PSCI_POWERDOWN_NOT_SUPPORTED 1
#endif
