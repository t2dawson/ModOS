/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Capability: PROVIDES_EXCLUSIVE NOTIFY
 *
 * Layer 2 Direct-to-Task Notifications Module (`kernel/notify`).
 *
 * Layer boundary: Includes ONLY common/ (`config_check.h`, `module.h`),
 * Layer 1 HAL (`hal/hal_cpu.h`), and Layer 2 contracts (`kernel_config.h`,
 * `internal/sched.h`, `public/notify.h`, `public/status.h`, `public/task.h`).
 * ZERO Layer 0 `arch/`, `soc/`, `board/`, Layer 3 `drivers/`, or Layer 4
 * `examples/` includes.
 *
 * Design highlights:
 *   - Private per-task slot array `s_notify[CONFIG_MAX_TASKS][CONFIG_TASK_NOTIFY_COUNT]`
 *     keeps `tcb_t` and `kernel/internal/sched.h` untouched across both
 *     `sched_rr` and `sched_prio`.
 *   - Backing each slot with `os_waitq_storage_t` reuses `sched_block_current()`
 *     and `sched_unblock_one()` directly without separate scheduler primitives.
 *   - `_notify_on_timeout()` resets `NOTIFY_WAITING -> NOTIFY_NOT_WAITING`
 *     only, preserving any late `NOTIFY_PENDING` posted after wait-queue
 *     removal during a timeout tick.
 *   - Non-ISR APIs uniformly reject `hal_cpu_in_irq()` (`OS_EPERM`, or `0U`
 *     for `os_task_notify_take_indexed()`).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "common/config_check.h"
#include "common/module.h"
#include "hal/hal_cpu.h"
#include "kernel/internal/kernel_config.h"
#include "kernel/internal/sched.h"
#include "kernel/public/notify.h"
#include "kernel/public/status.h"
#include "kernel/public/task.h"

#if !defined(MOD_HAS_SCHED) || !MOD_HAS_SCHED
#error "kernel/notify requires an active SCHED module"
#endif

_Static_assert((uint32_t)CONFIG_MAX_TASKS >= 2U,
               "CONFIG_MAX_TASKS must be >= 2");
_Static_assert((uint32_t)CONFIG_TASK_NOTIFY_COUNT >= 1U,
               "CONFIG_TASK_NOTIFY_COUNT must be >= 1");
_Static_assert(sizeof(k_wait_queue_t) == sizeof(os_waitq_storage_t),
               "k_wait_queue_t must match os_waitq_storage_t");
_Static_assert(_Alignof(k_wait_queue_t) == _Alignof(os_waitq_storage_t),
               "k_wait_queue_t alignment must match os_waitq_storage_t");

typedef enum {
	NOTIFY_NOT_WAITING = 0U,
	NOTIFY_WAITING     = 1U,
	NOTIFY_PENDING     = 2U
} notify_state_t;

typedef struct {
	uint32_t           value;
	notify_state_t     state;
	os_waitq_storage_t wq;
} notify_slot_t;

/*
 * Private per-task notification slots and active timed-wait slot tracker
 * (used by `_notify_on_timeout` since `sched_timeout_cb_t` carries only `tcb_t *`).
 */
static notify_slot_t s_notify[CONFIG_MAX_TASKS][CONFIG_TASK_NOTIFY_COUNT];
static uint32_t      s_waiting_index[CONFIG_MAX_TASKS];
static bool          s_waiting_active[CONFIG_MAX_TASKS];

/*
 * Resolve `task_id` to a valid user task slot `1..CONFIG_MAX_TASKS-1` (idle
 * slot 0 is never a valid notification target). Caller holds IRQ lock or
 * accepts snapshot validity against concurrent task creation.
 */
static os_status_t _resolve_target_id(int task_id, bool from_isr, uint8_t *out_id)
{
	if (out_id == NULL) {
		return OS_EINVAL;
	}

	if (task_id == OS_TASK_SELF) {
		if (from_isr) {
			return OS_EINVAL;
		}
		tcb_t *curr = sched_get_current();
		if (!sched_is_started() || curr == NULL || curr->id == 0U ||
		    (uint32_t)curr->id >= (uint32_t)CONFIG_MAX_TASKS) {
			return OS_EPERM;
		}
		*out_id = curr->id;
		return OS_OK;
	}

	if (task_id <= 0 || task_id >= (int)CONFIG_MAX_TASKS ||
	    os_task_get_prio(task_id) < 0) {
		return OS_EINVAL;
	}

	*out_id = (uint8_t)task_id;
	return OS_OK;
}

/*
 * Timeout hook invoked by the scheduler after unlinking `task` from `slot->wq`
 * on timeout expiration. Only clears `NOTIFY_WAITING -> NOTIFY_NOT_WAITING`
 * so any late `NOTIFY_PENDING` posted after unlink is preserved.
 */
static void _notify_on_timeout(tcb_t *task)
{
	if (task == NULL || task->id == 0U ||
	    (uint32_t)task->id >= (uint32_t)CONFIG_MAX_TASKS) {
		return;
	}

	hal_irq_state_t key = hal_irq_save();
	if (s_waiting_active[task->id]) {
		uint32_t idx = s_waiting_index[task->id];
		s_waiting_active[task->id] = false;
		if (idx < (uint32_t)CONFIG_TASK_NOTIFY_COUNT) {
			notify_slot_t *slot = &s_notify[task->id][idx];
			if (slot->state == NOTIFY_WAITING) {
				slot->state = NOTIFY_NOT_WAITING;
			}
		}
	}
	hal_irq_restore(key);
}

/* Shared notification delivery path for both task and ISR senders. */
static os_status_t _notify_send(int task_id,
                                uint32_t index,
                                uint32_t value,
                                os_notify_action_t action,
                                bool from_isr)
{
	if (!from_isr && hal_cpu_in_irq()) {
		return OS_EPERM;
	}
	if (index >= (uint32_t)CONFIG_TASK_NOTIFY_COUNT) {
		return OS_EINVAL;
	}

	switch (action) {
	case OS_NOTIFY_NO_ACTION:
	case OS_NOTIFY_SET_BITS:
	case OS_NOTIFY_INCREMENT:
	case OS_NOTIFY_SET_OVERWRITE:
	case OS_NOTIFY_SET_IF_EMPTY:
		break;
	default:
		return OS_EINVAL;
	}

	hal_irq_state_t key = hal_irq_save();
	uint8_t target_id = 0U;
	os_status_t rc = _resolve_target_id(task_id, from_isr, &target_id);
	if (rc != OS_OK) {
		hal_irq_restore(key);
		return rc;
	}

	notify_slot_t *slot = &s_notify[target_id][index];
	notify_state_t prev_state = slot->state;

	switch (action) {
	case OS_NOTIFY_NO_ACTION:
		break;
	case OS_NOTIFY_SET_BITS:
		slot->value |= value;
		break;
	case OS_NOTIFY_INCREMENT:
		slot->value++;
		break;
	case OS_NOTIFY_SET_OVERWRITE:
		slot->value = value;
		break;
	case OS_NOTIFY_SET_IF_EMPTY:
		if (prev_state == NOTIFY_PENDING) {
			hal_irq_restore(key);
			return OS_EBUSY;
		}
		slot->value = value;
		break;
	default:
		hal_irq_restore(key);
		return OS_EINVAL;
	}

	slot->state = NOTIFY_PENDING;
	if (prev_state == NOTIFY_WAITING) {
		(void)sched_unblock_one(sched_waitq_from_storage(&slot->wq), OS_OK);
	}

	hal_irq_restore(key);
	return OS_OK;
}

static uint32_t _notify_consume_wait_locked(notify_slot_t *slot, uint32_t clear_on_exit)
{
	uint32_t captured = slot->value;

	slot->value &= ~clear_on_exit;
	slot->state = NOTIFY_NOT_WAITING;
	return captured;
}

static uint32_t _notify_consume_take_locked(notify_slot_t *slot, bool clear_on_exit)
{
	uint32_t count = slot->value;

	if (clear_on_exit) {
		slot->value = 0U;
		slot->state = NOTIFY_NOT_WAITING;
	} else {
		if (slot->value > 0U) {
			slot->value--;
		}
		slot->state = (slot->value > 0U) ? NOTIFY_PENDING : NOTIFY_NOT_WAITING;
	}

	return count;
}

static os_status_t notify_task_notify_indexed(int task_id,
                                              uint32_t index,
                                              uint32_t value,
                                              os_notify_action_t action)
{
	return _notify_send(task_id, index, value, action, false);
}

static os_status_t notify_task_notify_from_isr_indexed(int task_id,
                                                       uint32_t index,
                                                       uint32_t value,
                                                       os_notify_action_t action)
{
	return _notify_send(task_id, index, value, action, true);
}

static os_status_t notify_task_notify_wait_indexed(uint32_t index,
                                                   uint32_t clear_on_entry,
                                                   uint32_t clear_on_exit,
                                                   uint32_t *value_out,
                                                   uint32_t timeout_ms)
{
	if (hal_cpu_in_irq()) {
		return OS_EPERM;
	}
	if (index >= (uint32_t)CONFIG_TASK_NOTIFY_COUNT) {
		return OS_EINVAL;
	}

	hal_irq_state_t key = hal_irq_save();
	uint8_t target_id = 0U;
	os_status_t rc = _resolve_target_id(OS_TASK_SELF, false, &target_id);
	if (rc != OS_OK) {
		hal_irq_restore(key);
		return rc;
	}

	notify_slot_t *slot = &s_notify[target_id][index];
	if (slot->state == NOTIFY_PENDING) {
		uint32_t captured = _notify_consume_wait_locked(slot, clear_on_exit);
		hal_irq_restore(key);
		if (value_out != NULL) {
			*value_out = captured;
		}
		return OS_OK;
	}

	/* Clear requested stale bits on entry only when no notification is already pending. */
	slot->value &= ~clear_on_entry;
	if (timeout_ms == OS_NO_WAIT) {
		hal_irq_restore(key);
		return OS_EBUSY;
	}

	slot->state = NOTIFY_WAITING;
	s_waiting_index[target_id] = index;
	s_waiting_active[target_id] = true;

	/* Transfers `key` ownership to scheduler; restored on block/wakeup exit. */
	rc = sched_block_current(sched_waitq_from_storage(&slot->wq),
	                         timeout_ms, _notify_on_timeout, key);

	hal_irq_state_t post_key = hal_irq_save();
	s_waiting_active[target_id] = false;

	if (rc == OS_OK && slot->state == NOTIFY_PENDING) {
		uint32_t captured = _notify_consume_wait_locked(slot, clear_on_exit);
		hal_irq_restore(post_key);
		if (value_out != NULL) {
			*value_out = captured;
		}
		return OS_OK;
	}

	/* Preserve any late NOTIFY_PENDING; only clear dangling NOTIFY_WAITING. */
	if (slot->state == NOTIFY_WAITING) {
		slot->state = NOTIFY_NOT_WAITING;
	}
	hal_irq_restore(post_key);
	return (rc == OS_OK) ? OS_EAGAIN : rc;
}

static uint32_t notify_task_notify_take_indexed(uint32_t index,
                                                bool clear_on_exit,
                                                uint32_t timeout_ms)
{
	if (hal_cpu_in_irq()) {
		return 0U;
	}
	if (index >= (uint32_t)CONFIG_TASK_NOTIFY_COUNT) {
		return 0U;
	}

	hal_irq_state_t key = hal_irq_save();
	uint8_t target_id = 0U;
	if (_resolve_target_id(OS_TASK_SELF, false, &target_id) != OS_OK) {
		hal_irq_restore(key);
		return 0U;
	}

	notify_slot_t *slot = &s_notify[target_id][index];
	if (slot->state == NOTIFY_PENDING) {
		uint32_t count = _notify_consume_take_locked(slot, clear_on_exit);
		hal_irq_restore(key);
		return count;
	}

	if (timeout_ms == OS_NO_WAIT) {
		hal_irq_restore(key);
		return 0U;
	}

	slot->state = NOTIFY_WAITING;
	s_waiting_index[target_id] = index;
	s_waiting_active[target_id] = true;

	/* Transfers `key` ownership to scheduler; restored on block/wakeup exit. */
	os_status_t rc = sched_block_current(sched_waitq_from_storage(&slot->wq),
	                                     timeout_ms, _notify_on_timeout, key);

	hal_irq_state_t post_key = hal_irq_save();
	s_waiting_active[target_id] = false;

	if (rc == OS_OK && slot->state == NOTIFY_PENDING) {
		uint32_t count = _notify_consume_take_locked(slot, clear_on_exit);
		hal_irq_restore(post_key);
		return count;
	}

	/* Preserve any late NOTIFY_PENDING; only clear dangling NOTIFY_WAITING. */
	if (slot->state == NOTIFY_WAITING) {
		slot->state = NOTIFY_NOT_WAITING;
	}
	hal_irq_restore(post_key);
	return 0U;
}

static os_status_t notify_task_notify_state_clear_indexed(int task_id, uint32_t index)
{
	if (hal_cpu_in_irq()) {
		return OS_EPERM;
	}
	if (index >= (uint32_t)CONFIG_TASK_NOTIFY_COUNT) {
		return OS_EINVAL;
	}

	hal_irq_state_t key = hal_irq_save();
	uint8_t target_id = 0U;
	os_status_t rc = _resolve_target_id(task_id, false, &target_id);
	if (rc != OS_OK) {
		hal_irq_restore(key);
		return rc;
	}

	notify_slot_t *slot = &s_notify[target_id][index];
	if (slot->state == NOTIFY_WAITING) {
		hal_irq_restore(key);
		return OS_EBUSY;
	}
	if (slot->state == NOTIFY_PENDING) {
		slot->state = NOTIFY_NOT_WAITING;
	}

	hal_irq_restore(key);
	return OS_OK;
}

/* Zero-overhead contract symbol bindings (type-checked via __typeof__). */
MOD_FUNC_IMPL(os_task_notify_indexed, notify_task_notify_indexed);
MOD_FUNC_IMPL(os_task_notify_from_isr_indexed, notify_task_notify_from_isr_indexed);
MOD_FUNC_IMPL(os_task_notify_wait_indexed, notify_task_notify_wait_indexed);
MOD_FUNC_IMPL(os_task_notify_take_indexed, notify_task_notify_take_indexed);
MOD_FUNC_IMPL(os_task_notify_state_clear_indexed, notify_task_notify_state_clear_indexed);
