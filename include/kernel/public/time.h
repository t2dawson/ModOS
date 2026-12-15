/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef KERNEL_PUBLIC_TIME_H
#define KERNEL_PUBLIC_TIME_H

/*
 * Capability: PROVIDES_EXCLUSIVE TIME
 *
 * Public Kernel API: Timekeeping & Timer-Driven Sleep.
 *
 * Visibility: Layer 2 (kernel/), Layer 3 (drivers/), and Layer 4 (apps/).
 *
 * Two's-complement tick rollover math:
 *   System tick counters wrap modulo 2^32 (or 2^64 when CONFIG_64BIT_TICKS=1).
 *   Comparing timestamps via `(mod_s_tick_t)(now - target) >= 0` remains exact
 *   across counter rollover as long as any single sleep duration does not
 *   exceed half the counter range (`MOD_MAX_SLEEP_TICKS`).
 */

#include <stdint.h>

#include "modos_autoconf.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(CONFIG_64BIT_TICKS) && CONFIG_64BIT_TICKS
typedef uint64_t mod_tick_t;
typedef int64_t  mod_s_tick_t;
#define MOD_MAX_SLEEP_TICKS INT64_MAX
#else
typedef uint32_t mod_tick_t;
typedef int32_t  mod_s_tick_t;
#define MOD_MAX_SLEEP_TICKS INT32_MAX
#endif

/*
 * Capability-gated removability (MOD_HAS_TIME):
 *   - When `MOD_HAS_TIME == 1` (`kernel/time` active), emits extern declarations.
 *   - When `MOD_HAS_TIME == 0`, requires `CONFIG_SYSCLK_HZ` from board
 *     configuration (`modos_autoconf.h`) and implements `os_sleep_ms()` via a
 *     calibrated `nop` delay loop with zero hardcoded clock constants and zero
 *     Layer 0/1 includes.
 */
#if defined(MOD_HAS_TIME) && MOD_HAS_TIME

mod_tick_t os_get_ticks(void);
void os_sleep_ms(uint32_t ms);

#else /* !MOD_HAS_TIME */

#if !defined(CONFIG_SYSCLK_HZ) || (CONFIG_SYSCLK_HZ == 0ULL)
#error "CONFIG_SYSCLK_HZ must be defined by board configuration when kernel/time is omitted"
#endif

static inline mod_tick_t os_get_ticks(void)
{
	return (mod_tick_t)0U;
}

/*
 * Self-contained calibrated nop loop derived strictly from board-exported
 * CONFIG_SYSCLK_HZ (~4 core cycles per iteration).
 */
static inline void os_sleep_ms(uint32_t ms)
{
	const uint32_t iters_per_ms =
		(uint32_t)((CONFIG_SYSCLK_HZ / 1000ULL) / 4ULL);

	for (uint32_t m = 0U; m < ms; ++m) {
		for (uint32_t i = 0U; i < iters_per_ms; ++i) {
			__asm volatile ("nop");
		}
	}
}

#endif /* MOD_HAS_TIME */

#ifdef __cplusplus
}
#endif

#endif /* KERNEL_PUBLIC_TIME_H */
