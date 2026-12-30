## SPDX-License-Identifier: Apache-2.0
## Copyright (c) Bao Project and Contributors. All rights reserved.

# Architecture definition
ARCH:=armv8
# CPU definition
CPU:=cortex-a76

GIC_VERSION:=GICV2
RPI5_MEM_GB ?= 4

drivers = pl011_uart

platform_description:=rpi5_desc.c

# Match the 44 MHz UART10 clock configured by the RPi5 TF-A boot stage.
platform-cppflags = -DRPI5_MEM_GB=$(RPI5_MEM_GB) -DUART_CLK=44000000
platform-cflags = -mtune=$(CPU)
platform-asflags =
platform-ldflags =
