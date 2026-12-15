/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Capability: PROVIDES_EXCLUSIVE HAL_TIMER
 *
 * Layer 1 Portable System & Tickless Timer HAL (hal/timer/hal_timer.c).
 *
 * Layer boundary: Depends ONLY on standard freestanding headers (<stddef.h>,
 * <stdint.h>), "common/module.h", "modos_autoconf.h", Layer 0 cycle timer
 * primitives ("arch/timer.h"), and Layer 1 contract ("hal/hal_timer.h").
 * ZERO board_config.h or kernel/ includes.
 *
 * Design highlights:
 *   - Portable across Cortex-M3 (24-bit SysTick), ARM64, and RISC-V: converts
 *     between OS ticks and Layer 0 hardware timer cycles using
 *     __arch_timer_freq_hz() and ARCH_TIMER_MAX_CYCLES.
 *   - Drift-free tickless transitions: accumulates sub-tick cycle remainders in
 *     `s_residual_cycles` across pre-sleep cancellation, oneshot entry, and
 *     early external-IRQ wakeups so wakeup alignment stays locked to the tick grid.
 *   - Zero libgcc 64-bit division (`__aeabi_uldivmod`): uses native 32-bit udiv
 *     when total_cycles <= UINT32_MAX, with a shift/subtract reduction loop if
 *     total_cycles > UINT32_MAX on 64-bit hardware timers.
 */
#include <stddef.h>
#include <stdint.h>

#include "arch/timer.h"
#include "common/module.h"
#include "hal/hal_timer.h"
#include "modos_autoconf.h"

static uint32_t s_tick_hz = 0U;
static uint32_t s_cycles_per_tick = 0U;
static uint32_t s_max_oneshot_ticks = 0U;
static uint64_t s_residual_cycles = 0ULL;

/*
 * Divide a 64-bit cycle count by a 32-bit `cycles_per_tick` without emitting
 * libgcc 64-bit division helpers (__aeabi_uldivmod) on 32-bit `-nostdlib`
 * targets. Fast path uses native 32-bit hardware `udiv`; values > UINT32_MAX
 * reduce via shift/subtract until the remainder fits in 32 bits.
 */
static void _hal_div_cycles(uint64_t total_cycles, uint32_t cycles_per_tick,
                            uint32_t *out_ticks, uint64_t *out_rem)
{
	if (cycles_per_tick == 0U) {
		if (out_ticks != NULL) {
			*out_ticks = 0U;
		}
		if (out_rem != NULL) {
			*out_rem = total_cycles;
		}
		return;
	}

	uint64_t q = 0ULL;
	uint64_t rem = total_cycles;

	if (rem > (uint64_t)UINT32_MAX) {
		uint64_t d = (uint64_t)cycles_per_tick;
		uint64_t bit = 1ULL;

		/* Scale divisor safely without shifting past bit 63. */
		while (d <= (rem >> 1)) {
			d <<= 1;
			bit <<= 1;
		}

		while (bit != 0ULL) {
			if (rem >= d) {
				rem -= d;
				q |= bit;
			}
			d >>= 1;
			bit >>= 1;
			if (rem <= (uint64_t)UINT32_MAX) {
				break;
			}
		}
	}

	/* Remaining cycles now guaranteed <= UINT32_MAX: finish with 32-bit udiv. */
	uint32_t rem32 = (uint32_t)rem;
	uint32_t q32 = rem32 / cycles_per_tick;
	uint32_t r32 = rem32 - (q32 * cycles_per_tick);
	q += (uint64_t)q32;

	if (out_ticks != NULL) {
		*out_ticks = (q > (uint64_t)UINT32_MAX) ? UINT32_MAX : (uint32_t)q;
	}
	if (out_rem != NULL) {
		*out_rem = (uint64_t)r32;
	}
}

static void timer_init(uint32_t tick_hz, hal_timer_cb_t on_tick)
{
	if (tick_hz == 0U) {
		return;
	}

	uint32_t freq_hz = __arch_timer_freq_hz();
	if (freq_hz == 0U) {
		return;
	}

	s_tick_hz = tick_hz;
	uint32_t cpt = freq_hz / s_tick_hz;
	s_cycles_per_tick = (cpt != 0U) ? cpt : 1U;

	uint32_t max_ticks = 0U;
	_hal_div_cycles((uint64_t)ARCH_TIMER_MAX_CYCLES, s_cycles_per_tick,
	                &max_ticks, NULL);
	if (max_ticks == 0U) {
		max_ticks = 1U;
	}
	s_max_oneshot_ticks = max_ticks;
	s_residual_cycles = 0ULL;

	__arch_timer_start(s_cycles_per_tick, on_tick);
}

static uint32_t timer_max_sleep_ticks(void)
{
	return s_max_oneshot_ticks;
}

static uint32_t timer_enter_tickless(uint32_t requested_ticks)
{
	if ((s_cycles_per_tick == 0U) || (requested_ticks == 0U)) {
		return 0U;
	}

	/*
	 * Halt the periodic timer and fold any already-elapsed pre-sleep cycles
	 * into the sub-tick accumulator. If >= 1 whole tick has already accrued
	 * inside the critical section, resume periodic mode immediately so the
	 * caller skips WFI and advances time without sleeping past the deadline.
	 */
	s_residual_cycles += (uint64_t)__arch_timer_stop_and_elapsed();
	if (s_residual_cycles >= (uint64_t)s_cycles_per_tick) {
		uint32_t pre_ticks = 0U;
		uint64_t rem = 0ULL;
		_hal_div_cycles(s_residual_cycles, s_cycles_per_tick,
		                &pre_ticks, &rem);
		s_residual_cycles = rem;
		__arch_timer_resume(s_cycles_per_tick);
		return pre_ticks;
	}

	uint32_t clamped = requested_ticks;
	if (clamped > s_max_oneshot_ticks) {
		clamped = s_max_oneshot_ticks;
	}
	if (clamped == 0U) {
		clamped = 1U;
	}

	/*
	 * Subtract accumulated sub-tick remainder so oneshot wakeup aligns cleanly
	 * to the true tick grid, clamped to [1, min(ARCH_TIMER_MAX_CYCLES, UINT32_MAX)].
	 */
	uint64_t target_cycles = (uint64_t)clamped * (uint64_t)s_cycles_per_tick;
	uint64_t arm_cycles = (target_cycles > s_residual_cycles)
	                      ? (target_cycles - s_residual_cycles)
	                      : 1ULL;
	if (arm_cycles == 0ULL) {
		arm_cycles = 1ULL;
	}
	if (arm_cycles > (uint64_t)ARCH_TIMER_MAX_CYCLES) {
		arm_cycles = (uint64_t)ARCH_TIMER_MAX_CYCLES;
	}
	if (arm_cycles > (uint64_t)UINT32_MAX) {
		arm_cycles = (uint64_t)UINT32_MAX;
	}

	__arch_timer_oneshot((uint32_t)arm_cycles);
	return 0U;
}

static uint32_t timer_exit_tickless(void)
{
	if (s_cycles_per_tick == 0U) {
		return 0U;
	}

	/*
	 * Stop oneshot hardware, fold elapsed cycles into s_residual_cycles, emit
	 * whole ticks, and retain the sub-tick remainder (< s_cycles_per_tick) to
	 * eliminate cumulative drift across early external-IRQ wakeups.
	 */
	uint64_t total = s_residual_cycles + (uint64_t)__arch_timer_stop_and_elapsed();
	uint32_t whole_ticks = 0U;
	uint64_t rem = 0ULL;
	_hal_div_cycles(total, s_cycles_per_tick, &whole_ticks, &rem);
	s_residual_cycles = rem;

	__arch_timer_resume(s_cycles_per_tick);
	return whole_ticks;
}

/* Zero-overhead Layer 1 contract bindings (type-checked via __typeof__). */
MOD_FUNC_IMPL(hal_timer_init, timer_init);
MOD_FUNC_IMPL(hal_timer_max_sleep_ticks, timer_max_sleep_ticks);
MOD_FUNC_IMPL(hal_timer_enter_tickless, timer_enter_tickless);
MOD_FUNC_IMPL(hal_timer_exit_tickless, timer_exit_tickless);
