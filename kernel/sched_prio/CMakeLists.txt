# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 2 Exclusive Kernel Module: O(1) Priority-Based Preemptive Scheduler (sched_prio)
#
# Claims PROVIDES_EXCLUSIVE SCHED so configure-time guards and MOD_HAS_SCHED
# enforce a single active top-level scheduler without module-name regexes.

modos_define_kernel(
    NAME sched_prio
    PROVIDES_EXCLUSIVE SCHED
    SOURCES sched_prio.c
)
