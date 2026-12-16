# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 2 Kernel Test Probe Module: irq_probe
#
# Generic capability-gated SysTick ISR probe combining SYNC, IPC, NOTIFY,
# SWTIMER, and TIME verification via k_dev_find("irq_probe") / ioctl()
# so Layer 4 test apps stay free of kernel/internal headers and share one
# tick-listener slot.

modos_define_kernel(
    NAME irq_probe
    ALLOW_DYNAMIC FALSE
    SOURCES irq_probe.c
)
