# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 2 Exclusive Kernel Module: RTOS Boot Entry (boot_rtos)
#
# Claims PROVIDES_EXCLUSIVE BOOT so boot_rtos and boot_baremetal can never be
# accidentally linked together.

modos_define_kernel(
    NAME boot_rtos
    PROVIDES_EXCLUSIVE BOOT
    SOURCES boot_rtos.c
)
