# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 2 Exclusive Kernel Module: Public Console Output Service (io)
#
# Claims PROVIDES_EXCLUSIVE IO so include/kernel/public/io.h switches cleanly
# via MOD_HAS_IO.

modos_define_kernel(
    NAME io
    PROVIDES_EXCLUSIVE IO
    SOURCES io.c
)
