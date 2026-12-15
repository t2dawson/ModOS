/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Capability: PROVIDES_EXCLUSIVE SYNC
 *
 * Layer 2 Synchronization Module: Spinlocks, Counting Semaphores &
 * Priority-Inheritance Mutexes.
 *
 * Layer boundary: Includes ONLY common/ (config_check.h, module.h), Layer 1
 * HAL (hal/hal_cpu.h), and Layer 2 contracts (kernel/internal/sched.h,
 * kernel/public/status.h, kernel/public/sync.h). ZERO Layer 0 arch/, soc/,
 * board/, Layer 3 drivers/, or Layer 4 examples/ includes.
 *
 * Design highlights:
 *   - Spinlocks provide uniprocessor IRQ-safe critical sections callable from
 *     both task and ISR context.
 *   - Counting semaphores perform zero-steal direct token handoffs when
 *     unblocking waiters; non-ISR APIs reject ISR callers with OS_EPERM.
 *   - Mutexes keep `tcb_t` clean by tracking per-task owned mutex lists
 *     (`s_owned_mutexes[]`) and blocked-on-mutex links (`s_waiting_mutex[]`)
 *     privately inside this module, supporting re-entrancy (`lock_count`),
 *     transitive priority inheritance (PI) with cycle protection, multi-mutex
 *     waiter scanning across `sched_waitq_peek()`/`sched_waitq_next()`, and
 *     immediate priority de-boost on unlock or wait timeout.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "common/config_check.h"
#include "common/module.h"
#include "hal/hal_cpu.h"
#include "kernel/internal/sched.h"
#include "kernel/public/status.h"
#include "kernel/public/sync.h"

/* Public opaque wait-queue and spin-key ABI invariants. */
_Static_assert(sizeof(k_wait_queue_t) == 2U * sizeof(void *),
               "k_wait_queue_t must hold opaque head/tail pointers");
_Static_assert(_Alignof(k_wait_queue_t) == _Alignof(void *),
               "k_wait_queue_t alignment must match pointer alignment");
_Static_assert(sizeof(uintptr_t) >= sizeof(hal_irq_state_t),
               "k_spin_key_t.state (uintptr_t) must hold hal_irq_state_t");

/*
 * Private per-task mutex tracking indexed by `tcb_t.id` (0..CONFIG_MAX_TASKS-1):
 *   - `s_owned_mutexes[id]`: singly-linked list of mutexes currently owned by task `id`.
 *   - `s_waiting_mutex[id]`: mutex on which task `id` is currently blocked (or NULL).
 */
static k_mutex_t *s_owned_mutexes[CONFIG_MAX_TASKS];
static k_mutex_t *s_waiting_mutex[CONFIG_MAX_TASKS];

/* -------------------------------------------------------------------------- */
/* Spinlocks (task & ISR safe)                                                */
/* -------------------------------------------------------------------------- */

static void sync_spinlock_init(k_spinlock_t *lock)
{
	if (lock != NULL) {
		lock->locked = 0U;
	}
}

static k_spin_key_t sync_spin_lock(k_spinlock_t *lock)
{
	k_spin_key_t key;
	key.state = (uintptr_t)hal_irq_save();
	if (lock != NULL) {
		lock->locked = 1U;
	}
	return key;
}

static void sync_spin_unlock(k_spinlock_t *lock, k_spin_key_t key)
{
	if (lock != NULL) {
		lock->locked = 0U;
	}
	hal_irq_restore((hal_irq_state_t)key.state);
}

/* -------------------------------------------------------------------------- */
/* Counting Semaphores                                                        */
/* -------------------------------------------------------------------------- */

/*
 * Shared semaphore release helper (caller holds hal_irq_save() lock).
 * Performs a zero-steal direct handoff to the highest-priority (or FIFO)
 * waiting task without incrementing `sem->count`, preventing newly arriving
 * tasks from stealing the token before the woken waiter resumes.
 */
static os_status_t _sem_give_locked(k_sem_t *sem)
{
	if (sched_unblock_one(sched_waitq_from_storage(&sem->waiters), OS_OK) != NULL) {
		return OS_OK;
	}
	if (sem->count >= sem->max_count) {
		return OS_EAGAIN;
	}
	sem->count++;
	return OS_OK;
}

static os_status_t sync_sem_init(k_sem_t *sem, uint32_t initial_count, uint32_t max_count)
{
	if (hal_cpu_in_irq()) {
		return OS_EPERM;
	}
	if (sem == NULL || max_count == 0U || initial_count > max_count) {
		return OS_EINVAL;
	}

	hal_irq_state_t key = hal_irq_save();
	sem->count = initial_count;
	sem->max_count = max_count;
	sem->waiters._priv[0] = NULL;
	sem->waiters._priv[1] = NULL;
	hal_irq_restore(key);
	return OS_OK;
}

static os_status_t sync_sem_take(k_sem_t *sem, uint32_t timeout_ms)
{
	if (hal_cpu_in_irq()) {
		return OS_EPERM;
	}
	if (sem == NULL || sem->max_count == 0U) {
		return OS_EINVAL;
	}

	hal_irq_state_t key = hal_irq_save();
	if (sem->count > 0U) {
		sem->count--;
		hal_irq_restore(key);
		return OS_OK;
	}

	if (timeout_ms == OS_NO_WAIT) {
		hal_irq_restore(key);
		return OS_EBUSY;
	}

	/* Transfers `key` ownership to scheduler; restored on block/error exit. */
	return sched_block_current(sched_waitq_from_storage(&sem->waiters),
	                           timeout_ms, NULL, key);
}

static os_status_t sync_sem_give(k_sem_t *sem)
{
	if (hal_cpu_in_irq()) {
		return OS_EPERM;
	}
	if (sem == NULL || sem->max_count == 0U) {
		return OS_EINVAL;
	}

	hal_irq_state_t key = hal_irq_save();
	os_status_t rc = _sem_give_locked(sem);
	hal_irq_restore(key);
	return rc;
}

static os_status_t sync_sem_take_from_isr(k_sem_t *sem)
{
	if (sem == NULL || sem->max_count == 0U) {
		return OS_EINVAL;
	}

	hal_irq_state_t key = hal_irq_save();
	os_status_t rc;
	if (sem->count > 0U) {
		sem->count--;
		rc = OS_OK;
	} else {
		rc = OS_EBUSY;
	}
	hal_irq_restore(key);
	return rc;
}

static os_status_t sync_sem_give_from_isr(k_sem_t *sem)
{
	if (sem == NULL || sem->max_count == 0U) {
		return OS_EINVAL;
	}

	hal_irq_state_t key = hal_irq_save();
	os_status_t rc = _sem_give_locked(sem);
	hal_irq_restore(key);
	return rc;
}

/* -------------------------------------------------------------------------- */
/* Priority-Inheritance Mutexes                                               */
/* -------------------------------------------------------------------------- */

static void _mutex_add_owned_locked(tcb_t *owner, k_mutex_t *mtx)
{
	mtx->owner = owner;
	mtx->lock_count = 1U;
	mtx->next_owned = s_owned_mutexes[owner->id];
	s_owned_mutexes[owner->id] = mtx;
}

static void _mutex_remove_owned_locked(tcb_t *owner, k_mutex_t *mtx)
{
	k_mutex_t **pp = &s_owned_mutexes[owner->id];
	while (*pp != NULL) {
		if (*pp == mtx) {
			*pp = mtx->next_owned;
			break;
		}
		pp = &((*pp)->next_owned);
	}
	mtx->next_owned = NULL;
	mtx->owner = NULL;
}

/*
 * Compute a task's effective priority as max(base_prio, max waiter prio across
 * all mutexes it currently owns). Iterating via sched_waitq_peek/next works
 * identically across both sched_prio and sched_rr.
 */
static uint8_t _mutex_compute_effective_prio_locked(const tcb_t *task)
{
	if (task == NULL || task->id == 0U ||
	    (uint32_t)task->id >= (uint32_t)CONFIG_MAX_TASKS) {
		return 0U;
	}

	uint8_t best = sched_get_base_prio(task);
	for (k_mutex_t *m = s_owned_mutexes[task->id]; m != NULL; m = m->next_owned) {
		for (tcb_t *w = sched_waitq_peek(sched_waitq_from_storage_const(&m->waiters));
		     w != NULL;
		     w = sched_waitq_next(w)) {
			uint8_t wp = sched_get_prio(w);
			if (wp > best) {
				best = wp;
			}
		}
	}
	return best;
}

/*
 * Propagate priority inheritance transitively up the wait-for-mutex chain
 * starting at `owner`, guarded against wait cycles via `visited[]` and
 * bounded by `CONFIG_MAX_TASKS`.
 */
static void _mutex_boost_chain_locked(tcb_t *owner, uint8_t boost_prio)
{
	bool visited[CONFIG_MAX_TASKS];
	for (uint32_t i = 0U; i < (uint32_t)CONFIG_MAX_TASKS; ++i) {
		visited[i] = false;
	}

	tcb_t *curr = owner;
	for (uint32_t depth = 0U;
	     depth < (uint32_t)CONFIG_MAX_TASKS && curr != NULL &&
	     curr->id != 0U && (uint32_t)curr->id < (uint32_t)CONFIG_MAX_TASKS;
	     ++depth) {
		if (visited[curr->id]) {
			break;
		}
		visited[curr->id] = true;

		if (sched_get_prio(curr) >= boost_prio) {
			break;
		}
		sched_set_prio_boost(curr, boost_prio);

		k_mutex_t *w = s_waiting_mutex[curr->id];
		curr = (w != NULL) ? (tcb_t *)w->owner : NULL;
	}
}

/*
 * Recompute effective priority along the owner chain after a waiter leaves
 * (via unlock or timeout). Stops early once a task's effective priority does
 * not change, and guards against wait cycles via `visited[]` + `depth`.
 */
static void _mutex_recompute_chain_locked(tcb_t *start_task)
{
	bool visited[CONFIG_MAX_TASKS];
	for (uint32_t i = 0U; i < (uint32_t)CONFIG_MAX_TASKS; ++i) {
		visited[i] = false;
	}

	tcb_t *curr = start_task;
	for (uint32_t depth = 0U;
	     depth < (uint32_t)CONFIG_MAX_TASKS && curr != NULL &&
	     curr->id != 0U && (uint32_t)curr->id < (uint32_t)CONFIG_MAX_TASKS;
	     ++depth) {
		if (visited[curr->id]) {
			break;
		}
		visited[curr->id] = true;

		uint8_t old_prio = sched_get_prio(curr);
		uint8_t new_prio = _mutex_compute_effective_prio_locked(curr);
		if (new_prio == old_prio) {
			break;
		}
		sched_set_prio_boost(curr, new_prio);

		k_mutex_t *w = s_waiting_mutex[curr->id];
		curr = (w != NULL) ? (tcb_t *)w->owner : NULL;
	}
}

/*
 * Scheduler timeout callback invoked after `task` has been unlinked from the
 * mutex wait queue and before `sched_pick_next()` runs, ensuring immediate
 * priority de-boost of the mutex owner chain.
 */
static void _mutex_on_timeout(tcb_t *task)
{
	if (task == NULL || task->id == 0U ||
	    (uint32_t)task->id >= (uint32_t)CONFIG_MAX_TASKS) {
		return;
	}

	hal_irq_state_t key = hal_irq_save();
	k_mutex_t *mtx = s_waiting_mutex[task->id];
	s_waiting_mutex[task->id] = NULL;

	if (mtx != NULL && mtx->owner != NULL) {
		_mutex_recompute_chain_locked((tcb_t *)mtx->owner);
	}
	hal_irq_restore(key);
}

static os_status_t sync_mutex_init(k_mutex_t *mtx)
{
	if (hal_cpu_in_irq()) {
		return OS_EPERM;
	}
	if (mtx == NULL) {
		return OS_EINVAL;
	}

	hal_irq_state_t key = hal_irq_save();
	mtx->owner = NULL;
	mtx->lock_count = 0U;
	mtx->waiters._priv[0] = NULL;
	mtx->waiters._priv[1] = NULL;
	mtx->next_owned = NULL;
	hal_irq_restore(key);
	return OS_OK;
}

static os_status_t sync_mutex_lock(k_mutex_t *mtx, uint32_t timeout_ms)
{
	if (hal_cpu_in_irq()) {
		return OS_EPERM;
	}
	if (mtx == NULL) {
		return OS_EINVAL;
	}

	hal_irq_state_t key = hal_irq_save();
	tcb_t *curr = sched_get_current();
	if (!sched_is_started() || curr == NULL || curr->id == 0U ||
	    (uint32_t)curr->id >= (uint32_t)CONFIG_MAX_TASKS) {
		hal_irq_restore(key);
		return OS_EPERM;
	}

	if (mtx->owner == NULL) {
		_mutex_add_owned_locked(curr, mtx);
		hal_irq_restore(key);
		return OS_OK;
	}

	if ((tcb_t *)mtx->owner == curr) {
		if (mtx->lock_count == UINT32_MAX) {
			hal_irq_restore(key);
			return OS_EAGAIN;
		}
		mtx->lock_count++;
		hal_irq_restore(key);
		return OS_OK;
	}

	if (timeout_ms == OS_NO_WAIT) {
		hal_irq_restore(key);
		return OS_EBUSY;
	}

	/*
	 * Detect wait-for-graph deadlocks before blocking: if walking the owner
	 * chain from `mtx->owner` reaches `curr`, blocking would form an AB-BA
	 * cycle, so abort immediately with OS_EDEADLK.
	 */
	bool visited[CONFIG_MAX_TASKS];
	for (uint32_t i = 0U; i < (uint32_t)CONFIG_MAX_TASKS; ++i) {
		visited[i] = false;
	}
	visited[curr->id] = true;

	tcb_t *walk = (tcb_t *)mtx->owner;
	for (uint32_t depth = 0U;
	     depth < (uint32_t)CONFIG_MAX_TASKS && walk != NULL &&
	     walk->id != 0U && (uint32_t)walk->id < (uint32_t)CONFIG_MAX_TASKS;
	     ++depth) {
		if (walk == curr) {
			hal_irq_restore(key);
			return OS_EDEADLK;
		}
		if (visited[walk->id]) {
			break;
		}
		visited[walk->id] = true;

		k_mutex_t *w = s_waiting_mutex[walk->id];
		walk = (w != NULL) ? (tcb_t *)w->owner : NULL;
	}

	/*
	 * Record wait link and boost the owner chain BEFORE blocking so both
	 * current owners and any later transitive boosters see the full chain.
	 */
	s_waiting_mutex[curr->id] = mtx;
	_mutex_boost_chain_locked((tcb_t *)mtx->owner, sched_get_prio(curr));

	os_status_t rc = sched_block_current(sched_waitq_from_storage(&mtx->waiters),
	                                   timeout_ms, _mutex_on_timeout, key);
	if (rc != OS_OK) {
		hal_irq_state_t clean_key = hal_irq_save();
		if (s_waiting_mutex[curr->id] == mtx) {
			s_waiting_mutex[curr->id] = NULL;
		}
		hal_irq_restore(clean_key);
	}
	return rc;
}

static os_status_t sync_mutex_unlock(k_mutex_t *mtx)
{
	if (hal_cpu_in_irq()) {
		return OS_EPERM;
	}
	if (mtx == NULL) {
		return OS_EINVAL;
	}

	hal_irq_state_t key = hal_irq_save();
	tcb_t *curr = sched_get_current();
	if (!sched_is_started() || curr == NULL || curr->id == 0U ||
	    (uint32_t)curr->id >= (uint32_t)CONFIG_MAX_TASKS) {
		hal_irq_restore(key);
		return OS_EPERM;
	}

	if ((tcb_t *)mtx->owner != curr || mtx->lock_count == 0U) {
		hal_irq_restore(key);
		return OS_EPERM;
	}

	mtx->lock_count--;
	if (mtx->lock_count > 0U) {
		hal_irq_restore(key);
		return OS_OK;
	}

	_mutex_remove_owned_locked(curr, mtx);

	/*
	 * Zero-steal ownership handoff: wake the highest-priority (or FIFO)
	 * waiter and assign `mtx->owner` directly to it before de-boosting `curr`.
	 */
	tcb_t *next_owner = sched_unblock_one(sched_waitq_from_storage(&mtx->waiters), OS_OK);
	if (next_owner != NULL &&
	    (uint32_t)next_owner->id < (uint32_t)CONFIG_MAX_TASKS) {
		s_waiting_mutex[next_owner->id] = NULL;
		_mutex_add_owned_locked(next_owner, mtx);
		_mutex_recompute_chain_locked(next_owner);
	}

	_mutex_recompute_chain_locked(curr);

	hal_irq_restore(key);
	return OS_OK;
}

/* Zero-overhead contract symbol bindings (type-checked via __typeof__). */
MOD_FUNC_IMPL(k_spinlock_init, sync_spinlock_init);
MOD_FUNC_IMPL(k_spin_lock, sync_spin_lock);
MOD_FUNC_IMPL(k_spin_unlock, sync_spin_unlock);

MOD_FUNC_IMPL(k_sem_init, sync_sem_init);
MOD_FUNC_IMPL(k_sem_take, sync_sem_take);
MOD_FUNC_IMPL(k_sem_give, sync_sem_give);
MOD_FUNC_IMPL(k_sem_take_from_isr, sync_sem_take_from_isr);
MOD_FUNC_IMPL(k_sem_give_from_isr, sync_sem_give_from_isr);

MOD_FUNC_IMPL(k_mutex_init, sync_mutex_init);
MOD_FUNC_IMPL(k_mutex_lock, sync_mutex_lock);
MOD_FUNC_IMPL(k_mutex_unlock, sync_mutex_unlock);
