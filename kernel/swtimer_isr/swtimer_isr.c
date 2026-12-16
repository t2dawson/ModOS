/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Capability: PROVIDES_EXCLUSIVE SWTIMER
 *
 * Layer 2 Direct-ISR Software Timer Module (`kernel/swtimer_isr`).
 *
 * Layer boundary: Includes ONLY common/ (`config_check.h`, `module.h`),
 * Layer 1 HAL (`hal/hal_cpu.h`), and Layer 2 contracts (`kernel_config.h`,
 * `internal/time.h`, `public/status.h`, `public/swtimer.h`, `public/time.h`).
 * ZERO `sched.h`, ZERO Layer 0 `arch/`, `soc/`, `board/`, Layer 3 `drivers/`,
 * or Layer 4 `examples/` includes.
 *
 * Design highlights:
 *   - Scheduler-free software timers usable in both `baremetal` and `rtos_*`
 *     configurations whenever `TIME` is active.
 *   - Registers `_swtimer_on_tick` and `_swtimer_wake_probe` with `kernel/time`,
 *     constraining tickless WFI sleep to the earliest active timer deadline
 *     (returning `>= 1U` ticks while any timer is active).
 *   - Uses a fixed `now` timestamp across the `_swtimer_on_tick` expiration
 *     loop, performs zero-drift periodic re-arm (`expiry_tick += period_ticks`)
 *     before unmasking IRQs around `cb(arg)`, and re-reads `s_active_head` on
 *     every iteration for full ISR callback re-entrancy.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "common/config_check.h"
#include "common/module.h"
#include "hal/hal_cpu.h"
#include "kernel/internal/kernel_config.h"
#include "kernel/internal/time.h"
#include "kernel/public/status.h"
#include "kernel/public/swtimer.h"
#include "kernel/public/time.h"

#if !defined(MOD_HAS_TIME) || !MOD_HAS_TIME
#error "swtimer_isr requires an active TIME module"
#endif

#define SWTIMER_ISR_MAGIC 0x53575449u /* "SWTI" */

typedef struct swt_isr_timer {
	uint32_t              magic;
	uint8_t               mode;
	uint8_t               active;
	uint8_t               in_active;
	uint8_t               _pad;
	k_timer_cb_t          cb;
	void                 *arg;
	struct swt_isr_timer *next;
	mod_tick_t            period_ticks;
	mod_tick_t            expiry_tick;
} swt_isr_timer_t;

_Static_assert(sizeof(swt_isr_timer_t) <= sizeof(k_timer_t),
               "swt_isr_timer_t must fit inside opaque k_timer_t");
_Static_assert(_Alignof(swt_isr_timer_t) <= _Alignof(k_timer_t),
               "swt_isr_timer_t alignment must not exceed k_timer_t");

static swt_isr_timer_t *s_active_head = NULL;
static bool             s_isr_inited = false;

/* Unlink `st` from `s_active_head` if currently linked (caller holds IRQ lock). */
static void _isr_active_remove_locked(swt_isr_timer_t *st)
{
	if (st == NULL || st->in_active == 0U) {
		return;
	}

	swt_isr_timer_t **pp = &s_active_head;
	while (*pp != NULL) {
		if (*pp == st) {
			*pp = st->next;
			break;
		}
		pp = &((*pp)->next);
	}
	st->next = NULL;
	st->in_active = 0U;
}

/*
 * Insert `st` into `s_active_head` sorted ascending by remaining ticks relative
 * to `now` (rollover-safe two's-complement delta). Caller holds IRQ lock.
 */
static void _isr_active_insert_sorted_locked(swt_isr_timer_t *st, mod_tick_t now)
{
	mod_s_tick_t st_rem = (mod_s_tick_t)(st->expiry_tick - now);
	swt_isr_timer_t **pp = &s_active_head;

	while (*pp != NULL) {
		mod_s_tick_t cur_rem = (mod_s_tick_t)((*pp)->expiry_tick - now);
		if (cur_rem > st_rem) {
			break;
		}
		pp = &((*pp)->next);
	}

	st->next = *pp;
	*pp = st;
	st->in_active = 1U;
}

/* Tick listener: fire due timers at fixed `now`, re-reading head every step. */
static void _swtimer_on_tick(mod_tick_t now)
{
	hal_irq_state_t key = hal_irq_save();

	for (;;) {
		swt_isr_timer_t *head = s_active_head;
		if (head == NULL) {
			break;
		}
		if ((mod_s_tick_t)(now - head->expiry_tick) < 0) {
			break;
		}

		_isr_active_remove_locked(head);
		k_timer_cb_t cb = head->cb;
		void *arg = head->arg;

		if (head->mode == (uint8_t)K_TIMER_PERIODIC) {
			/* Zero-drift periodic re-arm BEFORE releasing IRQs for `cb(arg)`. */
			head->expiry_tick += head->period_ticks;
			_isr_active_insert_sorted_locked(head, now);
		} else {
			head->active = 0U;
		}

		hal_irq_restore(key);

		if (cb != NULL) {
			cb(arg);
		}

		key = hal_irq_save();
	}

	hal_irq_restore(key);
}

/*
 * Tickless wake probe registered with `kernel/time`: returns `true` and
 * `*out_ticks >= 1U` whenever at least one timer is active so oneshot WFI
 * wakes cleanly at the earliest timer deadline without busy-spinning on `0U`.
 */
static bool _swtimer_wake_probe(mod_tick_t now, mod_tick_t *out_ticks)
{
	hal_irq_state_t key = hal_irq_save();
	swt_isr_timer_t *head = s_active_head;
	if (head == NULL) {
		hal_irq_restore(key);
		return false;
	}

	mod_s_tick_t diff = (mod_s_tick_t)(head->expiry_tick - now);
	mod_tick_t ticks = (diff <= 0) ? (mod_tick_t)1U : (mod_tick_t)diff;
	hal_irq_restore(key);

	if (out_ticks != NULL) {
		*out_ticks = ticks;
	}
	return true;
}

static void swtimer_isr_init(void)
{
	hal_irq_state_t key = hal_irq_save();
	if (s_isr_inited) {
		hal_irq_restore(key);
		return;
	}
	s_isr_inited = true;
	s_active_head = NULL;
	hal_irq_restore(key);

	(void)k_time_register_listener(_swtimer_on_tick);
	(void)k_time_register_wake_probe(_swtimer_wake_probe);
}

static os_status_t swt_isr_timer_init(k_timer_t *t,
                                      k_timer_cb_t cb,
                                      void *arg,
                                      k_timer_mode_t mode)
{
	if (t == NULL || (mode != K_TIMER_ONE_SHOT && mode != K_TIMER_PERIODIC)) {
		return OS_EINVAL;
	}

	if (!s_isr_inited) {
		swtimer_isr_init();
	}

	hal_irq_state_t key = hal_irq_save();
	swt_isr_timer_t *st = (swt_isr_timer_t *)(void *)t;

	if (st->magic == SWTIMER_ISR_MAGIC && st->active != 0U) {
		hal_irq_restore(key);
		return OS_EBUSY;
	}

	if (st->magic == SWTIMER_ISR_MAGIC && st->in_active != 0U) {
		_isr_active_remove_locked(st);
	}

	st->magic = SWTIMER_ISR_MAGIC;
	st->mode = (uint8_t)mode;
	st->active = 0U;
	st->in_active = 0U;
	st->_pad = 0U;
	st->cb = cb;
	st->arg = arg;
	st->next = NULL;
	st->period_ticks = 0U;
	st->expiry_tick = 0U;

	hal_irq_restore(key);
	return OS_OK;
}

static os_status_t swt_isr_timer_start_ns(k_timer_t *t, uint64_t period_ns)
{
	if (t == NULL || period_ns == 0ULL) {
		return OS_EINVAL;
	}

	mod_tick_t ticks = k_time_ns_to_ticks_ceil(period_ns);
	if (ticks == 0U) {
		ticks = 1U;
	}
	if (ticks > (mod_tick_t)MOD_MAX_SLEEP_TICKS) {
		ticks = (mod_tick_t)MOD_MAX_SLEEP_TICKS;
	}

	hal_irq_state_t key = hal_irq_save();
	swt_isr_timer_t *st = (swt_isr_timer_t *)(void *)t;

	if (st->magic != SWTIMER_ISR_MAGIC) {
		hal_irq_restore(key);
		return OS_EINVAL;
	}

	if (st->in_active != 0U) {
		_isr_active_remove_locked(st);
	}

	mod_tick_t now = os_get_ticks();
	st->period_ticks = ticks;
	st->expiry_tick = now + ticks;
	st->active = 1U;
	_isr_active_insert_sorted_locked(st, now);

	hal_irq_restore(key);
	return OS_OK;
}

static os_status_t swt_isr_timer_stop(k_timer_t *t)
{
	if (t == NULL) {
		return OS_EINVAL;
	}

	hal_irq_state_t key = hal_irq_save();
	swt_isr_timer_t *st = (swt_isr_timer_t *)(void *)t;

	if (st->magic != SWTIMER_ISR_MAGIC) {
		hal_irq_restore(key);
		return OS_EINVAL;
	}

	_isr_active_remove_locked(st);
	st->active = 0U;

	hal_irq_restore(key);
	return OS_OK;
}

static os_status_t swt_isr_timer_reset(k_timer_t *t)
{
	if (t == NULL) {
		return OS_EINVAL;
	}

	hal_irq_state_t key = hal_irq_save();
	swt_isr_timer_t *st = (swt_isr_timer_t *)(void *)t;

	if (st->magic != SWTIMER_ISR_MAGIC || st->period_ticks == 0U) {
		hal_irq_restore(key);
		return OS_EINVAL;
	}

	if (st->in_active != 0U) {
		_isr_active_remove_locked(st);
	}

	mod_tick_t now = os_get_ticks();
	st->expiry_tick = now + st->period_ticks;
	st->active = 1U;
	_isr_active_insert_sorted_locked(st, now);

	hal_irq_restore(key);
	return OS_OK;
}

static bool swt_isr_timer_is_active(const k_timer_t *t)
{
	if (t == NULL) {
		return false;
	}

	hal_irq_state_t key = hal_irq_save();
	const swt_isr_timer_t *st = (const swt_isr_timer_t *)(const void *)t;
	bool active = (st->magic == SWTIMER_ISR_MAGIC) && (st->active != 0U);
	hal_irq_restore(key);
	return active;
}

static uint64_t swt_isr_timer_remaining_ns(const k_timer_t *t)
{
	if (t == NULL) {
		return 0ULL;
	}

	hal_irq_state_t key = hal_irq_save();
	const swt_isr_timer_t *st = (const swt_isr_timer_t *)(const void *)t;
	if (st->magic != SWTIMER_ISR_MAGIC || st->active == 0U) {
		hal_irq_restore(key);
		return 0ULL;
	}

	mod_tick_t now = os_get_ticks();
	mod_s_tick_t diff = (mod_s_tick_t)(st->expiry_tick - now);
	hal_irq_restore(key);

	if (diff <= 0) {
		return 0ULL;
	}
	return k_time_ticks_to_ns((uint64_t)(mod_tick_t)diff);
}

MOD_INIT_SUBSYS(swtimer_isr_init);

/* Zero-overhead contract symbol bindings (type-checked via __typeof__). */
MOD_FUNC_IMPL(k_timer_init, swt_isr_timer_init);
MOD_FUNC_IMPL(k_timer_start_ns, swt_isr_timer_start_ns);
MOD_FUNC_IMPL(k_timer_stop, swt_isr_timer_stop);
MOD_FUNC_IMPL(k_timer_reset, swt_isr_timer_reset);
MOD_FUNC_IMPL(k_timer_is_active, swt_isr_timer_is_active);
MOD_FUNC_IMPL(k_timer_remaining_ns, swt_isr_timer_remaining_ns);
