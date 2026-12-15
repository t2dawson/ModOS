# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 2 Exclusive Kernel Module: Device Registry (device)
#
# Claims PROVIDES_EXCLUSIVE DEVICE so include/kernel/public/device.h switches
# between compiled symbols (MOD_HAS_DEVICE == 1) and inline intrusive-list fallbacks.

modos_define_kernel(
    NAME device
    PROVIDES_EXCLUSIVE DEVICE
    SOURCES device.c
)
