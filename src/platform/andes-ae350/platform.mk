## SPDX-License-Identifier: Apache-2.0
## Copyright (c) Bao Project and Contributors. All rights reserved.

# Andes AE350 platform with a 4-hart AX66 cluster

# Architecture definition
ARCH:=riscv
# CPU definition
CPU:=
# Interrupt controller definition (Advanced Interrupt Architecture: APLIC + IMSIC).
# With AIA the IPIs are MSIs written to the target hart's IMSIC interrupt file.
IRQC:=AIA

# The hypervisor console goes through the SBI console, so the board UART
# (uart16550 at 0xf0300000) can be assigned to a guest.
drivers := sbi_uart

platform_description:=ae350_desc.c

platform-cppflags =
platform-cflags =
platform-asflags =
platform-ldflags =
