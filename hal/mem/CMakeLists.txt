# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 1 Exclusive System HAL Module: Memory Protection & Domains (hal_mem)
#
# Claims PROVIDES_EXCLUSIVE HAL_MEM so include/hal/hal_mem.h switches cleanly
# via MOD_HAS_HAL_MEM and conflicting memory HALs fail at configure time.

modos_define_hal(
    NAME hal_mem
    PROVIDES_EXCLUSIVE HAL_MEM
    SOURCES hal_mem.c
)
