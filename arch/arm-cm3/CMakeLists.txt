# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 0 Architecture Module: ARM Cortex-M3 (ARMv7-M)
#
# Conditional context.s: assembly context switching is compiled ONLY when
# MOD_KERNEL STREQUAL "rtos"; baremetal and raw modes omit context.s cleanly.
# Claims PROVIDES_EXCLUSIVE ARCH so two architecture modules can never collide.

set(_arm_cm3_srcs startup.c)
if(MOD_KERNEL STREQUAL "rtos")
    list(APPEND _arm_cm3_srcs context.s)
endif()

modos_define_arch(
    NAME arm_cm3
    PROVIDES_EXCLUSIVE ARCH
    SOURCES ${_arm_cm3_srcs}
)
