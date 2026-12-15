/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef BOARD_H
#define BOARD_H

/*
 * Capability: PROVIDES_EXCLUSIVE BOARD
 *
 * Layer 0 Board Support Contract Header.
 *
 * Visibility: Staged into modos_inc/layer0 and modos_inc/layer1 ONLY.
 * Layer 2 (kernel/), Layer 3 (drivers/), and Layer 4 (examples/) must never
 * include this header directly.
 *
 * Purpose:
 *   Centralizes inclusion of the active board's `board_config.h`, validates
 *   mandatory board timing constants (`BOARD_SYSCLK_HZ`, `CONFIG_SYS_TICK_HZ`)
 *   at compile time, and declares the optional board-level pinmux/power hook.
 */

#include "modos_autoconf.h"
#include "board_config.h"

#if !defined(BOARD_SYSCLK_HZ) || (BOARD_SYSCLK_HZ <= 0)
#error "Active board_config.h (PROVIDES_EXCLUSIVE BOARD) must define BOARD_SYSCLK_HZ > 0"
#endif

#if !defined(CONFIG_SYS_TICK_HZ) || (CONFIG_SYS_TICK_HZ <= 0)
#error "Board/system configuration must define CONFIG_SYS_TICK_HZ > 0"
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Optional board-level pinmux / external regulator initialization hook. */
__attribute__((weak)) void __board_init(void);

static inline void __board_early_init(void)
{
	if (__board_init != (void (*)(void))0) {
		__board_init();
	}
}

#ifdef __cplusplus
}
#endif

#endif /* BOARD_H */
