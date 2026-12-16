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

#include <stddef.h>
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
 * Libgcc-free 64-bit unsigned division by a 32-bit divisor (`n / d`, with
 * optional remainder `*out_rem = n % d`). Uses constant shifts by `1` to
 * reduce `n <= UINT32_MAX` before executing native 32-bit `rem32 / d`,
 * avoiding `__aeabi_uldivmod` on 32-bit ARMv7-M targets under `-nostdlib -O0`.
 * Safe for arbitrary `n` up to `UINT64_MAX`.
 */
static inline uint64_t _mod_time_div_u64_u32(uint64_t n,
                                             uint32_t d,
                                             uint32_t *out_rem)
{
	if (d == 0U) {
		if (out_rem != NULL) {
			*out_rem = 0U;
		}
		return 0ULL;
	}

	uint64_t q = 0ULL;
	if (n > (uint64_t)UINT32_MAX) {
		uint64_t denom = (uint64_t)d;
		uint64_t bit = 1ULL;

		while ((denom < n) && ((denom >> 63) == 0ULL)) {
			denom <<= 1;
			bit <<= 1;
		}

		while (n > (uint64_t)UINT32_MAX) {
			if (n >= denom) {
				n -= denom;
				q |= bit;
			}
			if (bit == 1ULL) {
				break;
			}
			denom >>= 1;
			bit >>= 1;
		}
	}

	uint32_t rem32 = (uint32_t)n;
	uint32_t q32 = rem32 / d;
	if (out_rem != NULL) {
		*out_rem = rem32 - (q32 * d);
	}
	return q + (uint64_t)q32;
}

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
uint64_t os_uptime_ns(void);

static inline uint64_t os_uptime_ms(void)
{
	return _mod_time_div_u64_u32(os_uptime_ns(), 1000000U, NULL);
}

#else /* !MOD_HAS_TIME */

#if !defined(CONFIG_SYSCLK_HZ) || (CONFIG_SYSCLK_HZ == 0ULL)
#error "CONFIG_SYSCLK_HZ must be defined by board configuration when kernel/time is omitted"
#endif

static inline mod_tick_t os_get_ticks(void)
{
	return (mod_tick_t)0U;
}

static inline uint64_t os_uptime_ns(void)
{
	return 0ULL;
}

static inline uint64_t os_uptime_ms(void)
{
	return 0ULL;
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
