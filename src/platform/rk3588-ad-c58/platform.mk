## SPDX-License-Identifier: Apache-2.0
## AD-C58 R21 reference target for the CPU0/CPU3 dual-guest test profile.
## Booted with stock U-Boot and separately loaded guest images.
ARCH:=armv8
CPU:=cortex-a55
GIC_VERSION:=GICV3
drivers = 8250_uart
platform_description:=desc.c
platform-cppflags = -DBAO_RK3588_CPU0_SMOKE_STOP_BEFORE_GIC=1 -DBAO_CPU0_LINUX_LOCAL_GIC=1 -DBAO_LINUX_RECOVERY=1
platform-cflags = -mtune=$(CPU)
platform-asflags =
platform-ldflags =
