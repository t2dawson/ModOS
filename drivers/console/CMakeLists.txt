# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 3 Bus-Agnostic Device Driver Module: System Console (console)
#
# Registers a k_driver_t ("modos,console") via include/kernel/public/device.h
# and communicates strictly over whatever byte-stream bus (`bind->bus_name`)
# the board binding table or DTB provides—zero silicon registers and zero
# bus-controller names in driver code.

modos_define_driver(
    NAME console
    PROVIDES CONSOLE
    SOURCES console.c
)
