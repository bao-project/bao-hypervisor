## SPDX-License-Identifier: Apache-2.0
## Copyright (c) Bao Project and Contributors. All rights reserved.

drivers = 8250_uart
platform_description := rk3588_ad_c58_desc.c
platform-cflags = -mtune=$(CPU)
