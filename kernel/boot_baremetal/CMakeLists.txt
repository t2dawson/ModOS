# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 2 Exclusive Kernel Module: Bare-Metal Boot Entry (boot_baremetal)
#
# Claims PROVIDES_EXCLUSIVE BOOT so boot_baremetal and boot_rtos can never be
# accidentally linked together.

modos_define_kernel(
    NAME boot_baremetal
    PROVIDES_EXCLUSIVE BOOT
    SOURCES boot_baremetal.c
)
