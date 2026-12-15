# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 4 User Application Module: 02_baremetal_uart
#
# Deployment mode (STATIC vs DYNAMIC) is controlled strictly by the active .conf
# file. modos_define_app enforces Layer 4 isolation (modos_inc/layer4 ONLY).

modos_define_app(
    NAME 02_baremetal_uart
    SOURCES main.c
)
