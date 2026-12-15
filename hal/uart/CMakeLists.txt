# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 1 Multi-Instance Peripheral Bus HAL: UART (hal_uart)
#
# Declares additive PROVIDES HAL_UART HAL_BUS (multiple UART/bus controllers
# may coexist, incrementing MOD_COUNT_HAL_UART and MOD_COUNT_HAL_BUS) and
# auto-registers "uart0" into include/hal/hal_bus.h during MOD_INIT_EARLY.

modos_define_hal(
    NAME hal_uart
    PROVIDES HAL_UART HAL_BUS
    SOURCES hal_uart.c
)
