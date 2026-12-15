# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 2 Exclusive Kernel Module: Inter-Task Communication (ipc)
#
# Claims PROVIDES_EXCLUSIVE IPC so configure-time guards and MOD_HAS_IPC
# enforce a single active IPC provider for fixed-size message queues
# (`k_msgq_t`) without hardcoded module lists.

modos_define_kernel(
    NAME ipc
    PROVIDES_EXCLUSIVE IPC
    SOURCES ipc.c
)
