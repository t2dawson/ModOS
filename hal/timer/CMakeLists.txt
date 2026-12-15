# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 1 Exclusive System HAL Module: Portable System & Tickless Timer (hal_timer)
#
# Claims PROVIDES_EXCLUSIVE HAL_TIMER so include/hal/hal_timer.h switches between
# compiled symbols (MOD_HAS_HAL_TIMER == 1) and static inline pass-throughs, and
# two system timer HAL modules can never collide.

modos_define_hal(
    NAME hal_timer
    PROVIDES_EXCLUSIVE HAL_TIMER
    SOURCES hal_timer.c
)
