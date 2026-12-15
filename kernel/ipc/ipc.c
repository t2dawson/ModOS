/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Capability: PROVIDES_EXCLUSIVE IPC
 *
 * Layer 2 IPC Module: Fixed-Size Message Queues (`k_msgq_t`).
 *
 * Layer boundary: Includes ONLY common/ (config_check.h, module.h), Layer 1
 * HAL (hal/hal_cpu.h), and Layer 2 contracts (kernel/internal/sched.h,
 * kernel/public/status.h, kernel/public/ipc.h). ZERO Layer 0 arch/, soc/,
 * board/, Layer 3 drivers/, or Layer 4 examples/ includes.
 *
 * Design highlights:
 *   - Freestanding byte-copy helper (`_ipc_copy`) avoids libc `memcpy`.
 *   - Per-task blocked-buffer pointers (`s_wait_tx_buf[]`, `s_wait_rx_buf[]`)
 *     enable zero-steal direct handoffs across both task and ISR paths:
 *       * Send with a waiting receiver copies directly into `rx_buf` without
 *         touching the ring buffer, preventing preemption steals.
 *       * Recv on a full queue pops a message and immediately promotes the
 *         head blocked sender's `tx_buf` into the freed slot.
 *   - Non-ISR APIs (`k_msgq_init`, `k_msgq_send`, `k_msgq_recv`, `k_msgq_purge`)
 *     uniformly reject ISR callers with `OS_EPERM`.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "common/config_check.h"
#include "common/module.h"
#include "hal/hal_cpu.h"
#include "kernel/internal/sched.h"
#include "kernel/public/ipc.h"
#include "kernel/public/status.h"

/* Public opaque wait-queue ABI invariants. */
_Static_assert(sizeof(k_wait_queue_t) == 2U * sizeof(void *),
               "k_wait_queue_t must hold opaque head/tail pointers");
_Static_assert(_Alignof(k_wait_queue_t) == _Alignof(void *),
               "k_wait_queue_t alignment must match pointer alignment");

/*
 * Private per-task pending send/receive payload pointers indexed by
 * `tcb_t.id` (0..CONFIG_MAX_TASKS-1) for zero-steal handoffs.
 */
static const void *s_wait_tx_buf[CONFIG_MAX_TASKS];
static void       *s_wait_rx_buf[CONFIG_MAX_TASKS];

static void _ipc_copy(void *dst, const void *src, size_t n)
{
	uint8_t *d = (uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;

	for (size_t i = 0U; i < n; ++i) {
		d[i] = s[i];
	}
}

static bool _msgq_is_valid(const k_msgq_t *q)
{
	return (q != NULL) &&
	       (q->buf != NULL) &&
	       (q->msg_size > 0U) &&
	       (q->capacity > 0U) &&
	       (q->msg_size <= (SIZE_MAX / (size_t)q->capacity)) &&
	       (q->used <= q->capacity) &&
	       (q->head < q->capacity) &&
	       (q->tail < q->capacity);
}

static void _ipc_send_on_timeout(tcb_t *task)
{
	if (task != NULL && (uint32_t)task->id < (uint32_t)CONFIG_MAX_TASKS) {
		hal_irq_state_t key = hal_irq_save();
		s_wait_tx_buf[task->id] = NULL;
		hal_irq_restore(key);
	}
}

static void _ipc_recv_on_timeout(tcb_t *task)
{
	if (task != NULL && (uint32_t)task->id < (uint32_t)CONFIG_MAX_TASKS) {
		hal_irq_state_t key = hal_irq_save();
		s_wait_rx_buf[task->id] = NULL;
		hal_irq_restore(key);
	}
}

/*
 * Shared non-blocking send helper (caller holds hal_irq_save() lock).
 * When a receiver is already blocked (`q->recv_waiters` non-empty, `used == 0`),
 * delivers `msg` directly into its `s_wait_rx_buf` without enqueueing into
 * `q->buf` (zero-steal). Otherwise appends into the ring buffer if space exists.
 */
static os_status_t _msgq_try_send_locked(k_msgq_t *q, const void *msg)
{
	tcb_t *rx_task = sched_unblock_one(sched_waitq_from_storage(&q->recv_waiters), OS_OK);
	if (rx_task != NULL) {
		if ((uint32_t)rx_task->id < (uint32_t)CONFIG_MAX_TASKS) {
			void *rx_buf = s_wait_rx_buf[rx_task->id];
			s_wait_rx_buf[rx_task->id] = NULL;
			if (rx_buf != NULL) {
				_ipc_copy(rx_buf, msg, q->msg_size);
			}
		}
		return OS_OK;
	}

	if (q->used >= q->capacity) {
		return OS_EBUSY;
	}

	uint8_t *slot = (uint8_t *)q->buf + ((size_t)q->tail * q->msg_size);
	_ipc_copy(slot, msg, q->msg_size);
	q->tail++;
	if (q->tail >= q->capacity) {
		q->tail = 0U;
	}
	q->used++;
	return OS_OK;
}

/*
 * Shared non-blocking receive helper (caller holds hal_irq_save() lock).
 * Pops the oldest queued message into `msg_out`, then promotes the head
 * blocked sender (if any) directly into the freed ring-buffer slot so a
 * preempting sender cannot steal the vacated capacity.
 */
static os_status_t _msgq_try_recv_locked(k_msgq_t *q, void *msg_out)
{
	if (q->used == 0U) {
		return OS_EBUSY;
	}

	const uint8_t *slot = (const uint8_t *)q->buf + ((size_t)q->head * q->msg_size);
	_ipc_copy(msg_out, slot, q->msg_size);
	q->head++;
	if (q->head >= q->capacity) {
		q->head = 0U;
	}
	q->used--;

	tcb_t *tx_task = sched_unblock_one(sched_waitq_from_storage(&q->send_waiters), OS_OK);
	if (tx_task != NULL && (uint32_t)tx_task->id < (uint32_t)CONFIG_MAX_TASKS) {
		const void *tx_buf = s_wait_tx_buf[tx_task->id];
		s_wait_tx_buf[tx_task->id] = NULL;
		if (tx_buf != NULL) {
			uint8_t *tx_slot = (uint8_t *)q->buf + ((size_t)q->tail * q->msg_size);
			_ipc_copy(tx_slot, tx_buf, q->msg_size);
			q->tail++;
			if (q->tail >= q->capacity) {
				q->tail = 0U;
			}
			q->used++;
		}
	}

	return OS_OK;
}

static os_status_t ipc_msgq_init(k_msgq_t *q, void *buf, size_t msg_size, uint32_t capacity)
{
	if (hal_cpu_in_irq()) {
		return OS_EPERM;
	}
	if (q == NULL || buf == NULL || msg_size == 0U || capacity == 0U ||
	    msg_size > (SIZE_MAX / (size_t)capacity)) {
		return OS_EINVAL;
	}

	hal_irq_state_t key = hal_irq_save();
	q->buf = buf;
	q->msg_size = msg_size;
	q->capacity = capacity;
	q->head = 0U;
	q->tail = 0U;
	q->used = 0U;
	q->send_waiters._priv[0] = NULL;
	q->send_waiters._priv[1] = NULL;
	q->recv_waiters._priv[0] = NULL;
	q->recv_waiters._priv[1] = NULL;
	hal_irq_restore(key);
	return OS_OK;
}

static os_status_t ipc_msgq_send(k_msgq_t *q, const void *msg, uint32_t timeout_ms)
{
	if (hal_cpu_in_irq()) {
		return OS_EPERM;
	}
	if (msg == NULL) {
		return OS_EINVAL;
	}

	hal_irq_state_t key = hal_irq_save();
	if (!_msgq_is_valid(q)) {
		hal_irq_restore(key);
		return OS_EINVAL;
	}

	if (_msgq_try_send_locked(q, msg) == OS_OK) {
		hal_irq_restore(key);
		return OS_OK;
	}

	if (timeout_ms == OS_NO_WAIT) {
		hal_irq_restore(key);
		return OS_EBUSY;
	}

	tcb_t *curr = sched_get_current();
	if (!sched_is_started() || curr == NULL || curr->id == 0U ||
	    (uint32_t)curr->id >= (uint32_t)CONFIG_MAX_TASKS) {
		hal_irq_restore(key);
		return OS_EPERM;
	}

	s_wait_tx_buf[curr->id] = msg;
	os_status_t rc = sched_block_current(sched_waitq_from_storage(&q->send_waiters),
	                                   timeout_ms, _ipc_send_on_timeout, key);
	if (rc != OS_OK) {
		hal_irq_state_t clean_key = hal_irq_save();
		if (s_wait_tx_buf[curr->id] == msg) {
			s_wait_tx_buf[curr->id] = NULL;
		}
		hal_irq_restore(clean_key);
	}
	return rc;
}

static os_status_t ipc_msgq_recv(k_msgq_t *q, void *msg_out, uint32_t timeout_ms)
{
	if (hal_cpu_in_irq()) {
		return OS_EPERM;
	}
	if (msg_out == NULL) {
		return OS_EINVAL;
	}

	hal_irq_state_t key = hal_irq_save();
	if (!_msgq_is_valid(q)) {
		hal_irq_restore(key);
		return OS_EINVAL;
	}

	if (_msgq_try_recv_locked(q, msg_out) == OS_OK) {
		hal_irq_restore(key);
		return OS_OK;
	}

	if (timeout_ms == OS_NO_WAIT) {
		hal_irq_restore(key);
		return OS_EBUSY;
	}

	tcb_t *curr = sched_get_current();
	if (!sched_is_started() || curr == NULL || curr->id == 0U ||
	    (uint32_t)curr->id >= (uint32_t)CONFIG_MAX_TASKS) {
		hal_irq_restore(key);
		return OS_EPERM;
	}

	s_wait_rx_buf[curr->id] = msg_out;
	os_status_t rc = sched_block_current(sched_waitq_from_storage(&q->recv_waiters),
	                                   timeout_ms, _ipc_recv_on_timeout, key);
	if (rc != OS_OK) {
		hal_irq_state_t clean_key = hal_irq_save();
		if (s_wait_rx_buf[curr->id] == msg_out) {
			s_wait_rx_buf[curr->id] = NULL;
		}
		hal_irq_restore(clean_key);
	}
	return rc;
}

static os_status_t ipc_msgq_send_from_isr(k_msgq_t *q, const void *msg)
{
	if (msg == NULL) {
		return OS_EINVAL;
	}

	hal_irq_state_t key = hal_irq_save();
	if (!_msgq_is_valid(q)) {
		hal_irq_restore(key);
		return OS_EINVAL;
	}

	os_status_t rc = _msgq_try_send_locked(q, msg);
	hal_irq_restore(key);
	return rc;
}

static os_status_t ipc_msgq_recv_from_isr(k_msgq_t *q, void *msg_out)
{
	if (msg_out == NULL) {
		return OS_EINVAL;
	}

	hal_irq_state_t key = hal_irq_save();
	if (!_msgq_is_valid(q)) {
		hal_irq_restore(key);
		return OS_EINVAL;
	}

	os_status_t rc = _msgq_try_recv_locked(q, msg_out);
	hal_irq_restore(key);
	return rc;
}

static uint32_t ipc_msgq_count(const k_msgq_t *q)
{
	if (q == NULL) {
		return 0U;
	}

	hal_irq_state_t key = hal_irq_save();
	uint32_t used = _msgq_is_valid(q) ? q->used : 0U;
	hal_irq_restore(key);
	return used;
}

static os_status_t ipc_msgq_purge(k_msgq_t *q)
{
	if (hal_cpu_in_irq()) {
		return OS_EPERM;
	}

	hal_irq_state_t key = hal_irq_save();
	if (!_msgq_is_valid(q)) {
		hal_irq_restore(key);
		return OS_EINVAL;
	}

	for (tcb_t *t = sched_waitq_peek(sched_waitq_from_storage_const(&q->send_waiters));
	     t != NULL;
	     t = sched_waitq_next(t)) {
		if ((uint32_t)t->id < (uint32_t)CONFIG_MAX_TASKS) {
			s_wait_tx_buf[t->id] = NULL;
		}
	}

	for (tcb_t *t = sched_waitq_peek(sched_waitq_from_storage_const(&q->recv_waiters));
	     t != NULL;
	     t = sched_waitq_next(t)) {
		if ((uint32_t)t->id < (uint32_t)CONFIG_MAX_TASKS) {
			s_wait_rx_buf[t->id] = NULL;
		}
	}

	(void)sched_unblock_all(sched_waitq_from_storage(&q->send_waiters), OS_EAGAIN);
	(void)sched_unblock_all(sched_waitq_from_storage(&q->recv_waiters), OS_EAGAIN);
	q->head = 0U;
	q->tail = 0U;
	q->used = 0U;

	hal_irq_restore(key);
	return OS_OK;
}

/* Zero-overhead contract symbol bindings (type-checked via __typeof__). */
MOD_FUNC_IMPL(k_msgq_init, ipc_msgq_init);
MOD_FUNC_IMPL(k_msgq_send, ipc_msgq_send);
MOD_FUNC_IMPL(k_msgq_recv, ipc_msgq_recv);
MOD_FUNC_IMPL(k_msgq_send_from_isr, ipc_msgq_send_from_isr);
MOD_FUNC_IMPL(k_msgq_recv_from_isr, ipc_msgq_recv_from_isr);
MOD_FUNC_IMPL(k_msgq_count, ipc_msgq_count);
MOD_FUNC_IMPL(k_msgq_purge, ipc_msgq_purge);
