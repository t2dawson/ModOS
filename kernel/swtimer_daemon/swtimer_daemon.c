/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Capability: PROVIDES_EXCLUSIVE SWTIMER
 *
 * Layer 2 Software Timer Daemon Module (`kernel/swtimer_daemon`).
 *
 * Layer boundary: Includes ONLY common/ (`config_check.h`, `module.h`),
 * Layer 1 HAL (`hal/hal_cpu.h`), and Layer 2 contracts (`kernel_config.h`,
 * `internal/sched.h`, `internal/time.h`, `public/status.h`, `public/swtimer.h`,
 * `public/task.h`, `public/time.h`). ZERO Layer 0 `arch/`, `soc/`, `board/`,
 * Layer 3 `drivers/`, or Layer 4 `examples/` includes.
 *
 * Design highlights:
 *   - Runs all user timer callbacks in a dedicated kernel task created at
 *     `CONFIG_SWTIMER_TASK_PRIO` via `os_task_create_prio()`.
 *   - Callers (`k_timer_start_ns`, `k_timer_stop`, `k_timer_reset`) work from
 *     both task and ISR context, updating `active` and `expiry_tick`
 *     immediately and pushing coalesced commands onto a bounded private ring
 *     (`CONFIG_SWTIMER_QUEUE_LEN`, returning `OS_EBUSY` if full when `in_queue == 0`).
 *   - Rollover-safe sorted active list (`s_active_head`) using signed deltas
 *     relative to `os_get_ticks()`.
 *   - Zero-drift periodic re-arm (`expiry_tick += period_ticks`) and re-insert
 *     occur BEFORE unmasking IRQs to invoke `cb(arg)`, followed by immediate
 *     ring drain before the next expiry check.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "common/config_check.h"
#include "common/module.h"
#include "hal/hal_cpu.h"
#include "kernel/internal/kernel_config.h"
#include "kernel/internal/sched.h"
#include "kernel/internal/time.h"
#include "kernel/public/status.h"
#include "kernel/public/swtimer.h"
#include "kernel/public/task.h"
#include "kernel/public/time.h"

#if !defined(MOD_HAS_SCHED) || !MOD_HAS_SCHED || \
    !defined(MOD_HAS_TIME) || !MOD_HAS_TIME
#error "swtimer_daemon requires active SCHED and TIME modules"
#endif

#define SWTIMER_MAGIC 0x53575444u /* "SWTD" */

typedef enum {
	SWT_CMD_NONE  = 0U,
	SWT_CMD_START = 1U,
	SWT_CMD_STOP  = 2U
} swt_cmd_t;

typedef struct swt_timer {
	uint32_t          magic;        /* Initialization signature (`SWTIMER_MAGIC`). */
	uint8_t           mode;         /* `K_TIMER_ONE_SHOT` or `K_TIMER_PERIODIC`. */
	uint8_t           active;       /* Authoritative logical active flag. */
	uint8_t           in_active;    /* Non-zero while linked in `s_active_head`. */
	uint8_t           in_queue;     /* Non-zero while an entry sits in `s_ring`. */
	uint8_t           pending_cmd;  /* Latest coalesced command (`swt_cmd_t`). */
	uint8_t           _pad[3];
	k_timer_cb_t      cb;           /* Expiration callback (may be NULL). */
	void             *arg;          /* Opaque callback context argument. */
	struct swt_timer *next;         /* Intrusive singly-linked sorted active list. */
	mod_tick_t        period_ticks; /* Configured period in system ticks (>= 1). */
	mod_tick_t        expiry_tick;  /* Target tick deadline in two's complement. */
} swt_timer_t;

_Static_assert((uint32_t)CONFIG_SWTIMER_QUEUE_LEN >= 1U,
               "CONFIG_SWTIMER_QUEUE_LEN must be >= 1");
_Static_assert((uint32_t)CONFIG_SWTIMER_TASK_PRIO < (uint32_t)CONFIG_MAX_PRIORITIES,
               "CONFIG_SWTIMER_TASK_PRIO must be < CONFIG_MAX_PRIORITIES");
_Static_assert(sizeof(swt_timer_t) <= sizeof(k_timer_t),
               "swt_timer_t must fit inside opaque k_timer_t");
_Static_assert(_Alignof(swt_timer_t) <= _Alignof(k_timer_t),
               "swt_timer_t alignment must not exceed k_timer_t");

static swt_timer_t        *s_ring[CONFIG_SWTIMER_QUEUE_LEN];
static uint32_t            s_ring_head = 0U;
static uint32_t            s_ring_tail = 0U;
static uint32_t            s_ring_count = 0U;
static swt_timer_t        *s_active_head = NULL;
static os_waitq_storage_t  s_daemon_wq = OS_WAITQ_STORAGE_INIT;
static bool                s_daemon_inited = false;

static void _daemon_task(void);

/* Unlink `st` from `s_active_head` if currently linked (caller holds IRQ lock). */
static void _active_remove_locked(swt_timer_t *st)
{
	if (st == NULL || st->in_active == 0U) {
		return;
	}

	swt_timer_t **pp = &s_active_head;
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
 * to `now`. Comparing signed deltas `(mod_s_tick_t)(expiry - now)` avoids
 * wrap-around inversion even when an overdue timer coexists with a max-span
 * (`MOD_MAX_SLEEP_TICKS`) timer. Caller holds IRQ lock.
 */
static void _active_insert_sorted_locked(swt_timer_t *st, mod_tick_t now)
{
	mod_s_tick_t st_rem = (mod_s_tick_t)(st->expiry_tick - now);
	swt_timer_t **pp = &s_active_head;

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

/* Push `st` into the coalescing ring; caller verified `st->in_queue == 0U` and capacity. */
static void _ring_enqueue_locked(swt_timer_t *st)
{
	s_ring[s_ring_tail] = st;
	s_ring_tail++;
	if (s_ring_tail >= (uint32_t)CONFIG_SWTIMER_QUEUE_LEN) {
		s_ring_tail = 0U;
	}
	s_ring_count++;
	st->in_queue = 1U;
}

/* Apply all pending timer start/stop updates into `s_active_head` (caller holds IRQ lock). */
static void _daemon_drain_ring_locked(void)
{
	if (s_ring_count == 0U) {
		return;
	}

	mod_tick_t now = os_get_ticks();
	while (s_ring_count > 0U) {
		swt_timer_t *st = s_ring[s_ring_head];
		s_ring[s_ring_head] = NULL;
		s_ring_head++;
		if (s_ring_head >= (uint32_t)CONFIG_SWTIMER_QUEUE_LEN) {
			s_ring_head = 0U;
		}
		s_ring_count--;

		if (st == NULL) {
			continue;
		}

		swt_cmd_t cmd = (swt_cmd_t)st->pending_cmd;
		st->pending_cmd = (uint8_t)SWT_CMD_NONE;
		st->in_queue = 0U;

		if (st->magic != SWTIMER_MAGIC) {
			continue;
		}

		if (cmd == SWT_CMD_START && st->active != 0U) {
			_active_remove_locked(st);
			_active_insert_sorted_locked(st, now);
		} else if (cmd == SWT_CMD_STOP || (cmd == SWT_CMD_NONE && st->active == 0U)) {
			_active_remove_locked(st);
		}
	}
}

/*
 * Convert positive tick delta to milliseconds for `sched_block_current()`,
 * clamped to `[1U, 0x7FFFFFFEU]` (below `OS_WAIT_FOREVER`) without libgcc
 * 64-bit division (`__aeabi_uldivmod`). Floor conversion preserves exact
 * tickless wakeups for all `CONFIG_SYS_TICK_HZ <= 1000`.
 */
static uint32_t _ticks_to_sleep_timeout_ms(mod_tick_t ticks)
{
	if (ticks == 0U) {
		return 1U;
	}

	uint32_t hz = (uint32_t)CONFIG_SYS_TICK_HZ;
	if (hz == 0U) {
		hz = 1000U;
	}

	uint64_t t64 = (uint64_t)ticks;
	if (t64 > (UINT64_MAX / 1000ULL)) {
		return 0x7FFFFFFEU;
	}

	uint64_t ms64 = _k_timer_div_u64_u32(t64 * 1000ULL, hz);
	if (ms64 < 1ULL) {
		return 1U;
	}
	if (ms64 > 0x7FFFFFFEULL) {
		return 0x7FFFFFFEU;
	}
	return (uint32_t)ms64;
}

/* Tick listener registered with `kernel/time`: wake daemon when head expires. */
static void _swtimer_on_tick(mod_tick_t now)
{
	hal_irq_state_t key = hal_irq_save();
	swt_timer_t *head = s_active_head;
	if (head != NULL && (mod_s_tick_t)(now - head->expiry_tick) >= 0) {
		(void)sched_unblock_one(sched_waitq_from_storage(&s_daemon_wq), OS_OK);
	}
	hal_irq_restore(key);
}

static void swtimer_daemon_init(void)
{
	hal_irq_state_t key = hal_irq_save();
	if (s_daemon_inited) {
		hal_irq_restore(key);
		return;
	}
	s_daemon_inited = true;
	s_ring_head = 0U;
	s_ring_tail = 0U;
	s_ring_count = 0U;
	s_active_head = NULL;
	s_daemon_wq._priv[0] = NULL;
	s_daemon_wq._priv[1] = NULL;
	hal_irq_restore(key);

	(void)k_time_register_listener(_swtimer_on_tick);
	(void)os_task_create_prio((os_task_fn_t)_daemon_task,
	                          (uint8_t)CONFIG_SWTIMER_TASK_PRIO);
}

static void _daemon_task(void)
{
	hal_irq_state_t key = hal_irq_save();

	for (;;) {
		_daemon_drain_ring_locked();

		swt_timer_t *head = s_active_head;
		if (head == NULL) {
			/* Transfers `key` ownership to scheduler; restored on wakeup. */
			(void)sched_block_current(sched_waitq_from_storage(&s_daemon_wq),
			                          OS_WAIT_FOREVER, NULL, key);
			key = hal_irq_save();
			continue;
		}

		mod_tick_t now = os_get_ticks();
		mod_s_tick_t diff = (mod_s_tick_t)(head->expiry_tick - now);
		if (diff > 0) {
			uint32_t timeout_ms = _ticks_to_sleep_timeout_ms((mod_tick_t)diff);
			(void)sched_block_current(sched_waitq_from_storage(&s_daemon_wq),
			                          timeout_ms, NULL, key);
			key = hal_irq_save();
			continue;
		}

		_active_remove_locked(head);
		if (head->active == 0U) {
			continue;
		}

		k_timer_cb_t cb = head->cb;
		void *arg = head->arg;

		if (head->mode == (uint8_t)K_TIMER_PERIODIC) {
			/* Zero-drift periodic re-arm BEFORE unmasking IRQs for `cb(arg)`. */
			head->expiry_tick += head->period_ticks;
			_active_insert_sorted_locked(head, now);
		} else {
			head->active = 0U;
		}

		hal_irq_restore(key);

		if (cb != NULL) {
			cb(arg);
		}

		/* Drain commands queued while IRQs were enabled inside `cb(arg)`. */
		key = hal_irq_save();
		_daemon_drain_ring_locked();
	}
}

static os_status_t swt_timer_init(k_timer_t *t,
                                  k_timer_cb_t cb,
                                  void *arg,
                                  k_timer_mode_t mode)
{
	if (t == NULL || (mode != K_TIMER_ONE_SHOT && mode != K_TIMER_PERIODIC)) {
		return OS_EINVAL;
	}

	if (!s_daemon_inited) {
		swtimer_daemon_init();
	}

	hal_irq_state_t key = hal_irq_save();
	swt_timer_t *st = (swt_timer_t *)(void *)t;

	if (st->magic == SWTIMER_MAGIC && st->active != 0U) {
		hal_irq_restore(key);
		return OS_EBUSY;
	}

	/* Preserve queued-ring membership and unlink stale active entry on stop->init. */
	uint8_t was_in_queue = (st->magic == SWTIMER_MAGIC) ? st->in_queue : 0U;
	if (st->magic == SWTIMER_MAGIC && st->in_active != 0U) {
		_active_remove_locked(st);
	}

	st->magic = SWTIMER_MAGIC;
	st->mode = (uint8_t)mode;
	st->active = 0U;
	st->in_active = 0U;
	st->in_queue = was_in_queue;
	st->pending_cmd = (uint8_t)SWT_CMD_NONE;
	st->_pad[0] = 0U;
	st->_pad[1] = 0U;
	st->_pad[2] = 0U;
	st->cb = cb;
	st->arg = arg;
	st->next = NULL;
	st->period_ticks = 0U;
	st->expiry_tick = 0U;

	hal_irq_restore(key);
	return OS_OK;
}

static os_status_t swt_timer_start_ns(k_timer_t *t, uint64_t period_ns)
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
	swt_timer_t *st = (swt_timer_t *)(void *)t;

	if (st->magic != SWTIMER_MAGIC) {
		hal_irq_restore(key);
		return OS_EINVAL;
	}

	if (st->in_queue == 0U && s_ring_count >= (uint32_t)CONFIG_SWTIMER_QUEUE_LEN) {
		hal_irq_restore(key);
		return OS_EBUSY;
	}

	mod_tick_t now = os_get_ticks();
	st->period_ticks = ticks;
	st->expiry_tick = now + ticks;
	st->active = 1U;
	st->pending_cmd = (uint8_t)SWT_CMD_START;

	if (st->in_queue == 0U) {
		_ring_enqueue_locked(st);
	}
	(void)sched_unblock_one(sched_waitq_from_storage(&s_daemon_wq), OS_OK);

	hal_irq_restore(key);
	return OS_OK;
}

static os_status_t swt_timer_stop(k_timer_t *t)
{
	if (t == NULL) {
		return OS_EINVAL;
	}

	hal_irq_state_t key = hal_irq_save();
	swt_timer_t *st = (swt_timer_t *)(void *)t;

	if (st->magic != SWTIMER_MAGIC) {
		hal_irq_restore(key);
		return OS_EINVAL;
	}

	if (st->active == 0U && st->in_active == 0U &&
	    (st->in_queue == 0U || st->pending_cmd == (uint8_t)SWT_CMD_STOP)) {
		hal_irq_restore(key);
		return OS_OK;
	}

	if (st->in_queue == 0U && s_ring_count >= (uint32_t)CONFIG_SWTIMER_QUEUE_LEN) {
		hal_irq_restore(key);
		return OS_EBUSY;
	}

	st->active = 0U;
	st->pending_cmd = (uint8_t)SWT_CMD_STOP;

	if (st->in_queue == 0U) {
		_ring_enqueue_locked(st);
	}
	(void)sched_unblock_one(sched_waitq_from_storage(&s_daemon_wq), OS_OK);

	hal_irq_restore(key);
	return OS_OK;
}

static os_status_t swt_timer_reset(k_timer_t *t)
{
	if (t == NULL) {
		return OS_EINVAL;
	}

	hal_irq_state_t key = hal_irq_save();
	swt_timer_t *st = (swt_timer_t *)(void *)t;

	if (st->magic != SWTIMER_MAGIC || st->period_ticks == 0U) {
		hal_irq_restore(key);
		return OS_EINVAL;
	}

	if (st->in_queue == 0U && s_ring_count >= (uint32_t)CONFIG_SWTIMER_QUEUE_LEN) {
		hal_irq_restore(key);
		return OS_EBUSY;
	}

	mod_tick_t now = os_get_ticks();
	st->expiry_tick = now + st->period_ticks;
	st->active = 1U;
	st->pending_cmd = (uint8_t)SWT_CMD_START;

	if (st->in_queue == 0U) {
		_ring_enqueue_locked(st);
	}
	(void)sched_unblock_one(sched_waitq_from_storage(&s_daemon_wq), OS_OK);

	hal_irq_restore(key);
	return OS_OK;
}

static bool swt_timer_is_active(const k_timer_t *t)
{
	if (t == NULL) {
		return false;
	}

	hal_irq_state_t key = hal_irq_save();
	const swt_timer_t *st = (const swt_timer_t *)(const void *)t;
	bool active = (st->magic == SWTIMER_MAGIC) && (st->active != 0U);
	hal_irq_restore(key);
	return active;
}

static uint64_t swt_timer_remaining_ns(const k_timer_t *t)
{
	if (t == NULL) {
		return 0ULL;
	}

	hal_irq_state_t key = hal_irq_save();
	const swt_timer_t *st = (const swt_timer_t *)(const void *)t;
	if (st->magic != SWTIMER_MAGIC || st->active == 0U) {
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

MOD_INIT_SUBSYS(swtimer_daemon_init);

/* Zero-overhead contract symbol bindings (type-checked via __typeof__). */
MOD_FUNC_IMPL(k_timer_init, swt_timer_init);
MOD_FUNC_IMPL(k_timer_start_ns, swt_timer_start_ns);
MOD_FUNC_IMPL(k_timer_stop, swt_timer_stop);
MOD_FUNC_IMPL(k_timer_reset, swt_timer_reset);
MOD_FUNC_IMPL(k_timer_is_active, swt_timer_is_active);
MOD_FUNC_IMPL(k_timer_remaining_ns, swt_timer_remaining_ns);
