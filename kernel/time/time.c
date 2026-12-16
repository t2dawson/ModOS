/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Capability: PROVIDES_EXCLUSIVE TIME
 *
 * Layer 2 Modular Timekeeping Subsystem (kernel/time/time.c).
 *
 * Layer boundary: Includes ONLY common/config_check.h, common/module.h,
 * Layer 1 HAL (hal/hal_cpu.h, hal/hal_timer.h), and Layer 2 time/config
 * contracts (kernel_config.h, internal/time.h, public/time.h). ZERO arch/,
 * soc/, or scheduler (`sched.h`) includes.
 *
 * Design highlights:
 *   - Decoupled tick listeners (`MAX_TICK_LISTENERS = 4`) and tickless wake
 *     probes (`MAX_WAKE_PROBES = 4`): notifies listeners on every tick and
 *     consults wake probes before oneshot WFI without hardcoding scheduler or
 *     software-timer headers.
 *   - Exposes `os_uptime_ns()` via `k_time_ticks_to_ns()` (libgcc-free).
 *   - Computes ceiling tick conversion `((uint64_t)ms * CONFIG_SYS_TICK_HZ + 999ULL) / 1000ULL`
 *     via its exact 32-bit-division algebraic identity (zero libgcc `__aeabi_uldivmod`
 *     under `-nostdlib`), returning immediately when `ms == 0U`.
 *   - Chunks sleeps > `MOD_MAX_SLEEP_TICKS` to preserve signed rollover comparisons.
 *   - Tickless sleep (`k_time_tickless_sleep` / `k_time_advance`): queries wake
 *     probes, arms Layer 1 oneshot hardware timer with IRQs masked, executes
 *     WFI, reconciles elapsed ticks, and advances `system_ticks` + listeners
 *     atomically.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "common/config_check.h"
#include "common/module.h"
#include "hal/hal_cpu.h"
#include "hal/hal_timer.h"
#include "kernel/internal/kernel_config.h"
#include "kernel/internal/time.h"
#include "kernel/public/time.h"

#define MAX_TICK_LISTENERS 4U
#define MAX_WAKE_PROBES    4U

static volatile mod_tick_t system_ticks = 0U;
static k_tick_listener_t s_listeners[MAX_TICK_LISTENERS];
static size_t s_listener_count = 0U;
static k_wake_probe_t s_wake_probes[MAX_WAKE_PROBES];
static size_t s_wake_probe_count = 0U;
static k_sleep_hook_t s_sleep_hook = NULL;

static int time_register_listener(k_tick_listener_t cb)
{
	if (cb == NULL) {
		return -1;
	}

	/* Serialize against SysTick_Handler (time_on_tick) and concurrent callers. */
	hal_irq_state_t key = hal_irq_save();

	/* Idempotent guard: ignore duplicate registration of the same callback. */
	for (size_t i = 0U; i < s_listener_count; ++i) {
		if (s_listeners[i] == cb) {
			hal_irq_restore(key);
			return 0;
		}
	}

	if (s_listener_count >= MAX_TICK_LISTENERS) {
		hal_irq_restore(key);
		return -1;
	}

	s_listeners[s_listener_count++] = cb;
	hal_irq_restore(key);
	return 0;
}

static int time_register_wake_probe(k_wake_probe_t probe)
{
	if (probe == NULL) {
		return -1;
	}

	/* Serialize against tickless idle queries and concurrent registrations. */
	hal_irq_state_t key = hal_irq_save();

	/* Idempotent guard: ignore duplicate registration of the same probe. */
	for (size_t i = 0U; i < s_wake_probe_count; ++i) {
		if (s_wake_probes[i] == probe) {
			hal_irq_restore(key);
			return 0;
		}
	}

	if (s_wake_probe_count >= MAX_WAKE_PROBES) {
		hal_irq_restore(key);
		return -1;
	}

	s_wake_probes[s_wake_probe_count++] = probe;
	hal_irq_restore(key);
	return 0;
}

static void time_register_sleep_hook(k_sleep_hook_t hook)
{
	hal_irq_state_t key = hal_irq_save();
	s_sleep_hook = hook;
	hal_irq_restore(key);
}

static mod_tick_t time_get_ticks(void)
{
#if defined(CONFIG_64BIT_TICKS) && CONFIG_64BIT_TICKS
	/* Mask IRQs so 64-bit counter reads cannot tear on 32-bit CPUs. */
	hal_irq_state_t key = hal_irq_save();
	mod_tick_t now = system_ticks;
	hal_irq_restore(key);
	return now;
#else
	return system_ticks;
#endif
}

static uint64_t time_uptime_ns(void)
{
	return k_time_ticks_to_ns((uint64_t)time_get_ticks());
}

static void time_on_tick(void)
{
	mod_tick_t now = system_ticks + (mod_tick_t)1U;
	system_ticks = now;

	for (size_t i = 0U; i < s_listener_count; ++i) {
		s_listeners[i](now);
	}
}

static void time_advance(mod_tick_t elapsed_ticks)
{
	if (elapsed_ticks == 0U) {
		return;
	}

	/*
	 * Update system_ticks atomically (required for 64-bit CONFIG_64BIT_TICKS
	 * on 32-bit CPUs) and notify listeners with strictly ordered timestamps.
	 */
	hal_irq_state_t key = hal_irq_save();
	mod_tick_t now = system_ticks + elapsed_ticks;
	system_ticks = now;

	for (size_t i = 0U; i < s_listener_count; ++i) {
		s_listeners[i](now);
	}
	hal_irq_restore(key);
}

static void time_tickless_sleep(mod_tick_t requested_ticks)
{
	if (requested_ticks == 0U) {
		return;
	}

	/*
	 * Mask IRQs across wake-probe query -> oneshot arming -> WFI -> exit
	 * reconciliation so a timer wrap, pending wake deadline, or early external
	 * IRQ cannot fire between stop/resume and double-count or miss a wakeup.
	 * On ARMv7-M, WFI wakes on pending IRQs even when PRIMASK=1.
	 */
	hal_irq_state_t key = hal_irq_save();
	if (s_wake_probe_count > 0U) {
		mod_tick_t now = time_get_ticks();
		for (size_t i = 0U; i < s_wake_probe_count; ++i) {
			mod_tick_t pt = 0U;
			if (s_wake_probes[i](now, &pt)) {
				if (pt == 0U) {
					hal_irq_restore(key);
					return;
				}
				if (pt < requested_ticks) {
					requested_ticks = pt;
				}
			}
		}
	}

	uint32_t max_hw = hal_timer_max_sleep_ticks();
	if (max_hw == 0U) {
		hal_irq_restore(key);
		return;
	}

	uint32_t req = (requested_ticks > (mod_tick_t)max_hw)
	               ? max_hw
	               : (uint32_t)requested_ticks;

	uint32_t pre_ticks = hal_timer_enter_tickless(req);
	if (pre_ticks > 0U) {
		/* Whole tick(s) already accrued before sleep; skip WFI and advance. */
		time_advance((mod_tick_t)pre_ticks);
		hal_irq_restore(key);
		return;
	}

	hal_cpu_idle();

	uint32_t elapsed = hal_timer_exit_tickless();
	if (elapsed > 0U) {
		time_advance((mod_tick_t)elapsed);
	}
	hal_irq_restore(key);
}

static void time_sleep_ms(uint32_t ms)
{
	if (ms == 0U) {
		return;
	}

	/*
	 * Exact libgcc-free decomposition of ceiling division:
	 *   ((uint64_t)ms * CONFIG_SYS_TICK_HZ + 999ULL) / 1000ULL
	 * Uses 32-bit hardware udiv + 64-bit umull only (zero __aeabi_uldivmod).
	 */
	const uint32_t hz = (uint32_t)CONFIG_SYS_TICK_HZ;
	const uint32_t sec = ms / 1000U;
	const uint32_t rem_ms = ms % 1000U;
	const uint32_t rem_ticks =
		(rem_ms * (hz / 1000U)) + (((rem_ms * (hz % 1000U)) + 999U) / 1000U);

	uint64_t remaining = ((uint64_t)sec * (uint64_t)hz) + (uint64_t)rem_ticks;

	/*
	 * Chunk sleeps larger than MOD_MAX_SLEEP_TICKS so (now - target) stays
	 * within the signed half-range required for rollover-safe comparisons.
	 */
	while (remaining > 0ULL) {
		mod_tick_t chunk = (remaining > (uint64_t)MOD_MAX_SLEEP_TICKS)
		                   ? (mod_tick_t)MOD_MAX_SLEEP_TICKS
		                   : (mod_tick_t)remaining;
		mod_tick_t target = time_get_ticks() + chunk;

		if (s_sleep_hook != NULL) {
			s_sleep_hook(target);
		} else {
#if defined(CONFIG_TICKLESS_IDLE) && CONFIG_TICKLESS_IDLE
			/*
			 * Single-threaded bare-metal tickless sleep: guard deadline check
			 * and oneshot WFI entry under IRQ masking until `target` arrives.
			 */
			for (;;) {
				hal_irq_state_t key = hal_irq_save();
				mod_s_tick_t diff = (mod_s_tick_t)(target - time_get_ticks());
				if (diff <= 0) {
					hal_irq_restore(key);
					break;
				}
				time_tickless_sleep((mod_tick_t)diff);
				hal_irq_restore(key);
			}
#else
			/* Single-threaded bare-metal mode: sleep in WFI between ticks. */
			while ((mod_s_tick_t)(time_get_ticks() - target) < 0) {
				hal_cpu_idle();
			}
#endif
		}

		remaining -= (uint64_t)chunk;
	}
}

/* Zero-overhead Layer 1/2 contract bindings (type-checked via __typeof__). */
MOD_FUNC_IMPL(hal_on_tick, time_on_tick);
#if !defined(MOD_HAS_HAL_CPU) || !MOD_HAS_HAL_CPU
/*
 * When hal/cpu is omitted (partial HAL / MOD_HAL=none), hal_cpu.c is not
 * compiled; bind Layer 0's weak __arch_on_tick directly to time_on_tick so
 * SysTick_Handler still drives system_ticks and registered tick listeners.
 */
extern void __arch_on_tick(void);
MOD_FUNC_IMPL(__arch_on_tick, time_on_tick);
#endif
MOD_FUNC_IMPL(k_time_register_listener, time_register_listener);
MOD_FUNC_IMPL(k_time_register_wake_probe, time_register_wake_probe);
MOD_FUNC_IMPL(k_time_register_sleep_hook, time_register_sleep_hook);
MOD_FUNC_IMPL(k_time_advance, time_advance);
MOD_FUNC_IMPL(k_time_tickless_sleep, time_tickless_sleep);
MOD_FUNC_IMPL(os_get_ticks, time_get_ticks);
MOD_FUNC_IMPL(os_sleep_ms, time_sleep_ms);
MOD_FUNC_IMPL(os_uptime_ns, time_uptime_ns);
