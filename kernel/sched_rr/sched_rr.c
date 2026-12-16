/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Capability: PROVIDES_EXCLUSIVE SCHED
 *
 * Layer 2 Round-Robin Preemptive Scheduler Module (sched_rr).
 *
 * Layer boundary: Includes ONLY common/ (config_check.h, module.h), Layer 1
 * HAL (hal_cpu.h, hal_mem.h), and Layer 2 contracts (sched.h, internal/time.h,
 * task.h, public/time.h). ZERO Layer 0 arch/ or soc/ includes.
 *
 * Key guarantees:
 *   - Idempotent rr_sched_init(): preserves tasks registered during runtime.c's
 *     .mod_init.4 (MOD_INIT_APP) phase before os_boot_entry() runs, and
 *     registers rr_sched_tick / rr_sched_sleep_until with kernel/time via
 *     k_time_register_listener() when MOD_HAS_TIME == 1.
 *   - Registers rr_on_reschedule() downward via hal_set_reschedule_cb() and
 *     publishes active/next hal_context_t handles via hal_context_set_cur() /
 *     hal_context_set_next() without exposing TCB globals to Layer 0.
 *   - Supports tickless idle (`CONFIG_TICKLESS_IDLE`) via sched_next_wake_tick()
 *     lookahead and k_time_tickless_sleep() inside idle_task().
 *   - Maintains a monotonic fallback_ticks counter when MOD_HAS_TIME == 0.
 *   - Binds all public/internal entry points via MOD_FUNC_IMPL (zero wrapper
 *     overhead even at -O0).
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "common/config_check.h"
#include "common/module.h"
#include "hal/hal_cpu.h"
#include "hal/hal_mem.h"
#include "hal/hal_timer.h"
#include "kernel/internal/sched.h"
#include "kernel/internal/time.h"
#include "kernel/public/task.h"
#include "kernel/public/time.h"

/* File-private TCB pointers; Layer 0 receives only opaque hal_context_t handles. */
static tcb_t *volatile current_tcb = NULL;
static tcb_t *volatile next_tcb = NULL;

_Static_assert(offsetof(tcb_t, ctx) == 0U && offsetof(hal_context_t, sp) == 0U,
               "tcb_t.ctx.sp must sit at offset 0");

typedef struct {
	k_wait_queue_t      *wait_q;
	tcb_t               *wait_next;
	volatile os_status_t wait_status;
	bool                 has_timeout;
	mod_tick_t           wake_tick;
	sched_timeout_cb_t   timeout_cb;
} rr_task_meta_t;

static tcb_t tasks[CONFIG_MAX_TASKS];
static rr_task_meta_t rr_meta[CONFIG_MAX_TASKS];
static uint8_t idle_stack[CONFIG_IDLE_STACK_SIZE] __attribute__((aligned(8)));
static uint8_t task_stacks[CONFIG_MAX_TASKS - 1][CONFIG_TASK_STACK_SIZE]
__attribute__((aligned(CONFIG_TASK_STACK_SIZE)));
static bool sched_initialized = false;
static bool sched_started = false;

#if !defined(MOD_HAS_TIME) || !MOD_HAS_TIME
/* Monotonic fallback tick counter when kernel/time is omitted from an RTOS build. */
static mod_tick_t fallback_ticks = 0U;
#endif

static void rr_sched_tick(mod_tick_t now);
static void rr_sched_sleep_until(mod_tick_t wake_tick);
static sched_wait_t rr_sched_next_wake_tick(mod_tick_t *out_wake_tick);

/* Append `task` to the FIFO tail of wait queue `wq` (caller holds IRQ lock). */
static void rr_waitq_insert_tail(k_wait_queue_t *wq, tcb_t *task)
{
	uint8_t id = task->id;

	rr_meta[id].wait_q = wq;
	rr_meta[id].wait_next = NULL;
	if (wq->head == NULL) {
		wq->head = task;
		wq->tail = task;
	} else {
		tcb_t *tail = (tcb_t *)wq->tail;
		rr_meta[tail->id].wait_next = task;
		wq->tail = task;
	}
}

/* Unlink `task` from wait queue `wq` and maintain `wq->tail` (caller holds IRQ lock). */
static void rr_waitq_remove_locked(k_wait_queue_t *wq, tcb_t *task)
{
	if (wq == NULL || task == NULL || wq->head == NULL) {
		return;
	}

	tcb_t *prev = NULL;
	tcb_t *cur = (tcb_t *)wq->head;

	while (cur != NULL) {
		if (cur == task) {
			tcb_t *next = rr_meta[cur->id].wait_next;
			if (prev == NULL) {
				wq->head = next;
			} else {
				rr_meta[prev->id].wait_next = next;
			}
			if ((tcb_t *)wq->tail == cur) {
				wq->tail = prev;
			}
			rr_meta[cur->id].wait_next = NULL;
			rr_meta[cur->id].wait_q = NULL;
			return;
		}
		prev = cur;
		cur = rr_meta[cur->id].wait_next;
	}
}

static void idle_task(void)
{
#if defined(CONFIG_TICKLESS_IDLE) && CONFIG_TICKLESS_IDLE && \
    defined(MOD_HAS_TIME) && MOD_HAS_TIME
	for (;;) {
		/*
		 * Mask IRQs across readiness/deadline inspection and oneshot WFI entry
		 * so an ISR wakeup cannot slip in before sleep. On ARMv7-M, WFI wakes
		 * on enabled pending IRQs even when PRIMASK=1.
		 */
		hal_irq_state_t key = hal_irq_save();
		mod_tick_t next_wake = 0U;
		sched_wait_t wait = rr_sched_next_wake_tick(&next_wake);

		if (wait == SCHED_WAIT_IMMEDIATE) {
			hal_trigger_reschedule();
			hal_irq_restore(key);
			continue;
		}

		mod_tick_t delta;
		if (wait == SCHED_WAIT_DEADLINE) {
			mod_s_tick_t diff = (mod_s_tick_t)(next_wake - os_get_ticks());
			if (diff <= 0) {
				rr_sched_tick(os_get_ticks());
				hal_irq_restore(key);
				continue;
			}
			delta = (mod_tick_t)diff;
		} else {
			/* SCHED_WAIT_INDEFINITE: sleep maximum span until an IRQ wakes CPU. */
			delta = (mod_tick_t)MOD_MAX_SLEEP_TICKS;
		}

		k_time_tickless_sleep(delta);
		hal_irq_restore(key);
	}
#else
	for (;;) {
		hal_cpu_idle();
	}
#endif
}

static void task_exit(void)
{
	hal_irq_state_t state = hal_irq_save();

	current_tcb->state = TASK_BLOCKED;
	hal_trigger_reschedule();
	hal_irq_restore(state);

	for (;;) {
		hal_cpu_idle();
	}
}

static tcb_t *rr_sched_pick_next(void)
{
	uint8_t idx = (current_tcb != NULL) ? current_tcb->id : 0U;

	/*
	 * Scan user task slots 1..CONFIG_MAX_TASKS-1 round-robin using conditional
	 * wrap-around (no modulo division). Fall back to idle_task (tasks[0]) when
	 * every user task is sleeping or blocked.
	 */
	for (uint32_t i = 1U; i < CONFIG_MAX_TASKS; ++i) {
		idx++;
		if (idx >= CONFIG_MAX_TASKS) {
			idx = 1U;
		}

		if (tasks[idx].state == TASK_READY) {
			return &tasks[idx];
		}
	}

	return &tasks[0];
}

static void rr_on_reschedule(void)
{
	tcb_t *chosen = rr_sched_pick_next();
	next_tcb = chosen;
	hal_context_set_next(&chosen->ctx);
	if (chosen != current_tcb) {
		hal_mem_switch(&chosen->mem);
		current_tcb = chosen;
	}
}

static void rr_sched_init(void)
{
	/* Idempotent guard: preserve tasks registered earlier via MOD_INIT_APP. */
	if (sched_initialized) {
		return;
	}
	sched_initialized = true;
	sched_started = false;

#if defined(MOD_HAS_TIME) && MOD_HAS_TIME
	(void)k_time_register_listener(rr_sched_tick);
	k_time_register_sleep_hook(rr_sched_sleep_until);
#endif

	tasks[0].mem.stack_base = (uintptr_t)idle_stack;
	tasks[0].mem.stack_size = sizeof(idle_stack);
	tasks[0].mem.page_table_root = 0U;
	tasks[0].ctx.sp = hal_stack_init(
		(uintptr_t *)(idle_stack + sizeof(idle_stack)), idle_task, task_exit);
	tasks[0].state = TASK_READY;
	tasks[0].wake_tick = 0U;
	tasks[0].sched_priv = 0U;
	tasks[0].id = 0U;
	rr_meta[0].wait_q = NULL;
	rr_meta[0].wait_next = NULL;
	rr_meta[0].wait_status = OS_OK;
	rr_meta[0].has_timeout = false;
	rr_meta[0].wake_tick = 0U;
	rr_meta[0].timeout_cb = NULL;

	current_tcb = &tasks[0];
	next_tcb = current_tcb;
	hal_set_reschedule_cb(rr_on_reschedule);
	hal_context_set_cur(&current_tcb->ctx);
	hal_context_set_next(&next_tcb->ctx);
}

static int rr_sched_create_task(hal_task_entry_t entry)
{
	if (entry == NULL) {
		return -1;
	}

	/* Auto-initialize idle TCB if called during .mod_init.4 (MOD_INIT_APP). */
	if (!sched_initialized) {
		rr_sched_init();
	}

	for (uint32_t i = 1U; i < CONFIG_MAX_TASKS; ++i) {
		if (tasks[i].state == TASK_UNUSED) {
			uint8_t *stack = task_stacks[i - 1U];

			tasks[i].mem.stack_base = (uintptr_t)stack;
			tasks[i].mem.stack_size = CONFIG_TASK_STACK_SIZE;
			tasks[i].mem.page_table_root = 0U;
			tasks[i].ctx.sp = hal_stack_init(
				(uintptr_t *)(stack + CONFIG_TASK_STACK_SIZE), entry, task_exit);
			tasks[i].state = TASK_READY;
			tasks[i].wake_tick = 0U;
			tasks[i].sched_priv = 0U;
			tasks[i].id = (uint8_t)i;

			rr_meta[i].wait_q = NULL;
			rr_meta[i].wait_next = NULL;
			rr_meta[i].wait_status = OS_OK;
			rr_meta[i].has_timeout = false;
			rr_meta[i].wake_tick = 0U;
			rr_meta[i].timeout_cb = NULL;

			return (int)i;
		}
	}

	return -1;
}

/* Priority stubs: sched_rr runs all user tasks equally at priority 0. */
static int rr_sched_create_task_prio(hal_task_entry_t entry, uint8_t prio)
{
	(void)prio;
	return rr_sched_create_task(entry);
}

static int _rr_os_task_create_prio_impl(os_task_fn_t entry, uint8_t prio)
{
	(void)prio;
	return rr_sched_create_task((hal_task_entry_t)entry);
}

/* Validate `task_id` (`OS_TASK_SELF` or active user slot 1..CONFIG_MAX_TASKS-1); return 0 or OS_EINVAL. */
static int rr_os_task_get_prio(int task_id)
{
	hal_irq_state_t key = hal_irq_save();
	const tcb_t *target = NULL;

	if (task_id == OS_TASK_SELF) {
		target = current_tcb;
	} else if (task_id >= 1 && task_id < (int)CONFIG_MAX_TASKS &&
	           tasks[task_id].state != TASK_UNUSED) {
		target = &tasks[task_id];
	}

	hal_irq_restore(key);
	return (target == NULL) ? (int)OS_EINVAL : 0;
}

static bool rr_sched_is_started(void)
{
	return sched_started;
}

static tcb_t *rr_sched_get_current(void)
{
	return current_tcb;
}

static uint8_t rr_sched_get_prio(const tcb_t *task)
{
	(void)task;
	return 0U;
}

static uint8_t rr_sched_get_base_prio(const tcb_t *task)
{
	(void)task;
	return 0U;
}

static void rr_sched_set_prio_boost(tcb_t *task, uint8_t prio)
{
	(void)task;
	(void)prio;
}

static void rr_sched_tick(mod_tick_t now)
{
#if !defined(MOD_HAS_TIME) || !MOD_HAS_TIME
	fallback_ticks = now;
#endif
	/*
	 * Wake sleeping and timed-blocked user tasks whose wake_tick has elapsed
	 * using rollover-safe two's-complement subtraction: (now - wake_tick) >= 0.
	 * Timeout callbacks run after wait-queue unlink and BEFORE reschedule.
	 */
	for (uint32_t i = 1U; i < CONFIG_MAX_TASKS; ++i) {
		if (tasks[i].state == TASK_SLEEPING &&
		    (mod_s_tick_t)(now - tasks[i].wake_tick) >= 0) {
			tasks[i].state = TASK_READY;
		} else if (tasks[i].state == TASK_BLOCKED &&
		           rr_meta[i].has_timeout &&
		           (mod_s_tick_t)(now - rr_meta[i].wake_tick) >= 0) {
			sched_timeout_cb_t cb = rr_meta[i].timeout_cb;
			if (rr_meta[i].wait_q != NULL) {
				rr_waitq_remove_locked(rr_meta[i].wait_q, &tasks[i]);
			}
			rr_meta[i].has_timeout = false;
			rr_meta[i].wake_tick = 0U;
			rr_meta[i].timeout_cb = NULL;
			rr_meta[i].wait_status = OS_ETIMEDOUT;
			tasks[i].state = TASK_READY;
			if (cb != NULL) {
				cb(&tasks[i]);
			}
		}
	}

	/* Pend PendSV so woken tasks or time-slice rotation run cleanly. */
	if (sched_started) {
		hal_trigger_reschedule();
	}
}

static void rr_sched_sleep_until(mod_tick_t wake_tick)
{
	if (current_tcb == NULL || current_tcb == &tasks[0]) {
		return;
	}

	/* Atomically record wake deadline, mark TASK_SLEEPING, and pend PendSV. */
	hal_irq_state_t key = hal_irq_save();
	current_tcb->wake_tick = wake_tick;
	current_tcb->state = TASK_SLEEPING;
	hal_trigger_reschedule();
	hal_irq_restore(key);
}

static void rr_sched_yield(void)
{
	/* Keep current_tcb in TASK_READY and immediately request a PendSV rotation. */
	hal_trigger_reschedule();
}

static os_status_t rr_sched_block_current(k_wait_queue_t *wq,
                                          uint32_t timeout_ms,
                                          sched_timeout_cb_t timeout_cb,
                                          hal_irq_state_t caller_key)
{
	if (wq == NULL) {
		hal_irq_restore(caller_key);
		return OS_EINVAL;
	}
	if (!sched_started || current_tcb == NULL || current_tcb->id == 0U) {
		hal_irq_restore(caller_key);
		return OS_EPERM;
	}
	if (timeout_ms == OS_NO_WAIT) {
		hal_irq_restore(caller_key);
		return OS_ETIMEDOUT;
	}

	tcb_t *self = current_tcb;
	uint8_t id = self->id;

	rr_meta[id].wait_status = OS_ERR;
	rr_meta[id].timeout_cb = timeout_cb;
	if (timeout_ms == OS_WAIT_FOREVER) {
		rr_meta[id].has_timeout = false;
		rr_meta[id].wake_tick = 0U;
	} else {
#if defined(MOD_HAS_TIME) && MOD_HAS_TIME
		mod_tick_t now = os_get_ticks();
#else
		mod_tick_t now = fallback_ticks;
#endif
		rr_meta[id].has_timeout = true;
		rr_meta[id].wake_tick = now + sched_ms_to_ticks(timeout_ms);
	}

	rr_waitq_insert_tail(wq, self);
	self->state = TASK_BLOCKED;
	hal_trigger_reschedule();
	hal_irq_restore(caller_key);

	return rr_meta[id].wait_status;
}

static tcb_t *rr_sched_unblock_one(k_wait_queue_t *wq, os_status_t status)
{
	if (wq == NULL) {
		return NULL;
	}

	hal_irq_state_t key = hal_irq_save();
	tcb_t *task = (tcb_t *)wq->head;
	if (task == NULL) {
		hal_irq_restore(key);
		return NULL;
	}

	rr_waitq_remove_locked(wq, task);
	uint8_t id = task->id;
	rr_meta[id].has_timeout = false;
	rr_meta[id].wake_tick = 0U;
	rr_meta[id].timeout_cb = NULL;
	rr_meta[id].wait_status = status;
	task->state = TASK_READY;
	if (sched_started) {
		hal_trigger_reschedule();
	}
	hal_irq_restore(key);
	return task;
}

static uint32_t rr_sched_unblock_all(k_wait_queue_t *wq, os_status_t status)
{
	if (wq == NULL) {
		return 0U;
	}

	hal_irq_state_t key = hal_irq_save();
	uint32_t count = 0U;
	while (wq->head != NULL) {
		tcb_t *task = (tcb_t *)wq->head;
		rr_waitq_remove_locked(wq, task);
		uint8_t id = task->id;
		rr_meta[id].has_timeout = false;
		rr_meta[id].wake_tick = 0U;
		rr_meta[id].timeout_cb = NULL;
		rr_meta[id].wait_status = status;
		task->state = TASK_READY;
		count++;
	}
	if (count > 0U && sched_started) {
		hal_trigger_reschedule();
	}
	hal_irq_restore(key);
	return count;
}

static tcb_t *rr_sched_waitq_peek(const k_wait_queue_t *wq)
{
	return (wq != NULL) ? (tcb_t *)wq->head : NULL;
}

static tcb_t *rr_sched_waitq_next(const tcb_t *task)
{
	if (task == NULL || task->id >= CONFIG_MAX_TASKS) {
		return NULL;
	}
	return rr_meta[task->id].wait_next;
}

static sched_wait_t rr_sched_next_wake_tick(mod_tick_t *out_wake_tick)
{
	bool found_sleeping = false;
	mod_tick_t best_wake = 0U;

	/*
	 * Scan user slots 1..CONFIG_MAX_TASKS-1 (excluding idle tasks[0]):
	 *   - Any TASK_READY task demands an immediate reschedule.
	 *   - Among TASK_SLEEPING and timed TASK_BLOCKED tasks, track earliest
	 *     wake_tick using rollover-safe `(mod_s_tick_t)(a - b) < 0`.
	 */
	for (uint32_t i = 1U; i < CONFIG_MAX_TASKS; ++i) {
		if (tasks[i].state == TASK_READY) {
			return SCHED_WAIT_IMMEDIATE;
		}

		if (tasks[i].state == TASK_SLEEPING) {
			if (!found_sleeping ||
			    (mod_s_tick_t)(tasks[i].wake_tick - best_wake) < 0) {
				best_wake = tasks[i].wake_tick;
				found_sleeping = true;
			}
		} else if (tasks[i].state == TASK_BLOCKED && rr_meta[i].has_timeout) {
			if (!found_sleeping ||
			    (mod_s_tick_t)(rr_meta[i].wake_tick - best_wake) < 0) {
				best_wake = rr_meta[i].wake_tick;
				found_sleeping = true;
			}
		}
	}

	if (!found_sleeping) {
		return SCHED_WAIT_INDEFINITE;
	}

	if (out_wake_tick != NULL) {
		*out_wake_tick = best_wake;
	}
	return SCHED_WAIT_DEADLINE;
}

#if !defined(MOD_HAS_TIME) || !MOD_HAS_TIME
static void rr_fallback_timer_cb(void)
{
	fallback_ticks++;
	rr_sched_tick(fallback_ticks);
}
#endif

static __attribute__((noreturn)) void rr_sched_start(uint32_t tick_hz)
{
	(void)hal_irq_save();
	if (!sched_initialized) {
		rr_sched_init();
	}
	current_tcb = rr_sched_pick_next();
	next_tcb = current_tcb;

	hal_set_reschedule_cb(rr_on_reschedule);
	hal_context_set_cur(&current_tcb->ctx);
	hal_context_set_next(&next_tcb->ctx);

	hal_cpu_init();
	hal_mem_switch(&current_tcb->mem);
#if defined(MOD_HAS_TIME) && MOD_HAS_TIME
	/* SysTick_Handler routes through Layer 1 hal_on_tick() -> kernel/time. */
	hal_timer_init(tick_hz, NULL);
#else
	hal_timer_init(tick_hz, rr_fallback_timer_cb);
#endif
	sched_started = true;
	hal_start_first_task();
}

/* Zero-overhead contract symbol bindings (type-checked via __typeof__). */
MOD_FUNC_IMPL(sched_init, rr_sched_init);
MOD_FUNC_IMPL(sched_create_task, rr_sched_create_task);
MOD_FUNC_IMPL(sched_create_task_prio, rr_sched_create_task_prio);
MOD_FUNC_IMPL(sched_is_started, rr_sched_is_started);
MOD_FUNC_IMPL(sched_get_current, rr_sched_get_current);
MOD_FUNC_IMPL(sched_get_prio, rr_sched_get_prio);
MOD_FUNC_IMPL(sched_get_base_prio, rr_sched_get_base_prio);
MOD_FUNC_IMPL(sched_set_prio_boost, rr_sched_set_prio_boost);
MOD_FUNC_IMPL(sched_tick, rr_sched_tick);
MOD_FUNC_IMPL(sched_sleep_until, rr_sched_sleep_until);
MOD_FUNC_IMPL(sched_yield, rr_sched_yield);
MOD_FUNC_IMPL(sched_pick_next, rr_sched_pick_next);
MOD_FUNC_IMPL(sched_next_wake_tick, rr_sched_next_wake_tick);
MOD_FUNC_IMPL(sched_start, rr_sched_start);
MOD_FUNC_IMPL(sched_block_current, rr_sched_block_current);
MOD_FUNC_IMPL(sched_unblock_one, rr_sched_unblock_one);
MOD_FUNC_IMPL(sched_unblock_all, rr_sched_unblock_all);
MOD_FUNC_IMPL(sched_waitq_peek, rr_sched_waitq_peek);
MOD_FUNC_IMPL(sched_waitq_next, rr_sched_waitq_next);
MOD_FUNC_IMPL(os_task_create, rr_sched_create_task);
MOD_FUNC_IMPL(os_task_create_prio, _rr_os_task_create_prio_impl);
MOD_FUNC_IMPL(os_task_get_prio, rr_os_task_get_prio);
MOD_FUNC_IMPL(os_task_yield, rr_sched_yield);
