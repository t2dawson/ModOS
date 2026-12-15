/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef BOARD_CONFIG_H
#define BOARD_CONFIG_H

/*
 * Capability: PROVIDES_EXCLUSIVE BOARD
 *
 * Layer 0 Board Configuration: LM3S6965EVB.
 *
 * Holds board-level hardware parameters (oscillator/system clock frequency and
 * default tick rate) separate from SoC register maps and architecture code.
 */
#define BOARD_SYSCLK_HZ 12000000UL

#ifndef CONFIG_SYS_TICK_HZ
#define CONFIG_SYS_TICK_HZ 100UL
#endif

#endif /* BOARD_CONFIG_H */
