# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 2 Exclusive Kernel Module: Synchronization Primitives (sync)
#
# Claims PROVIDES_EXCLUSIVE SYNC so configure-time guards and MOD_HAS_SYNC
# enforce a single active synchronization provider for spinlocks, counting
# semaphores, and priority-inheritance mutexes without hardcoded module lists.

modos_define_kernel(
    NAME sync
    PROVIDES_EXCLUSIVE SYNC
    SOURCES sync.c
)
