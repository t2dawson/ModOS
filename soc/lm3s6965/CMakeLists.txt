# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 0 SoC Module: TI Stellaris LM3S6965
#
# Header-only MMIO register map and stateless inline UART primitives.
# Exports this directory to Layer 0 and Layer 1 only, claiming PROVIDES_EXCLUSIVE SOC.

modos_define_soc(
    NAME lm3s6965
    PROVIDES_EXCLUSIVE SOC
)
