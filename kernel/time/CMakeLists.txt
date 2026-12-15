# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 2 Exclusive Kernel Module: Modular Timekeeping & Sleep Subsystem (time)
#
# Claims PROVIDES_EXCLUSIVE TIME so MOD_HAS_TIME controls os_get_ticks(),
# os_sleep_ms(), and k_time_register_listener().

modos_define_kernel(
    NAME time
    PROVIDES_EXCLUSIVE TIME
    SOURCES time.c
)
