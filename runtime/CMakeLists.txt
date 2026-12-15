# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 0 Runtime Startup Module (runtime/)
#
# Language-agnostic runtime module (implementable in Assembly, C, C++20, or
# #![no_std] Rust). Kept separate from Reset_Handler/startup.c to support future
# non-XIP RAM-loaded targets. Strictly STATIC; claims PROVIDES_EXCLUSIVE RUNTIME.

modos_define_runtime(
    NAME runtime
    PROVIDES_EXCLUSIVE RUNTIME
    SOURCES runtime.c
)
