# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 2 Kernel Test Probe Module: stage4_irq_probe
#
# Built as a Layer 2 module (modos_define_kernel) so it can legally include
# kernel/internal/time.h to register a SysTick listener via
# k_time_register_listener(), exposing its results to Layer 4 applications
# purely through the public k_dev_find("irq_probe") / ioctl() contract.

modos_define_kernel(
    NAME stage4_irq_probe
    ALLOW_DYNAMIC FALSE
    SOURCES stage4_irq_probe.c
)
