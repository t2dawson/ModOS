# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 4 User Application Module: 05_swtimer_isr_demo
#
# Demonstrates kernel/swtimer_isr across both MOD_KERNEL=baremetal and
# MOD_KERNEL=rtos (sched_rr) configurations. modos_define_app enforces Layer 4
# isolation (modos_inc/layer4 ONLY).

modos_define_app(
    NAME 05_swtimer_isr_demo
    SOURCES main.c
)
