# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 1 Exclusive System HAL Module: Core CPU, IRQ & Context Bridge (hal_cpu)
#
# Claims PROVIDES_EXCLUSIVE HAL_CPU so include/hal/hal_cpu.h switches between
# compiled symbols (MOD_HAS_HAL_CPU == 1) and static inline pass-throughs, and
# two CPU HAL modules can never collide.

modos_define_hal(
    NAME hal_cpu
    PROVIDES_EXCLUSIVE HAL_CPU
    SOURCES hal_cpu.c
)
