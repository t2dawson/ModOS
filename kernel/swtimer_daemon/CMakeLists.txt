# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 2 Exclusive Kernel Module: Software Timer Daemon (swtimer_daemon)
#
# Claims PROVIDES_EXCLUSIVE SWTIMER and REQUIRES SCHED TIME so timer
# callbacks always execute safely in a dedicated kernel daemon task context
# rather than inside SysTick ISR.

modos_define_kernel(
    NAME swtimer_daemon
    PROVIDES_EXCLUSIVE SWTIMER
    REQUIRES SCHED TIME
    SOURCES swtimer_daemon.c
)
