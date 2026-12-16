/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Layer 4 User Application: Direct-ISR Software Timer Demo (Baremetal & RTOS).
 *
 * Layer boundary: Includes ONLY standard headers (<stdbool.h>, <stddef.h>,
 * <stdint.h>), modos_autoconf.h, and Layer 2 public kernel contracts
 * (kernel/public/{device,io,notify,status,swtimer,task,time}.h). ZERO hal/,
 * arch/, soc/, board/, or kernel/internal/ includes.
 *
 * Behavior by execution tier:
 *   - !MOD_HAS_SCHED (baremetal): runs all 3 tests directly from main() via
 *     `os_sleep_ms()` + wake-probe + `irq_probe` (`k_time_advance(5)` and
 *     SysTick ISR probes).
 *   - MOD_HAS_SCHED (rtos_rr): creates `worker` and `demo` tasks; also tests
 *     `os_task_get_prio()` validation (`0`, invalid, `OS_TASK_SELF`) and
 *     `os_task_notify*` integration with `swtimer_isr`.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "modos_autoconf.h"
#include "kernel/public/device.h"
#include "kernel/public/io.h"
#include "kernel/public/notify.h"
#include "kernel/public/status.h"
#include "kernel/public/swtimer.h"
#include "kernel/public/task.h"
#include "kernel/public/time.h"

#define IRQ_PROBE_CMD_ARM           1U
#define IRQ_PROBE_CMD_GET_RESULT    2U
#define IRQ_PROBE_CMD_ADVANCE_TICKS 4U

/* Test 1 timers & counters. */
static k_timer_t s_tmr_one = K_TIMER_INIT;
static k_timer_t s_tmr_per = K_TIMER_INIT;
static k_timer_t s_tmr_a   = K_TIMER_INIT;
static k_timer_t s_tmr_b   = K_TIMER_INIT;
static k_timer_t s_tmr_c   = K_TIMER_INIT;

static volatile uint32_t s_one_count    = 0U;
static volatile uint32_t s_per_count    = 0U;
static volatile uint32_t s_a_count      = 0U;
static volatile uint32_t s_b_count      = 0U;
static volatile uint32_t s_c_count      = 0U;
static volatile bool     s_reentrant_ok = false;

/* Test 2 wake-probe & multi-tick catch-up timers. */
static k_timer_t         s_wake_tmr      = K_TIMER_INIT;
static k_timer_t         s_catchup_tmr   = K_TIMER_INIT;
static volatile uint32_t s_wake_count    = 0U;
static volatile uint32_t s_catchup_count = 0U;

#if defined(MOD_HAS_SCHED) && MOD_HAS_SCHED
static int s_main_id   = -1;
static int s_worker_id = -1;

#if defined(MOD_HAS_NOTIFY) && MOD_HAS_NOTIFY
typedef enum {
	WORKER_CMD_NONE = 0,
	WORKER_CMD_NOTIFY_ECHO,
	WORKER_CMD_SPIN
} worker_cmd_t;

static volatile worker_cmd_t s_worker_cmd    = WORKER_CMD_NONE;
static volatile bool         s_spin_active   = false;
static volatile os_status_t  s_worker_rx_rc  = OS_ERR;
static volatile uint32_t     s_worker_rx_val = 0U;
static k_timer_t             s_notify_tmr    = K_TIMER_INIT;
#endif
#endif /* MOD_HAS_SCHED */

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

static void one_cb(void *arg)
{
	(void)arg;
	s_one_count++;
}

static void per_cb(void *arg)
{
	(void)arg;
	s_per_count++;
}

static void reentrant_a_cb(void *arg)
{
	(void)arg;
	s_a_count++;
	if (k_timer_start_ms(&s_tmr_b, 20U) != OS_OK ||
	    k_timer_reset(&s_tmr_c) != OS_OK) {
		s_reentrant_ok = false;
	}
}

static void reentrant_b_cb(void *arg)
{
	(void)arg;
	s_b_count++;
	if (s_b_count == 2U) {
		if (k_timer_stop(&s_tmr_b) != OS_OK) {
			s_reentrant_ok = false;
		}
	}
}

static void reentrant_c_cb(void *arg)
{
	(void)arg;
	s_c_count++;
}

static void wake_cb(void *arg)
{
	(void)arg;
	s_wake_count++;
}

static void catchup_cb(void *arg)
{
	(void)arg;
	s_catchup_count++;
}

static bool run_test1_swtimer_isr_core(void)
{
	bool ok = true;
	static k_timer_t null_tmr = K_TIMER_INIT;

	/* 1a: os_uptime_ns() and os_uptime_ms() monotonicity. */
	{
		uint64_t ns0 = os_uptime_ns();
		uint64_t ms0 = os_uptime_ms();
		os_sleep_ms(30U);
		uint64_t ns1 = os_uptime_ns();
		uint64_t ms1 = os_uptime_ms();
		if (ns1 <= ns0 || (ns1 - ns0) < 25000000ULL ||
		    ms1 <= ms0 || (ms1 - ms0) < 25ULL) {
			ok = false;
		}
	}

	/* 1b: cb == NULL query timer + remaining_ns countdown. */
	if (k_timer_init(&null_tmr, NULL, NULL, K_TIMER_ONE_SHOT) != OS_OK ||
	    k_timer_start_ms(&null_tmr, 60U) != OS_OK ||
	    !k_timer_is_active(&null_tmr)) {
		ok = false;
	} else {
		uint64_t r1 = k_timer_remaining_ns(&null_tmr);
		os_sleep_ms(30U);
		uint64_t r2 = k_timer_remaining_ns(&null_tmr);
		if (r1 == 0ULL || r2 >= r1) {
			ok = false;
		}
		os_sleep_ms(50U);
		if (k_timer_is_active(&null_tmr) || k_timer_remaining_ns(&null_tmr) != 0ULL) {
			ok = false;
		}
	}

	/* 1c: One-shot and periodic zero-drift timers. */
	s_one_count = 0U;
	if (k_timer_init(&s_tmr_one, one_cb, NULL, K_TIMER_ONE_SHOT) != OS_OK ||
	    k_timer_start_ms(&s_tmr_one, 20U) != OS_OK) {
		ok = false;
	}
	os_sleep_ms(40U);
	if (s_one_count != 1U || k_timer_is_active(&s_tmr_one)) {
		ok = false;
	}

	s_per_count = 0U;
	if (k_timer_init(&s_tmr_per, per_cb, NULL, K_TIMER_PERIODIC) != OS_OK ||
	    k_timer_start_ms(&s_tmr_per, 30U) != OS_OK) {
		ok = false;
	}
	os_sleep_ms(110U);
	if (k_timer_stop(&s_tmr_per) != OS_OK || k_timer_is_active(&s_tmr_per)) {
		ok = false;
	}
	uint32_t snap = s_per_count;
	os_sleep_ms(40U);
	if (snap < 3U || s_per_count != snap) {
		ok = false;
	}

	/* 1d: Re-entrant start/reset/stop inside SysTick ISR callbacks. */
	s_a_count = 0U;
	s_b_count = 0U;
	s_c_count = 0U;
	s_reentrant_ok = true;
	if (k_timer_init(&s_tmr_a, reentrant_a_cb, NULL, K_TIMER_ONE_SHOT) != OS_OK ||
	    k_timer_init(&s_tmr_b, reentrant_b_cb, NULL, K_TIMER_PERIODIC) != OS_OK ||
	    k_timer_init(&s_tmr_c, reentrant_c_cb, NULL, K_TIMER_ONE_SHOT) != OS_OK) {
		ok = false;
	} else {
		if (k_timer_start_ms(&s_tmr_c, 50U) != OS_OK ||
		    k_timer_start_ms(&s_tmr_a, 20U) != OS_OK) {
			ok = false;
		}
		os_sleep_ms(140U);
		if (!s_reentrant_ok ||
		    s_a_count != 1U || s_b_count != 2U || s_c_count != 1U ||
		    k_timer_is_active(&s_tmr_a) ||
		    k_timer_is_active(&s_tmr_b) ||
		    k_timer_is_active(&s_tmr_c)) {
			ok = false;
		}
	}

	return ok;
}

static bool run_test2_wake_and_catchup(void)
{
	bool ok = true;

	/* 2a: Wake-probe fires 50ms periodic timer across os_sleep_ms(250U). */
	s_wake_count = 0U;
	if (k_timer_init(&s_wake_tmr, wake_cb, NULL, K_TIMER_PERIODIC) != OS_OK ||
	    k_timer_start_ms(&s_wake_tmr, 50U) != OS_OK) {
		return false;
	}
	os_sleep_ms(250U);
	if (k_timer_stop(&s_wake_tmr) != OS_OK || k_timer_is_active(&s_wake_tmr)) {
		ok = false;
	}
	uint32_t snap_wake = s_wake_count;
	os_sleep_ms(60U);
	if (snap_wake < 4U || s_wake_count != snap_wake) {
		ok = false;
	}

	/* 2b: k_time_advance(5) multi-tick catch-up via "irq_probe". */
	{
		const k_device_t *probe_dev = k_dev_find("irq_probe");
		if (probe_dev == NULL || probe_dev->ops == NULL || probe_dev->ops->ioctl == NULL) {
			ok = false;
		} else {
			s_catchup_count = 0U;
			if (k_timer_init(&s_catchup_tmr, catchup_cb, NULL, K_TIMER_PERIODIC) != OS_OK ||
			    k_timer_start_ms(&s_catchup_tmr, 10U) != OS_OK) {
				ok = false;
			} else {
				uint32_t before = s_catchup_count;
				int rc = probe_dev->ops->ioctl(probe_dev->priv,
				                               IRQ_PROBE_CMD_ADVANCE_TICKS,
				                               5U);
				uint32_t after = s_catchup_count;
				(void)k_timer_stop(&s_catchup_tmr);
				if (rc != (int)OS_OK || (after - before) < 5U) {
					ok = false;
				}
			}
		}
	}

	return ok;
}

#if defined(MOD_HAS_SCHED) && MOD_HAS_SCHED

#if defined(MOD_HAS_NOTIFY) && MOD_HAS_NOTIFY
static void notify_tmr_cb(void *arg)
{
	(void)arg;
	(void)os_task_notify_from_isr(s_main_id, 0x13572468UL, OS_NOTIFY_SET_OVERWRITE);
}

static void worker_task(void)
{
	for (;;) {
		uint32_t cmd = 0U;
		if (os_task_notify_wait(0U, 0xFFFFFFFFUL, &cmd, OS_WAIT_FOREVER) != OS_OK) {
			continue;
		}

		if (s_worker_cmd == WORKER_CMD_NOTIFY_ECHO) {
			s_worker_rx_val = cmd;
			s_worker_rx_rc = OS_OK;
			(void)os_task_notify(s_main_id, 0xCAFEBABEUL, OS_NOTIFY_SET_OVERWRITE);
		} else if (s_worker_cmd == WORKER_CMD_SPIN) {
			while (s_spin_active) {
				__asm__ volatile ("nop");
			}
			(void)os_task_notify(s_main_id, 0x00005709UL, OS_NOTIFY_SET_OVERWRITE);
		}
	}
}
#else
static void worker_task(void)
{
	for (;;) {
		os_sleep_ms(1000U);
	}
}
#endif /* MOD_HAS_NOTIFY */

static bool run_test3_mode_specific(void)
{
	bool ok = true;

	/* 3a: sched_rr os_task_get_prio() validation (0, invalid, OS_TASK_SELF). */
	if (os_task_get_prio(OS_TASK_SELF) != 0 ||
	    os_task_get_prio(s_main_id) != 0 ||
	    os_task_get_prio(s_worker_id) != 0 ||
	    os_task_get_prio(0) != (int)OS_EINVAL ||
	    os_task_get_prio(99) != (int)OS_EINVAL ||
	    os_task_get_prio(-2) != (int)OS_EINVAL) {
		ok = false;
	}

#if defined(MOD_HAS_NOTIFY) && MOD_HAS_NOTIFY
	/* 3b: swtimer_isr -> os_task_notify_from_isr and task-to-task notify. */
	{
		uint32_t rx = 0U;
		(void)os_task_notify(OS_TASK_SELF, 0U, OS_NOTIFY_SET_OVERWRITE);
		(void)os_task_notify_wait(0U, 0xFFFFFFFFUL, &rx, OS_NO_WAIT);

		if (k_timer_init(&s_notify_tmr, notify_tmr_cb, NULL, K_TIMER_ONE_SHOT) != OS_OK ||
		    k_timer_start_ms(&s_notify_tmr, 20U) != OS_OK ||
		    os_task_notify_wait(0U, 0xFFFFFFFFUL, &rx, 500U) != OS_OK ||
		    rx != 0x13572468UL) {
			ok = false;
		}

		s_worker_rx_rc = OS_ERR;
		s_worker_rx_val = 0U;
		s_worker_cmd = WORKER_CMD_NOTIFY_ECHO;
		if (os_task_notify(s_worker_id, 0x24681357UL, OS_NOTIFY_SET_OVERWRITE) != OS_OK ||
		    os_task_notify_wait(0U, 0xFFFFFFFFUL, &rx, 500U) != OS_OK ||
		    rx != 0xCAFEBABEUL ||
		    s_worker_rx_rc != OS_OK || s_worker_rx_val != 0x24681357UL) {
			ok = false;
		}
	}

	/* 3c: Real SysTick ISR guard & swtimer_isr probe via "irq_probe". */
	{
		const k_device_t *probe_dev = k_dev_find("irq_probe");
		os_status_t probe_res = OS_ERR;
		uint32_t ack = 0U;

		if (probe_dev == NULL || probe_dev->ops == NULL || probe_dev->ops->ioctl == NULL) {
			ok = false;
		} else {
			s_worker_cmd = WORKER_CMD_SPIN;
			s_spin_active = true;
			(void)os_task_notify(s_worker_id, 1U, OS_NOTIFY_SET_OVERWRITE);

			if (probe_dev->ops->ioctl(probe_dev->priv, IRQ_PROBE_CMD_ARM, 0U) != (int)OS_OK) {
				ok = false;
			} else {
				int rc = (int)OS_EBUSY;
				for (uint32_t i = 0U; i < 100U && rc == (int)OS_EBUSY; ++i) {
					os_sleep_ms(10U);
					rc = probe_dev->ops->ioctl(probe_dev->priv,
					                           IRQ_PROBE_CMD_GET_RESULT,
					                           (uintptr_t)&probe_res);
				}
				if (rc != (int)OS_OK || probe_res != OS_OK) {
					ok = false;
				}
			}

			/* Consume and verify the ISR notification posted by _probe45_on_tick(). */
			if (os_task_notify_wait(0U, 0xFFFFFFFFUL, &ack, 200U) != OS_OK ||
			    ack != 0xCAFE0045UL) {
				ok = false;
			}

			s_spin_active = false;
			if (os_task_notify_wait(0U, 0xFFFFFFFFUL, &ack, 500U) != OS_OK ||
			    ack != 0x00005709UL) {
				ok = false;
			}
		}
	}
#endif /* MOD_HAS_NOTIFY */

	return ok;
}

#else /* !MOD_HAS_SCHED (baremetal) */

static bool run_test3_mode_specific(void)
{
	bool ok = true;

	/* Verify scheduler/notify public stubs cleanly return OS_ENOSYS in baremetal. */
	if (os_task_get_prio(OS_TASK_SELF) != (int)OS_ENOSYS ||
	    os_task_create_prio(NULL, 0U) != (int)OS_ENOSYS ||
	    os_task_notify(1, 0U, OS_NOTIFY_NO_ACTION) != OS_ENOSYS) {
		ok = false;
	}

	/*
	 * Poll in Thread mode with `nop` (rather than os_sleep_ms) so SysTick
	 * fires in real Handler mode (`hal_cpu_in_irq() == true`) even when
	 * CONFIG_TICKLESS_IDLE=ON.
	 */
	const k_device_t *probe_dev = k_dev_find("irq_probe");
	os_status_t probe_res = OS_ERR;
	if (probe_dev == NULL || probe_dev->ops == NULL || probe_dev->ops->ioctl == NULL) {
		return false;
	}
	if (probe_dev->ops->ioctl(probe_dev->priv, IRQ_PROBE_CMD_ARM, 0U) != (int)OS_OK) {
		return false;
	}

	int rc = (int)OS_EBUSY;
	for (uint32_t i = 0U; i < 2000000U && rc == (int)OS_EBUSY; ++i) {
		__asm__ volatile ("nop");
		rc = probe_dev->ops->ioctl(probe_dev->priv,
		                           IRQ_PROBE_CMD_GET_RESULT,
		                           (uintptr_t)&probe_res);
	}
	if (rc != (int)OS_OK || probe_res != OS_OK) {
		ok = false;
	}

	return ok;
}

#endif /* MOD_HAS_SCHED */

static void run_all_tests(void)
{
	uint32_t passed = 0U;
	uint32_t failed = 0U;
	uint32_t skipped = 0U;

	os_puts("[STAGE4_5_ISR] Starting Direct-ISR Software Timer Demo\n");

	if (run_test1_swtimer_isr_core()) {
		os_puts("[TEST 1] swtimer_isr core, re-entrancy & uptime [PASS]\n");
		passed++;
	} else {
		os_puts("[TEST 1] swtimer_isr core, re-entrancy & uptime [FAIL]\n");
		failed++;
	}

	if (run_test2_wake_and_catchup()) {
		os_puts("[TEST 2] wake-probe & k_time_advance catch-up [PASS]\n");
		passed++;
	} else {
		os_puts("[TEST 2] wake-probe & k_time_advance catch-up [FAIL]\n");
		failed++;
	}

	if (run_test3_mode_specific()) {
#if defined(MOD_HAS_SCHED) && MOD_HAS_SCHED
		os_puts("[TEST 3] rtos_rr prio, notify & SysTick ISR probe [PASS]\n");
#else
		os_puts("[TEST 3] baremetal stubs & SysTick ISR probe [PASS]\n");
#endif
		passed++;
	} else {
#if defined(MOD_HAS_SCHED) && MOD_HAS_SCHED
		os_puts("[TEST 3] rtos_rr prio, notify & SysTick ISR probe [FAIL]\n");
#else
		os_puts("[TEST 3] baremetal stubs & SysTick ISR probe [FAIL]\n");
#endif
		failed++;
	}

	os_puts("[STAGE4_5_ISR SUMMARY] passed=");
	print_u32(passed);
	os_puts(" failed=");
	print_u32(failed);
	os_puts(" skipped=");
	print_u32(skipped);
	os_puts("\n");
}

#if defined(MOD_HAS_SCHED) && MOD_HAS_SCHED
static void demo_task(void)
{
	run_all_tests();
}

int main(void)
{
	s_worker_id = os_task_create(worker_task);
	s_main_id   = os_task_create(demo_task);

	if (s_worker_id < 1 || s_main_id < 1) {
		os_puts("[STAGE4_5_ISR] Failed to create tasks\n");
		return -1;
	}

	return 0;
}
#else
int main(void)
{
	run_all_tests();
	return 0;
}
#endif
