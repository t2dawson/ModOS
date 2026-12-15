/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef HAL_TIMER_H
#define HAL_TIMER_H

/*
 * Capability: PROVIDES_EXCLUSIVE HAL_TIMER
 *
 * Layer 1 Hardware Abstraction Contract: Portable System & Tickless Timer.
 *
 * Visibility: Layer 1 (hal/) and Layer 2 (kernel/) ONLY.
 * Layer 3 (drivers/) and Layer 4 (examples/) must never include this header.
 *
 * Capability-gated removability (MOD_HAS_HAL_TIMER):
 *   - When an exclusive HAL_TIMER module is active (`MOD_HAS_HAL_TIMER == 1`),
 *     emits extern declarations implemented by hal/timer/hal_timer.c with
 *     sub-tick residual cycle tracking and multi-width rollover math.
 *   - When omitted (`MOD_HAS_HAL_TIMER == 0`), expands to stateless zero-overhead
 *     `static inline` pass-throughs directly to Layer 0 `__arch_timer_*`
 *     primitives using `__arch_timer_freq_hz()` and `CONFIG_SYS_TICK_HZ`.
 */

#include <stdint.h>

#include "modos_autoconf.h"

#if defined(MOD_HAS_HAL_TIMER) && MOD_HAS_HAL_TIMER

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*hal_timer_cb_t)(void);

/* Configure periodic system tick timer at tick_hz invoking optional on_tick. */
void hal_timer_init(uint32_t tick_hz, hal_timer_cb_t on_tick);

/* Return maximum single tickless sleep span (in OS ticks) supported by hardware. */
uint32_t hal_timer_max_sleep_ticks(void);

/*
 * Enter tickless one-shot idle for up to `requested_ticks`.
 * Returns any whole ticks already accrued prior to WFI:
 *   - 0: one-shot timer is armed and caller may safely execute WFI.
 *   - >0: periodic ticking was resumed; caller must skip WFI and advance ticks.
 */
uint32_t hal_timer_enter_tickless(uint32_t requested_ticks);

/*
 * Exit tickless one-shot idle, return whole elapsed ticks (preserving any
 * sub-tick cycle remainder across early IRQ wakeups), and resume periodic ticks.
 */
uint32_t hal_timer_exit_tickless(void);

#ifdef __cplusplus
}
#endif

#else /* Granular pass-through: HAL_TIMER omitted -> inline to __arch_timer_*. */

#include "_passthru/arch/arch_cpu.h"

#ifndef CONFIG_SYS_TICK_HZ
#define CONFIG_SYS_TICK_HZ 100
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*hal_timer_cb_t)(void);

/* Compute nominal cycles per OS tick using Layer 0 timer frequency query. */
static inline uint32_t _hal_timer_passthru_cycles_per_tick(void)
{
	uint32_t tick_hz = (uint32_t)CONFIG_SYS_TICK_HZ;
	if (tick_hz == 0U) {
		return 1U;
	}

	uint32_t cycles = __arch_timer_freq_hz() / tick_hz;
	return (cycles != 0U) ? cycles : 1U;
}

static inline void hal_timer_init(uint32_t tick_hz, hal_timer_cb_t on_tick)
{
	if (tick_hz == 0U) {
		return;
	}

	uint32_t cycles = __arch_timer_freq_hz() / tick_hz;
	if (cycles == 0U) {
		cycles = 1U;
	}
	if ((uint64_t)cycles > (uint64_t)ARCH_TIMER_MAX_CYCLES) {
		cycles = (uint32_t)ARCH_TIMER_MAX_CYCLES;
	}

	__arch_timer_start(cycles, on_tick);
}

static inline uint32_t hal_timer_max_sleep_ticks(void)
{
	uint32_t cycles_per_tick = _hal_timer_passthru_cycles_per_tick();
	uint32_t max_cycles = ((uint64_t)ARCH_TIMER_MAX_CYCLES > (uint64_t)UINT32_MAX)
	                      ? UINT32_MAX
	                      : (uint32_t)ARCH_TIMER_MAX_CYCLES;
	uint32_t max_ticks = max_cycles / cycles_per_tick;
	return (max_ticks != 0U) ? max_ticks : 1U;
}

static inline uint32_t hal_timer_enter_tickless(uint32_t requested_ticks)
{
	if (requested_ticks == 0U) {
		return 0U;
	}

	uint32_t max_ticks = hal_timer_max_sleep_ticks();
	if (requested_ticks > max_ticks) {
		requested_ticks = max_ticks;
	}

	/* 64-bit multiply avoids intermediate overflow; clamped to hardware limits. */
	uint32_t cycles_per_tick = _hal_timer_passthru_cycles_per_tick();
	uint64_t cycles = (uint64_t)requested_ticks * (uint64_t)cycles_per_tick;
	if (cycles == 0ULL) {
		cycles = 1ULL;
	}
	if (cycles > (uint64_t)ARCH_TIMER_MAX_CYCLES) {
		cycles = (uint64_t)ARCH_TIMER_MAX_CYCLES;
	}
	if (cycles > (uint64_t)UINT32_MAX) {
		cycles = (uint64_t)UINT32_MAX;
	}

	__arch_timer_oneshot((uint32_t)cycles);
	return 0U;
}

static inline uint32_t hal_timer_exit_tickless(void)
{
	uint32_t cycles_per_tick = _hal_timer_passthru_cycles_per_tick();
	uint32_t elapsed = __arch_timer_stop_and_elapsed();
	__arch_timer_resume(cycles_per_tick);
	return elapsed / cycles_per_tick;
}

#ifdef __cplusplus
}
#endif

#endif /* MOD_HAS_HAL_TIMER */

#endif /* HAL_TIMER_H */
