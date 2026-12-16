# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 2 Exclusive Kernel Module: Direct-ISR Software Timers (swtimer_isr)
#
# Claims PROVIDES_EXCLUSIVE SWTIMER and REQUIRES TIME (zero SCHED dependency),
# executing callbacks directly inside the kernel/time tick listener for minimal
# footprint in both bare-metal and RTOS configurations.

modos_define_kernel(
    NAME swtimer_isr
    PROVIDES_EXCLUSIVE SWTIMER
    REQUIRES TIME
    SOURCES swtimer_isr.c
)
