/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Capability: PROVIDES_EXCLUSIVE SCHED
 *
 * Layer 2 O(1) Priority-Based Preemptive Scheduler Module (sched_prio).
 *
 * Layer boundary: Includes ONLY common/ (config_check.h, module.h), Layer 1
 * HAL (hal_cpu.h, hal_mem.h, hal_timer.h), and Layer 2 contracts (sched.h,
 * internal/time.h, task.h, time.h). ZERO Layer 0 arch/ or soc/ includes.
 *
 * Scheduling policy & O(1) design:
 *   - Supports CONFIG_MAX_PRIORITIES in [1..32] (0 = lowest, MAX-1 = highest).
 *   - Maintains per-priority intrusive FIFO ready queues (`ready_queues[]`) and
 *     a 32-bit `ready_bitmap` (`(UINT32_C(1) << p)`), selecting the highest ready
 *     priority in O(1) via `31U - __builtin_clz(ready_bitmap)`.
 *   - Idle task (`tasks[0]`) is excluded from `ready_queues[]` / `ready_bitmap`
 *     and is chosen only when `ready_bitmap == 0U`.
 *   - Wait queues (`k_wait_queue_t`) are maintained in descending effective
 *     priority order with FIFO tie-breaking on equal priorities.
 *   - Supports priority inheritance boosts via `sched_set_prio_boost()`,
 *     dynamically repositioning tasks across `ready_queues[]` or re-sorting
 *     blocked wait queues.
 *   - Supports tickless idle (`CONFIG_TICKLESS_IDLE`), decoupled timekeeping
 *     (`MOD_HAS_TIME`), and a monotonic `fallback_ticks` counter when
 *     `MOD_HAS_TIME == 0`.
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
_Static_assert((CONFIG_MAX_PRIORITIES >= 1U) && (CONFIG_MAX_PRIORITIES <= 32U),
               "ready_bitmap requires CONFIG_MAX_PRIORITIES in [1..32]");

typedef struct {
	uint8_t              base_prio;
	uint8_t              prio;
	bool                 in_ready_q;
	tcb_t               *ready_prev;
	tcb_t               *ready_next;
	k_wait_queue_t      *wait_q;
	tcb_t               *wait_next;
	volatile os_status_t wait_status;
	bool                 has_timeout;
	mod_tick_t           wake_tick;
	sched_timeout_cb_t   timeout_cb;
} prio_task_meta_t;

typedef struct {
	tcb_t *head;
	tcb_t *tail;
} prio_ready_q_t;

static tcb_t tasks[CONFIG_MAX_TASKS];
static prio_task_meta_t task_meta[CONFIG_MAX_TASKS];
static prio_ready_q_t ready_queues[CONFIG_MAX_PRIORITIES];
static uint32_t ready_bitmap = 0U;

static uint8_t idle_stack[CONFIG_IDLE_STACK_SIZE] __attribute__((aligned(8)));
static uint8_t task_stacks[CONFIG_MAX_TASKS - 1][CONFIG_TASK_STACK_SIZE]
__attribute__((aligned(CONFIG_TASK_STACK_SIZE)));
static bool sched_initialized = false;
static bool sched_started = false;

#if !defined(MOD_HAS_TIME) || !MOD_HAS_TIME
/* Monotonic fallback tick counter when kernel/time is omitted from an RTOS build. */
static mod_tick_t fallback_ticks = 0U;
#endif

static void prio_sched_tick(mod_tick_t now);
static void prio_sched_sleep_until(mod_tick_t wake_tick);
static sched_wait_t prio_sched_next_wake_tick(mod_tick_t *out_wake_tick);

/*
 * Insert user task `task` at the tail of its current priority's ready queue
 * and set its bit in `ready_bitmap`. `tasks[0]` (idle) is never queued.
 */
static void prio_ready_insert_tail(tcb_t *task)
{
	if (task == NULL || task->id == 0U || task->id >= CONFIG_MAX_TASKS) {
		return;
	}

	uint8_t id = task->id;
	if (task_meta[id].in_ready_q) {
		return;
	}

	uint8_t p = task_meta[id].prio;
	if (p >= (uint8_t)CONFIG_MAX_PRIORITIES) {
		p = (uint8_t)(CONFIG_MAX_PRIORITIES - 1U);
	}

	prio_ready_q_t *q = &ready_queues[p];
	task_meta[id].ready_prev = q->tail;
	task_meta[id].ready_next = NULL;
	if (q->tail != NULL) {
		task_meta[q->tail->id].ready_next = task;
	} else {
		q->head = task;
	}
	q->tail = task;
	task_meta[id].in_ready_q = true;
	ready_bitmap |= (UINT32_C(1) << p);
}

/*
 * Remove user task `task` from its priority ready queue and clear the
 * corresponding `ready_bitmap` bit when that priority level becomes empty.
 */
static void prio_ready_remove(tcb_t *task)
{
	if (task == NULL || task->id == 0U || task->id >= CONFIG_MAX_TASKS) {
		return;
	}

	uint8_t id = task->id;
	if (!task_meta[id].in_ready_q) {
		return;
	}

	uint8_t p = task_meta[id].prio;
	if (p >= (uint8_t)CONFIG_MAX_PRIORITIES) {
		p = (uint8_t)(CONFIG_MAX_PRIORITIES - 1U);
	}

	prio_ready_q_t *q = &ready_queues[p];
	tcb_t *prev = task_meta[id].ready_prev;
	tcb_t *next = task_meta[id].ready_next;

	if (prev != NULL) {
		task_meta[prev->id].ready_next = next;
	} else {
		q->head = next;
	}

	if (next != NULL) {
		task_meta[next->id].ready_prev = prev;
	} else {
		q->tail = prev;
	}

	task_meta[id].ready_prev = NULL;
	task_meta[id].ready_next = NULL;
	task_meta[id].in_ready_q = false;

	if (q->head == NULL) {
		ready_bitmap &= ~(UINT32_C(1) << p);
	}
}

/* Rotate the head of `ready_queues[p]` to its tail for equal-priority RR. */
static void prio_ready_rotate_head(uint8_t p)
{
	if (p >= (uint8_t)CONFIG_MAX_PRIORITIES) {
		return;
	}

	prio_ready_q_t *q = &ready_queues[p];
	tcb_t *head = q->head;
	if (head == NULL || head == q->tail) {
		return;
	}

	tcb_t *new_head = task_meta[head->id].ready_next;
	q->head = new_head;
	task_meta[new_head->id].ready_prev = NULL;

	task_meta[head->id].ready_prev = q->tail;
	task_meta[head->id].ready_next = NULL;
	task_meta[q->tail->id].ready_next = head;
	q->tail = head;
}

/*
 * Insert `task` into wait queue `wq` in descending priority order with FIFO
 * tie-breaking for equal priorities (caller holds IRQ lock).
 */
static void prio_waitq_insert_sorted(k_wait_queue_t *wq, tcb_t *task)
{
	uint8_t id = task->id;
	uint8_t task_prio = task_meta[id].prio;
	tcb_t *prev = NULL;
	tcb_t *cur = (tcb_t *)wq->head;

	while (cur != NULL && task_meta[cur->id].prio >= task_prio) {
		prev = cur;
		cur = task_meta[cur->id].wait_next;
	}

	task_meta[id].wait_q = wq;
	task_meta[id].wait_next = cur;

	if (prev == NULL) {
		wq->head = task;
	} else {
		task_meta[prev->id].wait_next = task;
	}

	if (cur == NULL) {
		wq->tail = task;
	}
}

/* Unlink `task` from wait queue `wq` and update `wq->tail` (caller holds IRQ lock). */
static void prio_waitq_remove_locked(k_wait_queue_t *wq, tcb_t *task)
{
	if (wq == NULL || task == NULL || wq->head == NULL) {
		return;
	}

	tcb_t *prev = NULL;
	tcb_t *cur = (tcb_t *)wq->head;

	while (cur != NULL) {
		if (cur == task) {
			tcb_t *next = task_meta[cur->id].wait_next;
			if (prev == NULL) {
				wq->head = next;
			} else {
				task_meta[prev->id].wait_next = next;
			}
			if ((tcb_t *)wq->tail == cur) {
				wq->tail = prev;
			}
			task_meta[cur->id].wait_next = NULL;
			task_meta[cur->id].wait_q = NULL;
			return;
		}
		prev = cur;
		cur = task_meta[cur->id].wait_next;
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
		sched_wait_t wait = prio_sched_next_wake_tick(&next_wake);

		if (wait == SCHED_WAIT_IMMEDIATE) {
			hal_trigger_reschedule();
			hal_irq_restore(key);
			continue;
		}

		mod_tick_t delta;
		if (wait == SCHED_WAIT_DEADLINE) {
			mod_s_tick_t diff = (mod_s_tick_t)(next_wake - os_get_ticks());
			if (diff <= 0) {
				prio_sched_tick(os_get_ticks());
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

	prio_ready_remove(current_tcb);
	current_tcb->state = TASK_BLOCKED;
	hal_trigger_reschedule();
	hal_irq_restore(state);

	for (;;) {
		hal_cpu_idle();
	}
}

/*
 * O(1) scheduler selection: return head of highest non-empty ready queue via
 * CLZ on `ready_bitmap`, or `&tasks[0]` (idle) when no user task is ready.
 */
static tcb_t *prio_sched_pick_next(void)
{
	if (ready_bitmap == 0U) {
		return &tasks[0];
	}

	uint8_t top_prio = (uint8_t)(31U - (uint32_t)__builtin_clz(ready_bitmap));
	tcb_t *chosen = ready_queues[top_prio].head;
	return (chosen != NULL) ? chosen : &tasks[0];
}

static void prio_on_reschedule(void)
{
	tcb_t *chosen = prio_sched_pick_next();
	next_tcb = chosen;
	hal_context_set_next(&chosen->ctx);
	if (chosen != current_tcb) {
		hal_mem_switch(&chosen->mem);
		current_tcb = chosen;
	}
}

static void prio_sched_init(void)
{
	/* Idempotent guard: safe across MOD_INIT_SUBSYS (.mod_init.3) and os_boot_entry. */
	if (sched_initialized) {
		return;
	}
	sched_initialized = true;
	sched_started = false;
	ready_bitmap = 0U;

	for (uint32_t p = 0U; p < CONFIG_MAX_PRIORITIES; ++p) {
		ready_queues[p].head = NULL;
		ready_queues[p].tail = NULL;
	}

#if defined(MOD_HAS_TIME) && MOD_HAS_TIME
	(void)k_time_register_listener(prio_sched_tick);
	k_time_register_sleep_hook(prio_sched_sleep_until);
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

	task_meta[0].base_prio = 0U;
	task_meta[0].prio = 0U;
	task_meta[0].in_ready_q = false;
	task_meta[0].ready_prev = NULL;
	task_meta[0].ready_next = NULL;
	task_meta[0].wait_q = NULL;
	task_meta[0].wait_next = NULL;
	task_meta[0].wait_status = OS_OK;
	task_meta[0].has_timeout = false;
	task_meta[0].wake_tick = 0U;
	task_meta[0].timeout_cb = NULL;

	current_tcb = &tasks[0];
	next_tcb = current_tcb;
	hal_set_reschedule_cb(prio_on_reschedule);
	hal_context_set_cur(&current_tcb->ctx);
	hal_context_set_next(&next_tcb->ctx);
}

static int prio_sched_create_task_prio(hal_task_entry_t entry, uint8_t prio)
{
	if (entry == NULL || prio >= (uint8_t)CONFIG_MAX_PRIORITIES) {
		return (int)OS_EINVAL;
	}

	if (!sched_initialized) {
		prio_sched_init();
	}

	hal_irq_state_t key = hal_irq_save();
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

			task_meta[i].base_prio = prio;
			task_meta[i].prio = prio;
			task_meta[i].in_ready_q = false;
			task_meta[i].ready_prev = NULL;
			task_meta[i].ready_next = NULL;
			task_meta[i].wait_q = NULL;
			task_meta[i].wait_next = NULL;
			task_meta[i].wait_status = OS_OK;
			task_meta[i].has_timeout = false;
			task_meta[i].wake_tick = 0U;
			task_meta[i].timeout_cb = NULL;

			prio_ready_insert_tail(&tasks[i]);
			if (sched_started && prio_sched_pick_next() != current_tcb) {
				hal_trigger_reschedule();
			}

			hal_irq_restore(key);
			return (int)i;
		}
	}

	hal_irq_restore(key);
	return (int)OS_ENOMEM;
}

static int prio_sched_create_task(hal_task_entry_t entry)
{
	int id = prio_sched_create_task_prio(entry, OS_TASK_PRIO_DEFAULT);
	return (id >= 1) ? id : -1;
}

static int prio_os_task_get_prio(int task_id)
{
	hal_irq_state_t key = hal_irq_save();
	const tcb_t *target = NULL;

	if (task_id == OS_TASK_SELF) {
		target = current_tcb;
	} else if (task_id >= 1 && task_id < (int)CONFIG_MAX_TASKS) {
		if (tasks[task_id].state != TASK_UNUSED) {
			target = &tasks[task_id];
		}
	}

	if (target == NULL) {
		hal_irq_restore(key);
		return (int)OS_EINVAL;
	}

	int prio = (int)task_meta[target->id].prio;
	hal_irq_restore(key);
	return prio;
}

static bool prio_sched_is_started(void)
{
	return sched_started;
}

static tcb_t *prio_sched_get_current(void)
{
	return current_tcb;
}

static uint8_t prio_sched_get_prio(const tcb_t *task)
{
	if (task == NULL || task->id >= CONFIG_MAX_TASKS) {
		return 0U;
	}
	return task_meta[task->id].prio;
}

static uint8_t prio_sched_get_base_prio(const tcb_t *task)
{
	if (task == NULL || task->id >= CONFIG_MAX_TASKS) {
		return 0U;
	}
	return task_meta[task->id].base_prio;
}

static void prio_sched_set_prio_boost(tcb_t *task, uint8_t prio)
{
	if (task == NULL || task->id == 0U || task->id >= CONFIG_MAX_TASKS) {
		return;
	}
	if (prio >= (uint8_t)CONFIG_MAX_PRIORITIES) {
		prio = (uint8_t)(CONFIG_MAX_PRIORITIES - 1U);
	}

	hal_irq_state_t key = hal_irq_save();
	uint8_t id = task->id;

	if (prio == task_meta[id].prio) {
		hal_irq_restore(key);
		return;
	}

	if (task_meta[id].in_ready_q) {
		prio_ready_remove(task);
		task_meta[id].prio = prio;
		prio_ready_insert_tail(task);
	} else if (task->state == TASK_BLOCKED && task_meta[id].wait_q != NULL) {
		k_wait_queue_t *wq = task_meta[id].wait_q;
		prio_waitq_remove_locked(wq, task);
		task_meta[id].prio = prio;
		prio_waitq_insert_sorted(wq, task);
	} else {
		task_meta[id].prio = prio;
	}

	if (sched_started && prio_sched_pick_next() != current_tcb) {
		hal_trigger_reschedule();
	}
	hal_irq_restore(key);
}

static void prio_sched_tick(mod_tick_t now)
{
	hal_irq_state_t key = hal_irq_save();

#if !defined(MOD_HAS_TIME) || !MOD_HAS_TIME
	fallback_ticks = now;
#endif

	/*
	 * Wake sleeping and timed-blocked tasks whose deadlines expired using
	 * rollover-safe two's-complement subtraction: `(mod_s_tick_t)(now - wake) >= 0`.
	 * Timed-blocked timeout callbacks run AFTER wait-queue removal and BEFORE
	 * `prio_sched_pick_next()` so priority de-boosts take effect immediately.
	 */
	for (uint32_t i = 1U; i < CONFIG_MAX_TASKS; ++i) {
		if (tasks[i].state == TASK_SLEEPING &&
		    (mod_s_tick_t)(now - tasks[i].wake_tick) >= 0) {
			tasks[i].state = TASK_READY;
			prio_ready_insert_tail(&tasks[i]);
		} else if (tasks[i].state == TASK_BLOCKED &&
		           task_meta[i].has_timeout &&
		           (mod_s_tick_t)(now - task_meta[i].wake_tick) >= 0) {
			sched_timeout_cb_t cb = task_meta[i].timeout_cb;
			if (task_meta[i].wait_q != NULL) {
				prio_waitq_remove_locked(task_meta[i].wait_q, &tasks[i]);
			}
			task_meta[i].has_timeout = false;
			task_meta[i].wake_tick = 0U;
			task_meta[i].timeout_cb = NULL;
			task_meta[i].wait_status = OS_ETIMEDOUT;
			tasks[i].state = TASK_READY;
			prio_ready_insert_tail(&tasks[i]);
			if (cb != NULL) {
				cb(&tasks[i]);
			}
		}
	}

	/* Round-robin rotation among equal-priority siblings at the active level. */
	if (current_tcb != NULL && current_tcb->id != 0U &&
	    current_tcb->state == TASK_READY) {
		uint8_t p = task_meta[current_tcb->id].prio;
		if (p < (uint8_t)CONFIG_MAX_PRIORITIES &&
		    ready_queues[p].head == current_tcb &&
		    ready_queues[p].head != ready_queues[p].tail) {
			prio_ready_rotate_head(p);
		}
	}

	if (sched_started && prio_sched_pick_next() != current_tcb) {
		hal_trigger_reschedule();
	}
	hal_irq_restore(key);
}

static void prio_sched_sleep_until(mod_tick_t wake_tick)
{
	if (current_tcb == NULL || current_tcb == &tasks[0]) {
		return;
	}

	hal_irq_state_t key = hal_irq_save();
	prio_ready_remove(current_tcb);
	current_tcb->wake_tick = wake_tick;
	current_tcb->state = TASK_SLEEPING;
	hal_trigger_reschedule();
	hal_irq_restore(key);
}

static void prio_sched_yield(void)
{
	hal_irq_state_t key = hal_irq_save();

	if (current_tcb != NULL && current_tcb->id != 0U &&
	    current_tcb->state == TASK_READY) {
		uint8_t p = task_meta[current_tcb->id].prio;
		if (p < (uint8_t)CONFIG_MAX_PRIORITIES &&
		    ready_queues[p].head == current_tcb &&
		    ready_queues[p].head != ready_queues[p].tail) {
			prio_ready_rotate_head(p);
			if (sched_started) {
				hal_trigger_reschedule();
			}
		} else if (sched_started && prio_sched_pick_next() != current_tcb) {
			hal_trigger_reschedule();
		}
	}

	hal_irq_restore(key);
}

static os_status_t prio_sched_block_current(k_wait_queue_t *wq,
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

	prio_ready_remove(self);
	task_meta[id].wait_status = OS_ERR;
	task_meta[id].timeout_cb = timeout_cb;
	if (timeout_ms == OS_WAIT_FOREVER) {
		task_meta[id].has_timeout = false;
		task_meta[id].wake_tick = 0U;
	} else {
#if defined(MOD_HAS_TIME) && MOD_HAS_TIME
		mod_tick_t now = os_get_ticks();
#else
		mod_tick_t now = fallback_ticks;
#endif
		task_meta[id].has_timeout = true;
		task_meta[id].wake_tick = now + sched_ms_to_ticks(timeout_ms);
	}

	prio_waitq_insert_sorted(wq, self);
	self->state = TASK_BLOCKED;
	hal_trigger_reschedule();
	hal_irq_restore(caller_key);

	return task_meta[id].wait_status;
}

static tcb_t *prio_sched_unblock_one(k_wait_queue_t *wq, os_status_t status)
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

	prio_waitq_remove_locked(wq, task);
	uint8_t id = task->id;
	task_meta[id].has_timeout = false;
	task_meta[id].wake_tick = 0U;
	task_meta[id].timeout_cb = NULL;
	task_meta[id].wait_status = status;
	task->state = TASK_READY;
	prio_ready_insert_tail(task);

	if (sched_started && prio_sched_pick_next() != current_tcb) {
		hal_trigger_reschedule();
	}
	hal_irq_restore(key);
	return task;
}

static uint32_t prio_sched_unblock_all(k_wait_queue_t *wq, os_status_t status)
{
	if (wq == NULL) {
		return 0U;
	}

	hal_irq_state_t key = hal_irq_save();
	uint32_t count = 0U;

	while (wq->head != NULL) {
		tcb_t *task = (tcb_t *)wq->head;
		prio_waitq_remove_locked(wq, task);
		uint8_t id = task->id;
		task_meta[id].has_timeout = false;
		task_meta[id].wake_tick = 0U;
		task_meta[id].timeout_cb = NULL;
		task_meta[id].wait_status = status;
		task->state = TASK_READY;
		prio_ready_insert_tail(task);
		count++;
	}

	if (count > 0U && sched_started && prio_sched_pick_next() != current_tcb) {
		hal_trigger_reschedule();
	}
	hal_irq_restore(key);
	return count;
}

static tcb_t *prio_sched_waitq_peek(const k_wait_queue_t *wq)
{
	return (wq != NULL) ? (tcb_t *)wq->head : NULL;
}

static tcb_t *prio_sched_waitq_next(const tcb_t *task)
{
	if (task == NULL || task->id >= CONFIG_MAX_TASKS) {
		return NULL;
	}
	return task_meta[task->id].wait_next;
}

static sched_wait_t prio_sched_next_wake_tick(mod_tick_t *out_wake_tick)
{
	if (ready_bitmap != 0U) {
		return SCHED_WAIT_IMMEDIATE;
	}

	bool found_sleeping = false;
	mod_tick_t best_wake = 0U;

	/*
	 * Scan user slots 1..CONFIG_MAX_TASKS-1 (excluding idle tasks[0]):
	 * track earliest deadline across TASK_SLEEPING and timed TASK_BLOCKED
	 * tasks using rollover-safe `(mod_s_tick_t)(a - b) < 0`.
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
		} else if (tasks[i].state == TASK_BLOCKED && task_meta[i].has_timeout) {
			if (!found_sleeping ||
			    (mod_s_tick_t)(task_meta[i].wake_tick - best_wake) < 0) {
				best_wake = task_meta[i].wake_tick;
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
static void prio_fallback_timer_cb(void)
{
	prio_sched_tick(fallback_ticks + (mod_tick_t)1U);
}
#endif

static __attribute__((noreturn)) void prio_sched_start(uint32_t tick_hz)
{
	(void)hal_irq_save();
	if (!sched_initialized) {
		prio_sched_init();
	}
	current_tcb = prio_sched_pick_next();
	next_tcb = current_tcb;

	hal_set_reschedule_cb(prio_on_reschedule);
	hal_context_set_cur(&current_tcb->ctx);
	hal_context_set_next(&next_tcb->ctx);

	hal_cpu_init();
	hal_mem_switch(&current_tcb->mem);
#if defined(MOD_HAS_TIME) && MOD_HAS_TIME
	/* SysTick_Handler routes through Layer 1 hal_on_tick() -> kernel/time. */
	hal_timer_init(tick_hz, NULL);
#else
	hal_timer_init(tick_hz, prio_fallback_timer_cb);
#endif
	sched_started = true;
	hal_start_first_task();
}

MOD_INIT_SUBSYS(prio_sched_init);

/* Zero-overhead contract symbol bindings (type-checked via __typeof__). */
MOD_FUNC_IMPL(sched_init, prio_sched_init);
MOD_FUNC_IMPL(sched_create_task, prio_sched_create_task);
MOD_FUNC_IMPL(sched_create_task_prio, prio_sched_create_task_prio);
MOD_FUNC_IMPL(sched_is_started, prio_sched_is_started);
MOD_FUNC_IMPL(sched_get_current, prio_sched_get_current);
MOD_FUNC_IMPL(sched_get_prio, prio_sched_get_prio);
MOD_FUNC_IMPL(sched_get_base_prio, prio_sched_get_base_prio);
MOD_FUNC_IMPL(sched_set_prio_boost, prio_sched_set_prio_boost);
MOD_FUNC_IMPL(sched_tick, prio_sched_tick);
MOD_FUNC_IMPL(sched_sleep_until, prio_sched_sleep_until);
MOD_FUNC_IMPL(sched_yield, prio_sched_yield);
MOD_FUNC_IMPL(sched_pick_next, prio_sched_pick_next);
MOD_FUNC_IMPL(sched_next_wake_tick, prio_sched_next_wake_tick);
MOD_FUNC_IMPL(sched_start, prio_sched_start);
MOD_FUNC_IMPL(sched_block_current, prio_sched_block_current);
MOD_FUNC_IMPL(sched_unblock_one, prio_sched_unblock_one);
MOD_FUNC_IMPL(sched_unblock_all, prio_sched_unblock_all);
MOD_FUNC_IMPL(sched_waitq_peek, prio_sched_waitq_peek);
MOD_FUNC_IMPL(sched_waitq_next, prio_sched_waitq_next);
MOD_FUNC_IMPL(os_task_create, prio_sched_create_task);
MOD_FUNC_IMPL(os_task_create_prio, prio_sched_create_task_prio);
MOD_FUNC_IMPL(os_task_get_prio, prio_os_task_get_prio);
MOD_FUNC_IMPL(os_task_yield, prio_sched_yield);
