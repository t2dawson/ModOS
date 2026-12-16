/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Layer 4 User Application: Stage 4.5 Software Timers, Task Notifications & IPC Suite.
 *
 * Layer boundary: Includes ONLY standard headers (<stdbool.h>, <stddef.h>,
 * <stdint.h>), modos_autoconf.h, and Layer 2 public kernel contracts
 * (kernel/public/{device,io,ipc,notify,status,swtimer,sync,task,time}.h).
 * ZERO hal/, arch/, soc/, board/, or kernel/internal/ includes.
 *
 * Task topology (4 persistent user tasks; slots 2..5 inside default CONFIG_MAX_TASKS=8
 * alongside slot 0=idle and slot 1=swtimer_daemon):
 *   - coord       (prio 16): drives Tests 1..5 and prints summary.
 *   - worker_high (prio 12): high-priority worker for msgq peeker+receiver ordering.
 *   - worker_low  (prio  4): low-priority worker for notify wait and msgq handoff/peek.
 *   - spinner     (prio  1): blocked except during SysTick ISR probe windows.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "modos_autoconf.h"
#include "kernel/public/device.h"
#include "kernel/public/io.h"
#include "kernel/public/ipc.h"
#include "kernel/public/notify.h"
#include "kernel/public/status.h"
#include "kernel/public/swtimer.h"
#include "kernel/public/sync.h"
#include "kernel/public/task.h"
#include "kernel/public/time.h"

#define IRQ_PROBE_CMD_ARM        1U
#define IRQ_PROBE_CMD_GET_RESULT 2U
#define IRQ_PROBE_CMD_ARM_NOTIFY 3U
#define IRQ_PROBE_CMD_ARM_TIMER  5U

#define IRQ_PROBE_NOTIFY_MAGIC 0xA5A54501UL

typedef enum {
	LOW_CMD_NONE = 0,
	LOW_CMD_NOTIFY_WAIT_FOREVER,
	LOW_CMD_MSGQ_RECV_MBOX,
	LOW_CMD_MSGQ_PEEK_Q2,
	LOW_CMD_MSGQ_RECV_Q2
} low_cmd_t;

typedef enum {
	HIGH_CMD_NONE = 0,
	HIGH_CMD_MSGQ_PEEK_Q2
} high_cmd_t;

static int s_coord_id = -1;
static int s_spin_id  = -1;
static int s_low_id   = -1;
static int s_high_id  = -1;

/* Spinner handshake (prevents tickless idle during real SysTick ISR probes). */
static k_sem_t s_spin_start_sem   = K_SEM_INIT(0U, 1U);
static k_sem_t s_spin_stopped_sem = K_SEM_INIT(0U, 1U);
static volatile bool s_spin_active = false;

/* Worker coordination primitives. */
static k_sem_t s_low_go    = K_SEM_INIT(0U, 1U);
static k_sem_t s_low_done  = K_SEM_INIT(0U, 1U);
static k_sem_t s_high_go   = K_SEM_INIT(0U, 1U);
static k_sem_t s_high_done = K_SEM_INIT(0U, 1U);
static k_sem_t s_dummy_sem = K_SEM_INIT(0U, 1U);

static volatile low_cmd_t   s_low_cmd  = LOW_CMD_NONE;
static volatile high_cmd_t  s_high_cmd = HIGH_CMD_NONE;
static volatile os_status_t s_low_rc   = OS_ERR;
static volatile uint32_t    s_low_val  = 0U;
static volatile os_status_t s_high_rc  = OS_ERR;
static volatile uint32_t    s_high_val = 0U;

/* IPC test queues (capacity-1 mailbox and capacity-2 FIFO queue). */
static uint32_t s_mbox_buf[1];
static k_msgq_t s_mbox  = K_MSGQ_INIT(s_mbox_buf, sizeof(uint32_t), 1U);
static uint32_t s_q2_buf[2];
static k_msgq_t s_msgq2 = K_MSGQ_INIT(s_q2_buf, sizeof(uint32_t), 2U);

/* Software timer test objects and state. */
static k_timer_t s_tmr_one   = K_TIMER_INIT;
static k_timer_t s_tmr_per   = K_TIMER_INIT;
static k_timer_t s_tmr_rst   = K_TIMER_INIT;
static k_timer_t s_tmr_coal  = K_TIMER_INIT;
static k_timer_t s_tmr_host  = K_TIMER_INIT;
static k_timer_t s_tmr_isr   = K_TIMER_INIT;

static k_sem_t s_tmr_one_sem  = K_SEM_INIT(0U, 4U);
static k_sem_t s_tmr_per_sem  = K_SEM_INIT(0U, 4U);
static k_sem_t s_tmr_rst_sem  = K_SEM_INIT(0U, 4U);
static k_sem_t s_tmr_coal_sem = K_SEM_INIT(0U, 4U);
static k_sem_t s_tmr_host_sem = K_SEM_INIT(0U, 4U);
static k_sem_t s_tmr_isr_sem  = K_SEM_INIT(0U, 4U);

static volatile uint32_t s_one_count      = 0U;
static volatile uint32_t s_per_count      = 0U;
static volatile bool     s_per_stop_self  = false;
static volatile uint32_t s_rst_count      = 0U;
static volatile uint32_t s_coal_count     = 0U;
static volatile bool     s_coal_burst_ok  = false;
static volatile uint32_t s_isr_tmr_count  = 0U;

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

static void spinner_start(void)
{
	s_spin_active = true;
	(void)k_sem_give(&s_spin_start_sem);
}

static void spinner_stop(void)
{
	s_spin_active = false;
	(void)k_sem_take(&s_spin_stopped_sem, OS_WAIT_FOREVER);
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
		case LOW_CMD_NOTIFY_WAIT_FOREVER: {
			uint32_t rx = 0U;
			s_low_rc = os_task_notify_wait(0U, 0xFFFFFFFFUL, &rx, OS_WAIT_FOREVER);
			s_low_val = rx;
			(void)k_sem_give(&s_low_done);
			break;
		}
		case LOW_CMD_MSGQ_RECV_MBOX: {
			uint32_t rx = 0U;
			s_low_rc = k_msgq_recv(&s_mbox, &rx, OS_WAIT_FOREVER);
			s_low_val = rx;
			(void)k_sem_give(&s_low_done);
			break;
		}
		case LOW_CMD_MSGQ_PEEK_Q2: {
			uint32_t rx = 0U;
			s_low_rc = k_msgq_peek(&s_msgq2, &rx, OS_WAIT_FOREVER);
			s_low_val = rx;
			(void)k_sem_give(&s_low_done);
			break;
		}
		case LOW_CMD_MSGQ_RECV_Q2: {
			uint32_t rx = 0U;
			s_low_rc = k_msgq_recv(&s_msgq2, &rx, OS_WAIT_FOREVER);
			s_low_val = rx;
			(void)k_sem_give(&s_low_done);
			break;
		}
		default:
			break;
		}
	}
}

static void worker_high_task(void)
{
	for (;;) {
		(void)k_sem_take(&s_high_go, OS_WAIT_FOREVER);

		switch (s_high_cmd) {
		case HIGH_CMD_MSGQ_PEEK_Q2: {
			uint32_t rx = 0U;
			s_high_rc = k_msgq_peek(&s_msgq2, &rx, OS_WAIT_FOREVER);
			s_high_val = rx;
			(void)k_sem_give(&s_high_done);
			break;
		}
		default:
			break;
		}
	}
}

static void oneshot_cb(void *arg)
{
	(void)arg;
	s_one_count++;
	(void)k_sem_give(&s_tmr_one_sem);
}

static void periodic_cb(void *arg)
{
	k_timer_t *t = (k_timer_t *)arg;
	s_per_count++;
	if (s_per_stop_self && s_per_count == 3U) {
		(void)k_timer_stop(t);
		(void)k_sem_give(&s_tmr_per_sem);
	}
}

static void reset_cb(void *arg)
{
	(void)arg;
	s_rst_count++;
	(void)k_sem_give(&s_tmr_rst_sem);
}

static void coal_cb(void *arg)
{
	(void)arg;
	s_coal_count++;
	(void)k_sem_give(&s_tmr_coal_sem);
}

/*
 * Executes inside `swtimer_daemon` task context before the daemon drains its
 * command ring, exercising `in_queue == 1U` coalescing across >16 rapid calls.
 */
static void coal_host_cb(void *arg)
{
	(void)arg;
	bool burst_ok = true;

	for (uint32_t i = 0U; i < 32U; ++i) {
		if (k_timer_start_ms(&s_tmr_coal, 40U) != OS_OK ||
		    k_timer_reset(&s_tmr_coal) != OS_OK ||
		    k_timer_stop(&s_tmr_coal) != OS_OK) {
			burst_ok = false;
		}
	}
	if (k_timer_start_ms(&s_tmr_coal, 20U) != OS_OK) {
		burst_ok = false;
	}

	s_coal_burst_ok = burst_ok;
	(void)k_sem_give(&s_tmr_host_sem);
}

static void isr_tmr_cb(void *arg)
{
	(void)arg;
	s_isr_tmr_count++;
	(void)k_sem_give(&s_tmr_isr_sem);
}

static bool run_test1_uptime(void)
{
	uint64_t ns0 = os_uptime_ns();
	uint64_t ms0 = os_uptime_ms();
	os_sleep_ms(50U);
	uint64_t ns1 = os_uptime_ns();
	uint64_t ms1 = os_uptime_ms();

	if (ns1 <= ns0 || (ns1 - ns0) < 40000000ULL) {
		return false;
	}
	if (ms1 <= ms0 || (ms1 - ms0) < 40ULL) {
		return false;
	}
	return true;
}

static bool run_test2_swtimer_daemon(void)
{
	bool ok = true;
	static k_timer_t uninit_tmr = K_TIMER_INIT;
	static k_timer_t null_cb_tmr = K_TIMER_INIT;

	/* 2a: Invalid arguments and uninitialized state checks. */
	if (k_timer_init(NULL, oneshot_cb, NULL, K_TIMER_ONE_SHOT) != OS_EINVAL ||
	    k_timer_init(&s_tmr_one, oneshot_cb, NULL, (k_timer_mode_t)99) != OS_EINVAL) {
		ok = false;
	}
	if (k_timer_start_ns(NULL, 1000000ULL) != OS_EINVAL ||
	    k_timer_stop(NULL) != OS_EINVAL ||
	    k_timer_reset(NULL) != OS_EINVAL ||
	    k_timer_is_active(NULL) ||
	    k_timer_remaining_ns(NULL) != 0ULL) {
		ok = false;
	}
	if (k_timer_start_ms(&uninit_tmr, 10U) != OS_EINVAL ||
	    k_timer_stop(&uninit_tmr) != OS_EINVAL ||
	    k_timer_reset(&uninit_tmr) != OS_EINVAL ||
	    k_timer_is_active(&uninit_tmr) ||
	    k_timer_remaining_ns(&uninit_tmr) != 0ULL) {
		ok = false;
	}

	if (k_timer_init(&s_tmr_one, oneshot_cb, NULL, K_TIMER_ONE_SHOT) != OS_OK) {
		return false;
	}
	if (k_timer_start_ns(&s_tmr_one, 0ULL) != OS_EINVAL ||
	    k_timer_start_ms(&s_tmr_one, 0U) != OS_EINVAL ||
	    k_timer_reset(&s_tmr_one) != OS_EINVAL) {
		ok = false;
	}

	/* 2b: cb == NULL query/timestamp timer + remaining_ns monotonicity. */
	if (k_timer_init(&null_cb_tmr, NULL, NULL, K_TIMER_ONE_SHOT) != OS_OK ||
	    k_timer_start_ms(&null_cb_tmr, 60U) != OS_OK ||
	    !k_timer_is_active(&null_cb_tmr)) {
		ok = false;
	} else {
		uint64_t rem1 = k_timer_remaining_ns(&null_cb_tmr);
		uint64_t rem1_ms = k_timer_remaining_ms(&null_cb_tmr);
		os_sleep_ms(30U);
		uint64_t rem2 = k_timer_remaining_ns(&null_cb_tmr);
		if (rem1 == 0ULL || rem1_ms == 0ULL || rem2 >= rem1) {
			ok = false;
		}
		os_sleep_ms(50U);
		if (k_timer_is_active(&null_cb_tmr) || k_timer_remaining_ns(&null_cb_tmr) != 0ULL) {
			ok = false;
		}
	}

	/* 2c: One-shot firing + OS_EBUSY re-init guard. */
	s_one_count = 0U;
	if (k_timer_start_ms(&s_tmr_one, 20U) != OS_OK) {
		ok = false;
	}
	if (k_timer_init(&s_tmr_one, oneshot_cb, NULL, K_TIMER_ONE_SHOT) != OS_EBUSY) {
		ok = false;
	}
	if (k_sem_take(&s_tmr_one_sem, 500U) != OS_OK || s_one_count != 1U ||
	    k_timer_is_active(&s_tmr_one)) {
		ok = false;
	}
	os_sleep_ms(30U);
	if (s_one_count != 1U) {
		ok = false;
	}

	/* 2d: Periodic firing + k_timer_stop inside cb and outside cb. */
	s_per_count = 0U;
	s_per_stop_self = true;
	if (k_timer_init(&s_tmr_per, periodic_cb, &s_tmr_per, K_TIMER_PERIODIC) != OS_OK ||
	    k_timer_start_ms(&s_tmr_per, 20U) != OS_OK ||
	    k_sem_take(&s_tmr_per_sem, 1000U) != OS_OK) {
		ok = false;
	}
	os_sleep_ms(40U);
	if (s_per_count != 3U || k_timer_is_active(&s_tmr_per)) {
		ok = false;
	}

	s_per_count = 0U;
	s_per_stop_self = false;
	if (k_timer_start_ms(&s_tmr_per, 20U) != OS_OK) {
		ok = false;
	}
	os_sleep_ms(55U);
	if (k_timer_stop(&s_tmr_per) != OS_OK || k_timer_is_active(&s_tmr_per)) {
		ok = false;
	}
	uint32_t snap_per = s_per_count;
	os_sleep_ms(40U);
	if (snap_per < 2U || s_per_count != snap_per) {
		ok = false;
	}

	/* 2e: k_timer_reset pushes back deadline beyond original 40ms period. */
	s_rst_count = 0U;
	if (k_timer_init(&s_tmr_rst, reset_cb, NULL, K_TIMER_ONE_SHOT) != OS_OK ||
	    k_timer_start_ms(&s_tmr_rst, 40U) != OS_OK) {
		ok = false;
	}
	os_sleep_ms(20U);
	if (s_rst_count != 0U || !k_timer_is_active(&s_tmr_rst) ||
	    k_timer_reset(&s_tmr_rst) != OS_OK) {
		ok = false;
	}
	os_sleep_ms(25U);
	if (s_rst_count != 0U || !k_timer_is_active(&s_tmr_rst)) {
		ok = false;
	}
	if (k_sem_take(&s_tmr_rst_sem, 500U) != OS_OK || s_rst_count != 1U ||
	    k_timer_is_active(&s_tmr_rst)) {
		ok = false;
	}

	/* 2f: Rapid ring coalescing (> CONFIG_SWTIMER_QUEUE_LEN calls on same timer). */
	s_coal_count = 0U;
	s_coal_burst_ok = false;
	if (k_timer_init(&s_tmr_coal, coal_cb, NULL, K_TIMER_ONE_SHOT) != OS_OK ||
	    k_timer_init(&s_tmr_host, coal_host_cb, NULL, K_TIMER_ONE_SHOT) != OS_OK) {
		ok = false;
	} else {
		for (uint32_t i = 0U; i < 32U; ++i) {
			if (k_timer_start_ms(&s_tmr_coal, 60U) != OS_OK ||
			    k_timer_reset(&s_tmr_coal) != OS_OK ||
			    k_timer_stop(&s_tmr_coal) != OS_OK) {
				ok = false;
			}
		}
		if (k_timer_start_ms(&s_tmr_host, 10U) != OS_OK ||
		    k_sem_take(&s_tmr_host_sem, 500U) != OS_OK ||
		    !s_coal_burst_ok ||
		    k_sem_take(&s_tmr_coal_sem, 500U) != OS_OK ||
		    s_coal_count != 1U) {
			ok = false;
		}
	}

	/* 2g: Start and reset a daemon timer from real SysTick ISR via "irq_probe". */
	{
		const k_device_t *probe_dev = k_dev_find("irq_probe");
		s_isr_tmr_count = 0U;
		if (probe_dev == NULL || probe_dev->ops == NULL || probe_dev->ops->ioctl == NULL ||
		    k_timer_init(&s_tmr_isr, isr_tmr_cb, NULL, K_TIMER_ONE_SHOT) != OS_OK) {
			ok = false;
		} else {
			os_status_t tmr_res = OS_ERR;
			spinner_start();
			if (probe_dev->ops->ioctl(probe_dev->priv,
			                          IRQ_PROBE_CMD_ARM_TIMER,
			                          (uintptr_t)&s_tmr_isr) != (int)OS_OK) {
				ok = false;
			}
			if (k_sem_take(&s_tmr_isr_sem, 1000U) != OS_OK) {
				ok = false;
			}
			spinner_stop();
			if (probe_dev->ops->ioctl(probe_dev->priv,
			                          IRQ_PROBE_CMD_GET_RESULT,
			                          (uintptr_t)&tmr_res) != (int)OS_OK ||
			    tmr_res != OS_OK || s_isr_tmr_count != 1U) {
				ok = false;
			}
		}
	}

	return ok;
}

static bool run_test3_notify(void)
{
	bool ok = true;
	uint32_t val = 0U;

	/* Reset caller slot 0 value and pending state cleanly before sub-tests. */
	(void)os_task_notify(OS_TASK_SELF, 0U, OS_NOTIFY_SET_OVERWRITE);
	(void)os_task_notify_wait(0U, 0xFFFFFFFFUL, &val, OS_NO_WAIT);

	/* 3a: Invalid slot 0, out-of-range task_id, index, and action checks. */
	if (os_task_notify_indexed(0, 0U, 1U, OS_NOTIFY_SET_BITS) != OS_EINVAL ||
	    os_task_notify_indexed(99, 0U, 1U, OS_NOTIFY_SET_BITS) != OS_EINVAL ||
	    os_task_notify_indexed(-2, 0U, 1U, OS_NOTIFY_SET_BITS) != OS_EINVAL ||
	    os_task_notify_indexed(OS_TASK_SELF, 32U, 1U, OS_NOTIFY_SET_BITS) != OS_EINVAL ||
	    os_task_notify_indexed(OS_TASK_SELF, 0U, 1U, (os_notify_action_t)99) != OS_EINVAL ||
	    os_task_notify_state_clear_indexed(0, 0U) != OS_EINVAL ||
	    os_task_notify_state_clear_indexed(99, 0U) != OS_EINVAL ||
	    os_task_notify_wait_indexed(32U, 0U, 0U, &val, OS_NO_WAIT) != OS_EINVAL ||
	    os_task_notify_take_indexed(32U, true, OS_NO_WAIT) != 0U) {
		ok = false;
	}

	/* 3b: All 5 os_notify_action_t modes + SET_IF_EMPTY OS_EBUSY. */
	if (os_task_notify(OS_TASK_SELF, 0x12340000UL, OS_NOTIFY_SET_OVERWRITE) != OS_OK ||
	    os_task_notify_wait(0U, 0U, &val, OS_NO_WAIT) != OS_OK ||
	    val != 0x12340000UL) {
		ok = false;
	}
	if (os_task_notify(OS_TASK_SELF, 0x00000055UL, OS_NOTIFY_SET_BITS) != OS_OK ||
	    os_task_notify(OS_TASK_SELF, 0x000000AAUL, OS_NOTIFY_SET_BITS) != OS_OK ||
	    os_task_notify_wait(0U, 0U, &val, OS_NO_WAIT) != OS_OK ||
	    val != 0x123400FFUL) {
		ok = false;
	}
	if (os_task_notify(OS_TASK_SELF, 0xDEADBEEFUL, OS_NOTIFY_NO_ACTION) != OS_OK ||
	    os_task_notify_wait(0U, 0U, &val, OS_NO_WAIT) != OS_OK ||
	    val != 0x123400FFUL) {
		ok = false;
	}
	if (os_task_notify(OS_TASK_SELF, 0U, OS_NOTIFY_INCREMENT) != OS_OK ||
	    os_task_notify_wait(0U, 0xFFFFFFFFUL, &val, OS_NO_WAIT) != OS_OK ||
	    val != 0x12340100UL) {
		ok = false;
	}
	if (os_task_notify(OS_TASK_SELF, 0xCAFE0001UL, OS_NOTIFY_SET_IF_EMPTY) != OS_OK ||
	    os_task_notify(OS_TASK_SELF, 0xCAFE0002UL, OS_NOTIFY_SET_IF_EMPTY) != OS_EBUSY ||
	    os_task_notify_wait(0U, 0xFFFFFFFFUL, &val, OS_NO_WAIT) != OS_OK ||
	    val != 0xCAFE0001UL) {
		ok = false;
	}

	/* 3c: wait entry/exit bitmasks + OS_NO_WAIT (OS_EBUSY) + timed OS_ETIMEDOUT. */
	if (os_task_notify_wait(0U, 0U, &val, OS_NO_WAIT) != OS_EBUSY ||
	    os_task_notify_wait(0U, 0U, &val, 20U) != OS_ETIMEDOUT) {
		ok = false;
	}
	if (os_task_notify(OS_TASK_SELF, 0x0000000FUL, OS_NOTIFY_SET_OVERWRITE) != OS_OK ||
	    os_task_notify_wait(0U, 0x00000003UL, &val, OS_NO_WAIT) != OS_OK ||
	    val != 0x0000000FUL) {
		ok = false;
	}
	/* clear_on_entry clears 0x04 from stale 0x0C -> 0x08 when not pending. */
	if (os_task_notify_wait(0x00000004UL, 0U, &val, OS_NO_WAIT) != OS_EBUSY ||
	    os_task_notify(OS_TASK_SELF, 0x00000001UL, OS_NOTIFY_SET_BITS) != OS_OK ||
	    os_task_notify_wait(0U, 0xFFFFFFFFUL, &val, OS_NO_WAIT) != OS_OK ||
	    val != 0x00000009UL) {
		ok = false;
	}

	/* 3d: take binary (true) vs counting (false: 3->2->1->0) + empty timeouts. */
	if (os_task_notify_take(true, OS_NO_WAIT) != 0U ||
	    os_task_notify_take(false, 20U) != 0U) {
		ok = false;
	}
	for (uint32_t i = 0U; i < 3U; ++i) {
		if (os_task_notify(OS_TASK_SELF, 0U, OS_NOTIFY_INCREMENT) != OS_OK) {
			ok = false;
		}
	}
	if (os_task_notify_take(false, OS_NO_WAIT) != 3U ||
	    os_task_notify_take(false, OS_NO_WAIT) != 2U ||
	    os_task_notify_take(false, OS_NO_WAIT) != 1U ||
	    os_task_notify_take(false, OS_NO_WAIT) != 0U) {
		ok = false;
	}
	for (uint32_t i = 0U; i < 3U; ++i) {
		if (os_task_notify(OS_TASK_SELF, 0U, OS_NOTIFY_INCREMENT) != OS_OK) {
			ok = false;
		}
	}
	if (os_task_notify_take(true, OS_NO_WAIT) != 3U ||
	    os_task_notify_take(true, OS_NO_WAIT) != 0U) {
		ok = false;
	}

	/* 3e: state_clear preserves stored value while clearing pending state. */
	if (os_task_notify(OS_TASK_SELF, 0xBEEFCAFEUL, OS_NOTIFY_SET_OVERWRITE) != OS_OK ||
	    os_task_notify_state_clear(OS_TASK_SELF) != OS_OK ||
	    os_task_notify_wait(0U, 0U, &val, OS_NO_WAIT) != OS_EBUSY ||
	    os_task_notify(OS_TASK_SELF, 0U, OS_NOTIFY_NO_ACTION) != OS_OK ||
	    os_task_notify_wait(0U, 0xFFFFFFFFUL, &val, OS_NO_WAIT) != OS_OK ||
	    val != 0xBEEFCAFEUL) {
		ok = false;
	}

	/* 3f: Task-to-task blocking notify + OS_EBUSY on state_clear while waiting. */
	s_low_rc = OS_ERR;
	s_low_val = 0U;
	s_low_cmd = LOW_CMD_NOTIFY_WAIT_FOREVER;
	(void)k_sem_give(&s_low_go);
	(void)k_sem_take(&s_dummy_sem, 10U);
	if (os_task_notify_state_clear(s_low_id) != OS_EBUSY ||
	    os_task_notify(s_low_id, 0x11223344UL, OS_NOTIFY_SET_OVERWRITE) != OS_OK) {
		ok = false;
	}
	(void)k_sem_take(&s_low_done, OS_WAIT_FOREVER);
	if (s_low_rc != OS_OK || s_low_val != 0x11223344UL) {
		ok = false;
	}

	/* 3g: Multi-slot *_indexed independence when CONFIG_TASK_NOTIFY_COUNT >= 2. */
#if defined(CONFIG_TASK_NOTIFY_COUNT) && (CONFIG_TASK_NOTIFY_COUNT >= 2)
	{
		uint32_t v0 = 0U;
		uint32_t v1 = 0U;
		(void)os_task_notify_indexed(OS_TASK_SELF, 1U, 0U, OS_NOTIFY_SET_OVERWRITE);
		(void)os_task_notify_wait_indexed(1U, 0U, 0xFFFFFFFFUL, &v1, OS_NO_WAIT);

		if (os_task_notify_indexed(OS_TASK_SELF, 0U, 0xAA110001UL, OS_NOTIFY_SET_OVERWRITE) != OS_OK ||
		    os_task_notify_indexed(OS_TASK_SELF, 1U, 0xBB220002UL, OS_NOTIFY_SET_OVERWRITE) != OS_OK ||
		    os_task_notify_wait_indexed(1U, 0U, 0xFFFFFFFFUL, &v1, OS_NO_WAIT) != OS_OK ||
		    os_task_notify_wait_indexed(0U, 0U, 0xFFFFFFFFUL, &v0, OS_NO_WAIT) != OS_OK ||
		    v0 != 0xAA110001UL || v1 != 0xBB220002UL) {
			ok = false;
		}
		if (os_task_notify_indexed(OS_TASK_SELF, 1U, 0U, OS_NOTIFY_INCREMENT) != OS_OK ||
		    os_task_notify_indexed(OS_TASK_SELF, 1U, 0U, OS_NOTIFY_INCREMENT) != OS_OK ||
		    os_task_notify_take_indexed(1U, true, OS_NO_WAIT) != 2U ||
		    os_task_notify_wait_indexed(0U, 0U, 0U, &v0, OS_NO_WAIT) != OS_EBUSY) {
			ok = false;
		}
		if (os_task_notify_indexed(OS_TASK_SELF,
		                           (uint32_t)CONFIG_TASK_NOTIFY_COUNT,
		                           1U, OS_NOTIFY_SET_BITS) != OS_EINVAL) {
			ok = false;
		}
	}
#endif

	/* 3h: Real SysTick ISR notification wakeup via "irq_probe". */
	{
		const k_device_t *probe_dev = k_dev_find("irq_probe");
		uint32_t isr_rx = 0U;
		if (probe_dev == NULL || probe_dev->ops == NULL || probe_dev->ops->ioctl == NULL) {
			ok = false;
		} else {
			spinner_start();
			os_sleep_ms(1U);
			if (probe_dev->ops->ioctl(probe_dev->priv,
			                          IRQ_PROBE_CMD_ARM_NOTIFY,
			                          (uintptr_t)s_coord_id) != (int)OS_OK) {
				ok = false;
			}
			if (os_task_notify_wait(0U, 0xFFFFFFFFUL, &isr_rx, 1000U) != OS_OK ||
			    isr_rx != IRQ_PROBE_NOTIFY_MAGIC) {
				ok = false;
			}
			spinner_stop();
		}
	}

	return ok;
}

static bool run_test4_ipc_overwrite_peek(void)
{
	bool ok = true;
	uint32_t tx = 0U;
	uint32_t rx = 0U;

	if (k_msgq_init(&s_mbox, s_mbox_buf, sizeof(uint32_t), 1U) != OS_OK ||
	    k_msgq_init(&s_msgq2, s_q2_buf, sizeof(uint32_t), 2U) != OS_OK) {
		return false;
	}

	/* 4a: k_msgq_overwrite capacity != 1 guard, slot-0 overwrite, and direct handoff. */
	tx = 0x11112222UL;
	if (k_msgq_overwrite(&s_msgq2, &tx) != OS_EINVAL ||
	    k_msgq_overwrite(NULL, &tx) != OS_EINVAL ||
	    k_msgq_overwrite(&s_mbox, NULL) != OS_EINVAL) {
		ok = false;
	}
	if (k_msgq_overwrite(&s_mbox, &tx) != OS_OK || k_msgq_count(&s_mbox) != 1U) {
		ok = false;
	}
	tx = 0x33334444UL;
	if (k_msgq_overwrite(&s_mbox, &tx) != OS_OK || k_msgq_count(&s_mbox) != 1U) {
		ok = false;
	}
	if (k_msgq_recv(&s_mbox, &rx, OS_NO_WAIT) != OS_OK || rx != 0x33334444UL ||
	    k_msgq_count(&s_mbox) != 0U) {
		ok = false;
	}

	s_low_rc = OS_ERR;
	s_low_val = 0U;
	s_low_cmd = LOW_CMD_MSGQ_RECV_MBOX;
	(void)k_sem_give(&s_low_go);
	(void)k_sem_take(&s_dummy_sem, 10U);

	tx = 0x55556666UL;
	if (k_msgq_overwrite(&s_mbox, &tx) != OS_OK || k_msgq_count(&s_mbox) != 0U) {
		ok = false;
	}
	(void)k_sem_take(&s_low_done, OS_WAIT_FOREVER);
	if (s_low_rc != OS_OK || s_low_val != 0x55556666UL) {
		ok = false;
	}

	/* 4b: k_msgq_peek / _from_isr empty & non-destructive count checks. */
	if (k_msgq_peek(&s_msgq2, &rx, OS_NO_WAIT) != OS_EBUSY ||
	    k_msgq_peek_from_isr(&s_msgq2, &rx) != OS_EBUSY ||
	    k_msgq_peek(&s_msgq2, &rx, 20U) != OS_ETIMEDOUT) {
		ok = false;
	}

	tx = 0x10101010UL;
	(void)k_msgq_send(&s_msgq2, &tx, OS_NO_WAIT);
	tx = 0x20202020UL;
	(void)k_msgq_send(&s_msgq2, &tx, OS_NO_WAIT);
	if (k_msgq_count(&s_msgq2) != 2U) {
		ok = false;
	}
	if (k_msgq_peek(&s_msgq2, &rx, OS_NO_WAIT) != OS_OK || rx != 0x10101010UL ||
	    k_msgq_count(&s_msgq2) != 2U) {
		ok = false;
	}
	if (k_msgq_peek_from_isr(&s_msgq2, &rx) != OS_OK || rx != 0x10101010UL ||
	    k_msgq_count(&s_msgq2) != 2U) {
		ok = false;
	}
	if (k_msgq_recv(&s_msgq2, &rx, OS_NO_WAIT) != OS_OK || rx != 0x10101010UL ||
	    k_msgq_recv(&s_msgq2, &rx, OS_NO_WAIT) != OS_OK || rx != 0x20202020UL ||
	    k_msgq_count(&s_msgq2) != 0U) {
		ok = false;
	}

	/* 4c: Peeker-only wakeup retains message in queue for subsequent receiver. */
	s_low_rc = OS_ERR;
	s_low_val = 0U;
	s_low_cmd = LOW_CMD_MSGQ_PEEK_Q2;
	(void)k_sem_give(&s_low_go);
	(void)k_sem_take(&s_dummy_sem, 10U);

	tx = 0x33445566UL;
	if (k_msgq_send(&s_msgq2, &tx, OS_NO_WAIT) != OS_OK || k_msgq_count(&s_msgq2) != 1U) {
		ok = false;
	}
	(void)k_sem_take(&s_low_done, OS_WAIT_FOREVER);
	if (s_low_rc != OS_OK || s_low_val != 0x33445566UL ||
	    k_msgq_recv(&s_msgq2, &rx, OS_NO_WAIT) != OS_OK || rx != 0x33445566UL ||
	    k_msgq_count(&s_msgq2) != 0U) {
		ok = false;
	}

	/* 4d: Leading peeker (worker_high prio 12) + destructive receiver (worker_low prio 4). */
	s_high_rc = OS_ERR;
	s_high_val = 0U;
	s_high_cmd = HIGH_CMD_MSGQ_PEEK_Q2;
	(void)k_sem_give(&s_high_go);
	(void)k_sem_take(&s_dummy_sem, 10U);

	s_low_rc = OS_ERR;
	s_low_val = 0U;
	s_low_cmd = LOW_CMD_MSGQ_RECV_Q2;
	(void)k_sem_give(&s_low_go);
	(void)k_sem_take(&s_dummy_sem, 10U);

	tx = 0x778899AAUL;
	if (k_msgq_send(&s_msgq2, &tx, OS_NO_WAIT) != OS_OK || k_msgq_count(&s_msgq2) != 0U) {
		ok = false;
	}
	(void)k_sem_take(&s_high_done, OS_WAIT_FOREVER);
	(void)k_sem_take(&s_low_done, OS_WAIT_FOREVER);
	if (s_high_rc != OS_OK || s_high_val != 0x778899AAUL ||
	    s_low_rc != OS_OK || s_low_val != 0x778899AAUL) {
		ok = false;
	}

	return ok;
}

static bool run_test5_isr_guards(void)
{
	const k_device_t *probe_dev = k_dev_find("irq_probe");
	k_sem_t done_sem = K_SEM_INIT(0U, 1U);
	os_status_t probe_res = OS_ERR;
	bool ok = (probe_dev != NULL && probe_dev->ops != NULL && probe_dev->ops->ioctl != NULL);

	if (!ok) {
		return false;
	}

	spinner_start();
	if (probe_dev->ops->ioctl(probe_dev->priv, IRQ_PROBE_CMD_ARM, (uintptr_t)&done_sem) != (int)OS_OK) {
		ok = false;
	}
	if (ok && k_sem_take(&done_sem, 1000U) != OS_OK) {
		ok = false;
	}
	spinner_stop();

	if (ok &&
	    (probe_dev->ops->ioctl(probe_dev->priv, IRQ_PROBE_CMD_GET_RESULT,
	                           (uintptr_t)&probe_res) != (int)OS_OK ||
	     probe_res != OS_OK)) {
		ok = false;
	}

	/* Consume notification posted by os_task_notify_from_isr_indexed during probe. */
	{
		uint32_t rx = 0U;
		if (os_task_notify_wait(0U, 0xFFFFFFFFUL, &rx, OS_NO_WAIT) != OS_OK ||
		    rx != 0xCAFE0045UL) {
			ok = false;
		}
	}

	return ok;
}

static void coord_task(void)
{
	uint32_t passed = 0U;
	uint32_t failed = 0U;
	uint32_t skipped = 0U;

	os_puts("[STAGE4_5] Starting Software Timers, Notify & IPC Verification\n");

	if (run_test1_uptime()) {
		os_puts("[TEST 1] os_uptime_ns / os_uptime_ms monotonic [PASS]\n");
		passed++;
	} else {
		os_puts("[TEST 1] os_uptime_ns / os_uptime_ms monotonic [FAIL]\n");
		failed++;
	}

	if (run_test2_swtimer_daemon()) {
		os_puts("[TEST 2] swtimer_daemon lifecycle, coalescing & ISR [PASS]\n");
		passed++;
	} else {
		os_puts("[TEST 2] swtimer_daemon lifecycle, coalescing & ISR [FAIL]\n");
		failed++;
	}

	if (run_test3_notify()) {
		os_puts("[TEST 3] Task notify actions, bitmasks, take & ISR [PASS]\n");
		passed++;
	} else {
		os_puts("[TEST 3] Task notify actions, bitmasks, take & ISR [FAIL]\n");
		failed++;
	}

	if (run_test4_ipc_overwrite_peek()) {
		os_puts("[TEST 4] IPC msgq overwrite & non-destructive peek [PASS]\n");
		passed++;
	} else {
		os_puts("[TEST 4] IPC msgq overwrite & non-destructive peek [FAIL]\n");
		failed++;
	}

	if (run_test5_isr_guards()) {
		os_puts("[TEST 5] SysTick ISR guard & from_isr probe [PASS]\n");
		passed++;
	} else {
		os_puts("[TEST 5] SysTick ISR guard & from_isr probe [FAIL]\n");
		failed++;
	}

	os_puts("[STAGE4_5 SUMMARY] passed=");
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
	s_high_id  = os_task_create_prio(worker_high_task, 12U);
	s_coord_id = os_task_create_prio(coord_task, 16U);

	if (s_spin_id < 1 || s_low_id < 1 || s_high_id < 1 || s_coord_id < 1) {
		os_puts("[STAGE4_5] Failed to create 4 test tasks\n");
		return -1;
	}

	return 0;
}
