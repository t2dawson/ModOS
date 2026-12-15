# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Board module defaults for TI LM3S6965EVB (Cortex-M3 / QEMU lm3s6965evb).
# Sourced by modos_define_board() relative to ${CMAKE_CURRENT_SOURCE_DIR};
# overridable via board .conf or CLI -D flags.
modos_set_default(TARGET_ARCH "arm-cm3")
modos_set_default(TARGET_SOC "lm3s6965")
modos_set_default(CPU_FLAGS "-mcpu=cortex-m3 -mthumb")
modos_set_default(CONFIG_SYSCLK_HZ 12000000)
