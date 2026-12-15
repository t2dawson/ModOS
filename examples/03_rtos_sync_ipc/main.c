/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Layer 4 User Application: Stage 4 Priority Scheduler, Sync & IPC Test Suite.
 *
 * Layer boundary: Includes ONLY standard headers (<stdbool.h>, <stddef.h>,
 * <stdint.h>), modos_autoconf.h, and Layer 2 public kernel contracts
 * (kernel/public/{device,io,ipc,status,sync,task,time}.h). ZERO hal/, arch/,
 * soc/, board/, or kernel/internal/ includes.
 *
 * Task topology (5 persistent user tasks; slots 1..5 inside CONFIG_MAX_TASKS=8):
 *   - coord       (prio 16): drives Tests 1..5 and prints all results.
 *   - spinner     (prio  1): blocked except during Test 4 to prevent tickless idle.
 *   - worker_low  (prio  4): low-priority worker for PI, deadlock, sem, and purge.
 *   - worker_mid  (prio  8): medium-priority worker verifying PI prevents preemption.
 *   - worker_high (prio 12): high-priority worker for PI boost, sem order, and IPC.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "modos_autoconf.h"
#include "kernel/public/device.h"
#include "kernel/public/io.h"
#include "kernel/public/ipc.h"
#include "kernel/public/status.h"
#include "kernel/public/sync.h"
#include "kernel/public/task.h"
#include "kernel/public/time.h"

/* Worker command codes dispatched by `coord`. */
typedef enum {
	LOW_CMD_NONE = 0,
	LOW_CMD_NO_WAIT_AND_WRONG_UNLOCK,
	LOW_CMD_DEADLOCK_SETUP_B,
	LOW_CMD_PI_HOLD_AND_UNLOCK,
	LOW_CMD_TIMED_PI_HOLD,
	LOW_CMD_SEM_TAKE_WAIT,
	LOW_CMD_MSGQ_RECV_PURGE,
	LOW_CMD_MSGQ_SEND_PURGE
} low_cmd_t;

typedef enum {
	HIGH_CMD_NONE = 0,
	HIGH_CMD_PI_CONTEND,
	HIGH_CMD_PI_TIMED_CONTEND,
	HIGH_CMD_SEM_TAKE_WAIT,
	HIGH_CMD_MSGQ_RECV_HANDOFF
} high_cmd_t;

/* Task IDs recorded by main() for os_task_get_prio() assertions. */
static int s_coord_id = -1;
static int s_spin_id  = -1;
static int s_low_id   = -1;
static int s_mid_id   = -1;
static int s_high_id  = -1;

/* Shared test synchronization primitives. */
static k_mutex_t s_mtx_a = K_MUTEX_INIT;
static k_mutex_t s_mtx_b = K_MUTEX_INIT;
static k_sem_t   s_test_sem = K_SEM_INIT(0U, 2U);
static k_sem_t   s_dummy_sem = K_SEM_INIT(0U, 1U);
static uint32_t  s_q_buf[2];
static k_msgq_t  s_msgq = K_MSGQ_INIT(s_q_buf, sizeof(uint32_t), 2U);

/* Per-worker command / handshake semaphores. */
static k_sem_t s_spin_start_sem   = K_SEM_INIT(0U, 1U);
static k_sem_t s_spin_stopped_sem = K_SEM_INIT(0U, 1U);
static volatile bool s_spin_active = false;

static k_sem_t s_low_go    = K_SEM_INIT(0U, 1U);
static k_sem_t s_low_go2   = K_SEM_INIT(0U, 1U);
static k_sem_t s_low_done  = K_SEM_INIT(0U, 1U);
static volatile low_cmd_t s_low_cmd = LOW_CMD_NONE;

static k_sem_t s_mid_go    = K_SEM_INIT(0U, 1U);
static k_sem_t s_mid_done  = K_SEM_INIT(0U, 1U);

static k_sem_t s_high_go   = K_SEM_INIT(0U, 1U);
static k_sem_t s_high_done = K_SEM_INIT(0U, 1U);
static volatile high_cmd_t s_high_cmd = HIGH_CMD_NONE;

static k_sem_t s_any_done  = K_SEM_INIT(0U, 4U);

/* Shared worker observation fields read by `coord` after completion handshakes. */
static volatile bool        s_low_nowait_ok    = false;
static volatile os_status_t s_low_deadlock_rc  = OS_ERR;
static volatile os_status_t s_low_rc           = OS_OK;
static volatile int         s_low_self_prio    = -1;

static volatile os_status_t s_high_rc          = OS_OK;
static volatile int         s_high_obs_low_p   = -1;
static volatile uint32_t    s_high_rx_val      = 0U;

static volatile char     s_seq[8];
static volatile uint32_t s_seq_idx = 0U;

static void print_u32(uint32_t val)
{
	char buf[16];
	unsigned int pos = 0U;

	if (val == 0U) {
		os_puts("0");
		return;
	}

	while (val > 0U && pos < (sizeof(buf) - 1U)) {
		buf[pos++] = (char)('0' + (val % 10U));
		val /= 10U;
	}

	for (unsigned int i = 0U; i < (pos / 2U); ++i) {
		char tmp = buf[i];
		buf[i] = buf[pos - 1U - i];
		buf[pos - 1U - i] = tmp;
	}
	buf[pos] = '\0';
	os_puts(buf);
}

static void record_seq(char tag)
{
	uint32_t idx = s_seq_idx;
	if (idx < (sizeof(s_seq) - 1U)) {
		s_seq[idx] = tag;
		s_seq_idx = idx + 1U;
	}
}

static void spinner_task(void)
{
	for (;;) {
		(void)k_sem_take(&s_spin_start_sem, OS_WAIT_FOREVER);
		while (s_spin_active) {
			__asm__ volatile ("nop");
		}
		(void)k_sem_give(&s_spin_stopped_sem);
	}
}

static void worker_low_task(void)
{
	for (;;) {
		(void)k_sem_take(&s_low_go, OS_WAIT_FOREVER);

		switch (s_low_cmd) {
		case LOW_CMD_NO_WAIT_AND_WRONG_UNLOCK: {
			os_status_t r1 = k_mutex_lock(&s_mtx_a, OS_NO_WAIT);
			os_status_t r2 = k_mutex_unlock(&s_mtx_a);
			s_low_nowait_ok = (r1 == OS_EBUSY) && (r2 == OS_EPERM);
			(void)k_sem_give(&s_low_done);
			break;
		}
		case LOW_CMD_DEADLOCK_SETUP_B: {
			os_status_t lb = k_mutex_lock(&s_mtx_b, OS_WAIT_FOREVER);
			(void)k_sem_give(&s_low_done);
			/*
			 * Resumes right after `coord` (prio 16) blocks on `s_mtx_b`,
			 * forming an AB-BA wait cycle when `worker_low` requests `s_mtx_a`.
			 */
			os_status_t la = k_mutex_lock(&s_mtx_a, OS_WAIT_FOREVER);
			s_low_deadlock_rc = (lb == OS_OK) ? la : lb;
			(void)k_mutex_unlock(&s_mtx_b);
			(void)k_sem_give(&s_low_done);
			break;
		}
		case LOW_CMD_PI_HOLD_AND_UNLOCK: {
			os_status_t la = k_mutex_lock(&s_mtx_a, OS_WAIT_FOREVER);
			(void)k_sem_give(&s_low_done);
			/* Wait until `coord` arms `worker_high` and blocks so PI boost fires. */
			(void)k_sem_take(&s_low_go2, OS_WAIT_FOREVER);
			s_low_self_prio = os_task_get_prio(OS_TASK_SELF);
			/* Wake `worker_mid` (prio 8); boosted prio 12 must prevent preemption. */
			(void)k_sem_give(&s_mid_go);
			/* Let `coord` inspect boosted priority while `s_mtx_a` is still held. */
			(void)k_sem_give(&s_low_done);
			record_seq('L');
			if (la == OS_OK) {
				(void)k_mutex_unlock(&s_mtx_a);
			}
			break;
		}
		case LOW_CMD_TIMED_PI_HOLD: {
			os_status_t la = k_mutex_lock(&s_mtx_a, OS_WAIT_FOREVER);
			(void)k_sem_give(&s_low_done);
			(void)k_sem_take(&s_low_go2, OS_WAIT_FOREVER);
			s_low_self_prio = os_task_get_prio(OS_TASK_SELF);
			(void)k_sem_give(&s_low_done);
			/* Wait until `worker_high`'s timed lock fails and triggers de-boost. */
			(void)k_sem_take(&s_low_go2, OS_WAIT_FOREVER);
			if (la == OS_OK) {
				(void)k_mutex_unlock(&s_mtx_a);
			}
			(void)k_sem_give(&s_low_done);
			break;
		}
		case LOW_CMD_SEM_TAKE_WAIT:
			s_low_rc = k_sem_take(&s_test_sem, OS_WAIT_FOREVER);
			record_seq('L');
			(void)k_sem_give(&s_any_done);
			break;
		case LOW_CMD_MSGQ_RECV_PURGE: {
			uint32_t rx = 0U;
			s_low_rc = k_msgq_recv(&s_msgq, &rx, OS_WAIT_FOREVER);
			(void)k_sem_give(&s_low_done);
			break;
		}
		case LOW_CMD_MSGQ_SEND_PURGE: {
			uint32_t tx = 0xDEADBEEFU;
			s_low_rc = k_msgq_send(&s_msgq, &tx, OS_WAIT_FOREVER);
			(void)k_sem_give(&s_low_done);
			break;
		}
		default:
			break;
		}
	}
}

static void worker_mid_task(void)
{
	for (;;) {
		(void)k_sem_take(&s_mid_go, OS_WAIT_FOREVER);
		record_seq('M');
		(void)k_sem_give(&s_mid_done);
	}
}

static void worker_high_task(void)
{
	for (;;) {
		(void)k_sem_take(&s_high_go, OS_WAIT_FOREVER);

		switch (s_high_cmd) {
		case HIGH_CMD_PI_CONTEND: {
			os_status_t rc = k_mutex_lock(&s_mtx_a, OS_WAIT_FOREVER);
			record_seq('H');
			s_high_obs_low_p = os_task_get_prio(s_low_id);
			s_high_rc = rc;
			if (rc == OS_OK) {
				(void)k_mutex_unlock(&s_mtx_a);
			}
			(void)k_sem_give(&s_high_done);
			break;
		}
		case HIGH_CMD_PI_TIMED_CONTEND:
			s_high_rc = k_mutex_lock(&s_mtx_a, 20U);
			/* Priority of `worker_low` must already be restored to 4 on timeout. */
			s_high_obs_low_p = os_task_get_prio(s_low_id);
			if (s_high_rc == OS_OK) {
				(void)k_mutex_unlock(&s_mtx_a);
			}
			(void)k_sem_give(&s_high_done);
			break;
		case HIGH_CMD_SEM_TAKE_WAIT:
			s_high_rc = k_sem_take(&s_test_sem, OS_WAIT_FOREVER);
			record_seq('H');
			(void)k_sem_give(&s_any_done);
			break;
		case HIGH_CMD_MSGQ_RECV_HANDOFF: {
			uint32_t rx = 0U;
			s_high_rc = k_msgq_recv(&s_msgq, &rx, OS_WAIT_FOREVER);
			s_high_rx_val = rx;
			(void)k_sem_give(&s_high_done);
			break;
		}
		default:
			break;
		}
	}
}

static bool run_test1_mutex(void)
{
	bool ok = true;

	/* Verify initial priorities across all 5 persistent user tasks. */
	if (os_task_get_prio(s_coord_id) != 16 ||
	    os_task_get_prio(s_high_id)  != 12 ||
	    os_task_get_prio(s_mid_id)   != 8  ||
	    os_task_get_prio(s_low_id)   != 4  ||
	    os_task_get_prio(s_spin_id)  != 1) {
		ok = false;
	}

	if (k_mutex_init(&s_mtx_a) != OS_OK || k_mutex_init(&s_mtx_b) != OS_OK) {
		return false;
	}

	/* 1a/1b/1c: uncontended + recursive lock, OS_NO_WAIT EBUSY, wrong-owner EPERM. */
	if (k_mutex_lock(&s_mtx_a, OS_WAIT_FOREVER) != OS_OK) {
		ok = false;
	}
	if (k_mutex_lock(&s_mtx_a, OS_WAIT_FOREVER) != OS_OK) {
		ok = false;
	}
	if (k_mutex_unlock(&s_mtx_a) != OS_OK) {
		ok = false;
	}

	s_low_nowait_ok = false;
	s_low_cmd = LOW_CMD_NO_WAIT_AND_WRONG_UNLOCK;
	(void)k_sem_give(&s_low_go);
	(void)k_sem_take(&s_low_done, OS_WAIT_FOREVER);
	if (!s_low_nowait_ok) {
		ok = false;
	}

	if (k_mutex_unlock(&s_mtx_a) != OS_OK) {
		ok = false;
	}

	/* 1d: AB-BA lock-order deadlock detection (OS_EDEADLK). */
	if (k_mutex_lock(&s_mtx_a, OS_WAIT_FOREVER) != OS_OK) {
		ok = false;
	}
	s_low_deadlock_rc = OS_ERR;
	s_low_cmd = LOW_CMD_DEADLOCK_SETUP_B;
	(void)k_sem_give(&s_low_go);
	(void)k_sem_take(&s_low_done, OS_WAIT_FOREVER);

	/* Blocking on `s_mtx_b` lets `worker_low` request `s_mtx_a` -> OS_EDEADLK. */
	if (k_mutex_lock(&s_mtx_b, OS_WAIT_FOREVER) != OS_OK) {
		ok = false;
	}
	if (k_mutex_unlock(&s_mtx_b) != OS_OK) {
		ok = false;
	}
	if (k_mutex_unlock(&s_mtx_a) != OS_OK) {
		ok = false;
	}
	(void)k_sem_take(&s_low_done, OS_WAIT_FOREVER);
	if (s_low_deadlock_rc != OS_EDEADLK) {
		ok = false;
	}

	/* 1e: PI boost (low 4 -> 12), anti-preemption over mid (8), unlock de-boost (-> 4). */
	s_seq_idx = 0U;
	s_low_self_prio = -1;
	s_high_obs_low_p = -1;
	s_low_cmd = LOW_CMD_PI_HOLD_AND_UNLOCK;
	(void)k_sem_give(&s_low_go);
	(void)k_sem_take(&s_low_done, OS_WAIT_FOREVER);
	if (os_task_get_prio(s_low_id) != 4) {
		ok = false;
	}

	s_high_cmd = HIGH_CMD_PI_CONTEND;
	(void)k_sem_give(&s_low_go2);
	(void)k_sem_give(&s_high_go);
	(void)k_sem_take(&s_low_done, OS_WAIT_FOREVER);

	/* Both `coord` and `worker_low` must observe boosted priority 12 right now. */
	if (s_low_self_prio != 12 || os_task_get_prio(s_low_id) != 12) {
		ok = false;
	}

	(void)k_sem_take(&s_high_done, OS_WAIT_FOREVER);
	if (s_high_rc != OS_OK || s_high_obs_low_p != 4 || os_task_get_prio(s_low_id) != 4) {
		ok = false;
	}
	(void)k_sem_take(&s_mid_done, OS_WAIT_FOREVER);
	if (s_seq_idx != 3U || s_seq[0] != 'L' || s_seq[1] != 'H' || s_seq[2] != 'M') {
		ok = false;
	}

	/* 1f: Timed PI wait OS_ETIMEDOUT immediately restoring `worker_low` to prio 4. */
	s_low_self_prio = -1;
	s_high_obs_low_p = -1;
	s_low_cmd = LOW_CMD_TIMED_PI_HOLD;
	(void)k_sem_give(&s_low_go);
	(void)k_sem_take(&s_low_done, OS_WAIT_FOREVER);

	s_high_cmd = HIGH_CMD_PI_TIMED_CONTEND;
	(void)k_sem_give(&s_low_go2);
	(void)k_sem_give(&s_high_go);
	(void)k_sem_take(&s_low_done, OS_WAIT_FOREVER);
	if (s_low_self_prio != 12 || os_task_get_prio(s_low_id) != 12) {
		ok = false;
	}

	(void)k_sem_take(&s_high_done, OS_WAIT_FOREVER);
	if (s_high_rc != OS_ETIMEDOUT || s_high_obs_low_p != 4 || os_task_get_prio(s_low_id) != 4) {
		ok = false;
	}

	(void)k_sem_give(&s_low_go2);
	(void)k_sem_take(&s_low_done, OS_WAIT_FOREVER);

	return ok;
}

static bool run_test2_sem(void)
{
	bool ok = true;

	if (k_sem_init(&s_test_sem, 0U, 2U) != OS_OK) {
		return false;
	}

	/* Empty OS_NO_WAIT -> OS_EBUSY. */
	if (k_sem_take(&s_test_sem, OS_NO_WAIT) != OS_EBUSY) {
		ok = false;
	}

	/* Fill up to max_count == 2U, then verify saturation returns OS_EAGAIN. */
	if (k_sem_give(&s_test_sem) != OS_OK ||
	    k_sem_give(&s_test_sem) != OS_OK ||
	    k_sem_give(&s_test_sem) != OS_EAGAIN) {
		ok = false;
	}

	/* Drain back to 0 and verify timed take returns OS_ETIMEDOUT. */
	if (k_sem_take(&s_test_sem, OS_NO_WAIT) != OS_OK ||
	    k_sem_take(&s_test_sem, OS_NO_WAIT) != OS_OK ||
	    k_sem_take(&s_test_sem, OS_NO_WAIT) != OS_EBUSY) {
		ok = false;
	}
	if (k_sem_take(&s_test_sem, 20U) != OS_ETIMEDOUT) {
		ok = false;
	}

	/* Priority-ordered unblock: queue `worker_low` (4) first, `worker_high` (12) second. */
	s_seq_idx = 0U;
	s_low_cmd = LOW_CMD_SEM_TAKE_WAIT;
	(void)k_sem_give(&s_low_go);
	/* Timed dummy block lets `worker_low` run and enter `s_test_sem` wait queue. */
	(void)k_sem_take(&s_dummy_sem, 10U);

	s_high_cmd = HIGH_CMD_SEM_TAKE_WAIT;
	(void)k_sem_give(&s_high_go);
	(void)k_sem_take(&s_dummy_sem, 10U);

	if (k_sem_give(&s_test_sem) != OS_OK) {
		ok = false;
	}
	(void)k_sem_take(&s_any_done, OS_WAIT_FOREVER);

	if (k_sem_give(&s_test_sem) != OS_OK) {
		ok = false;
	}
	(void)k_sem_take(&s_any_done, OS_WAIT_FOREVER);

	if (s_seq_idx != 2U || s_seq[0] != 'H' || s_seq[1] != 'L' ||
	    s_high_rc != OS_OK || s_low_rc != OS_OK) {
		ok = false;
	}

	return ok;
}

static bool run_test3_msgq(void)
{
	bool ok = true;
	uint32_t tx = 0U;
	uint32_t rx = 0U;

	if (k_msgq_init(&s_msgq, s_q_buf, sizeof(uint32_t), 2U) != OS_OK) {
		return false;
	}
	if (k_msgq_count(&s_msgq) != 0U) {
		ok = false;
	}
	if (k_msgq_recv(&s_msgq, &rx, OS_NO_WAIT) != OS_EBUSY) {
		ok = false;
	}

	/* Fill queue and check OS_NO_WAIT full -> OS_EBUSY. */
	tx = 0x11111111U;
	if (k_msgq_send(&s_msgq, &tx, OS_NO_WAIT) != OS_OK || k_msgq_count(&s_msgq) != 1U) {
		ok = false;
	}
	tx = 0x22222222U;
	if (k_msgq_send(&s_msgq, &tx, OS_NO_WAIT) != OS_OK || k_msgq_count(&s_msgq) != 2U) {
		ok = false;
	}
	tx = 0x33333333U;
	if (k_msgq_send(&s_msgq, &tx, OS_NO_WAIT) != OS_EBUSY) {
		ok = false;
	}

	if (k_msgq_recv(&s_msgq, &rx, OS_NO_WAIT) != OS_OK || rx != 0x11111111U) {
		ok = false;
	}
	if (k_msgq_recv(&s_msgq, &rx, OS_NO_WAIT) != OS_OK || rx != 0x22222222U) {
		ok = false;
	}
	if (k_msgq_count(&s_msgq) != 0U) {
		ok = false;
	}

	/* Direct zero-steal handoff to blocked receiver (ring count stays 0U). */
	s_high_rx_val = 0U;
	s_high_cmd = HIGH_CMD_MSGQ_RECV_HANDOFF;
	(void)k_sem_give(&s_high_go);
	(void)k_sem_take(&s_dummy_sem, 10U);

	tx = 0xCAFEBABEU;
	if (k_msgq_send(&s_msgq, &tx, OS_NO_WAIT) != OS_OK) {
		ok = false;
	}
	if (k_msgq_count(&s_msgq) != 0U) {
		ok = false;
	}
	(void)k_sem_take(&s_high_done, OS_WAIT_FOREVER);
	if (s_high_rc != OS_OK || s_high_rx_val != 0xCAFEBABEU) {
		ok = false;
	}

	/* Purge sub-case 1: empty queue with blocked receiver -> OS_EAGAIN. */
	s_low_rc = OS_OK;
	s_low_cmd = LOW_CMD_MSGQ_RECV_PURGE;
	(void)k_sem_give(&s_low_go);
	(void)k_sem_take(&s_dummy_sem, 10U);
	if (k_msgq_purge(&s_msgq) != OS_OK) {
		ok = false;
	}
	(void)k_sem_take(&s_low_done, OS_WAIT_FOREVER);
	if (s_low_rc != OS_EAGAIN) {
		ok = false;
	}

	/* Purge sub-case 2: full queue with blocked sender -> OS_EAGAIN. */
	tx = 0xAAAAAAAAU;
	(void)k_msgq_send(&s_msgq, &tx, OS_NO_WAIT);
	tx = 0xBBBBBBBBU;
	(void)k_msgq_send(&s_msgq, &tx, OS_NO_WAIT);
	s_low_rc = OS_OK;
	s_low_cmd = LOW_CMD_MSGQ_SEND_PURGE;
	(void)k_sem_give(&s_low_go);
	(void)k_sem_take(&s_dummy_sem, 10U);
	if (k_msgq_purge(&s_msgq) != OS_OK || k_msgq_count(&s_msgq) != 0U) {
		ok = false;
	}
	(void)k_sem_take(&s_low_done, OS_WAIT_FOREVER);
	if (s_low_rc != OS_EAGAIN) {
		ok = false;
	}

	return ok;
}

static void coord_task(void)
{
	uint32_t passed = 0U;
	uint32_t failed = 0U;
	uint32_t skipped = 0U;

	os_puts("[STAGE4] Starting Priority, Sync, IPC & ISR Verification\n");

	if (run_test1_mutex()) {
		os_puts("[TEST 1] Mutex PI, deadlock & timeout [PASS]\n");
		passed++;
	} else {
		os_puts("[TEST 1] Mutex PI, deadlock & timeout [FAIL]\n");
		failed++;
	}

	if (run_test2_sem()) {
		os_puts("[TEST 2] Counting semaphore & priority wait queue [PASS]\n");
		passed++;
	} else {
		os_puts("[TEST 2] Counting semaphore & priority wait queue [FAIL]\n");
		failed++;
	}

	if (run_test3_msgq()) {
		os_puts("[TEST 3] Message queue zero-steal & purge [PASS]\n");
		passed++;
	} else {
		os_puts("[TEST 3] Message queue zero-steal & purge [FAIL]\n");
		failed++;
	}

	/* Test 4: Layer 2 irq_probe verification via public k_dev_find + ioctl. */
	{
		const k_device_t *probe_dev = k_dev_find("irq_probe");
		k_sem_t done_sem = K_SEM_INIT(0U, 1U);

#if defined(MOD_HAS_TIME) && MOD_HAS_TIME
		os_status_t probe_res = OS_ERR;
		bool t4_ok = (probe_dev != NULL &&
		              probe_dev->ops != NULL &&
		              probe_dev->ops->ioctl != NULL);

		if (t4_ok) {
			/* Keep `spinner` running so SysTick fires in real ISR context. */
			s_spin_active = true;
			(void)k_sem_give(&s_spin_start_sem);

			if (probe_dev->ops->ioctl(probe_dev->priv, 1U, (uintptr_t)&done_sem) != (int)OS_OK) {
				t4_ok = false;
			}
			if (t4_ok && k_sem_take(&done_sem, 1000U) != OS_OK) {
				t4_ok = false;
			}

			s_spin_active = false;
			(void)k_sem_take(&s_spin_stopped_sem, OS_WAIT_FOREVER);

			if (t4_ok &&
			    (probe_dev->ops->ioctl(probe_dev->priv, 2U, (uintptr_t)&probe_res) != (int)OS_OK ||
			     probe_res != OS_OK)) {
				t4_ok = false;
			}
		}

		if (t4_ok) {
			os_puts("[TEST 4] SysTick ISR guard & from_isr probe [PASS]\n");
			passed++;
		} else {
			os_puts("[TEST 4] SysTick ISR guard & from_isr probe [FAIL]\n");
			failed++;
		}
#else
		if (probe_dev != NULL && probe_dev->ops != NULL && probe_dev->ops->ioctl != NULL &&
		    probe_dev->ops->ioctl(probe_dev->priv, 1U, (uintptr_t)&done_sem) == (int)OS_ENOSYS) {
			os_puts("[TEST 4] SysTick ISR guard & from_isr probe [SKIP]\n");
			skipped++;
		} else {
			os_puts("[TEST 4] SysTick ISR guard & from_isr probe [FAIL]\n");
			failed++;
		}
#endif
	}

	/* Test 5: os_sleep_ms() / tickless idle tick advancement with spinner re-blocked. */
#if defined(MOD_HAS_TIME) && MOD_HAS_TIME
	{
		mod_tick_t t0 = os_get_ticks();
		os_sleep_ms(50U);
		mod_tick_t t1 = os_get_ticks();
		if ((mod_s_tick_t)(t1 - t0) > 0) {
			os_puts("[TEST 5] os_sleep_ms / tickless advance [PASS]\n");
			passed++;
		} else {
			os_puts("[TEST 5] os_sleep_ms / tickless advance [FAIL]\n");
			failed++;
		}
	}
#else
	os_puts("[TEST 5] os_sleep_ms / tickless advance [SKIP]\n");
	skipped++;
#endif

	os_puts("[STAGE4 SUMMARY] passed=");
	print_u32(passed);
	os_puts(" failed=");
	print_u32(failed);
	os_puts(" skipped=");
	print_u32(skipped);
	os_puts("\n");
}

int main(void)
{
	s_spin_id  = os_task_create_prio(spinner_task, 1U);
	s_low_id   = os_task_create_prio(worker_low_task, 4U);
	s_mid_id   = os_task_create_prio(worker_mid_task, 8U);
	s_high_id  = os_task_create_prio(worker_high_task, 12U);
	s_coord_id = os_task_create_prio(coord_task, 16U);

	if (s_spin_id < 1 || s_low_id < 1 || s_mid_id < 1 || s_high_id < 1 || s_coord_id < 1) {
		os_puts("[STAGE4] Failed to create 5 test tasks\n");
		return -1;
	}

	return 0;
}
