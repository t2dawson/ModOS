# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 2 Exclusive Kernel Module: Direct-to-Task Notifications (notify)
#
# Claims PROVIDES_EXCLUSIVE NOTIFY and REQUIRES SCHED so per-task notification
# slots back onto scheduler wait queues (`sched_block_current` /
# `sched_unblock_one`) without modifying `tcb_t` or `sched.h`.

modos_define_kernel(
    NAME notify
    PROVIDES_EXCLUSIVE NOTIFY
    REQUIRES SCHED
    SOURCES notify.c
)
