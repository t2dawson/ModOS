# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 2 Exclusive Kernel Module: Generic Peripheral Bus Router (bus)
#
# Bridges os_bus_* handles (include/kernel/public/bus.h) to Layer 1 hal_bus_dev_t
# instances (include/hal/hal_bus.h) with O(1) cached handle dispatch.

modos_define_kernel(
    NAME bus
    PROVIDES_EXCLUSIVE BUS
    SOURCES bus.c
)
