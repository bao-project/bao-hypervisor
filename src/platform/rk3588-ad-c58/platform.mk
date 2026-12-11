## SPDX-License-Identifier: Apache-2.0
## Copyright (c) Bao Project and Contributors. All rights reserved.

ARCH := armv8
CPU := cortex-a55
GIC_VERSION := GICV3

drivers = 8250_uart
platform_description := rk3588_ad_c58_desc.c
platform-cflags = -mtune=$(CPU)
