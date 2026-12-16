/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Layer 2 Generic Kernel IRQ Probe Module (tests/irq_probe/irq_probe.c).
 *
 * Layer boundary: Includes ONLY standard headers, modos_autoconf.h,
 * common/module.h, Layer 1 hal/hal_cpu.h, Layer 2 kernel/public headers, and
 * (when TIME/SCHED are active) kernel/internal/{time,sched}.h. ZERO arch/,
 * soc/, board/, drivers/, or examples/ includes.
 *
 * Purpose:
 *   Registers the `"irq_probe"` device (`MOD_INIT_DRIVER`) so Layer 4 tests
 *   across Stage 4, Stage 4.5, and future milestones can verify real SysTick ISR
 *   behavior through `k_dev_find("irq_probe")` and `dev->ops->ioctl()` while
 *   consuming only one `kernel/time` tick-listener slot:
 *     - cmd == 1U: arm one-shot SysTick ISR probe (`arg` is optional
 *                  `(k_sem_t *)` completion semaphore when `MOD_HAS_SYNC`, or
 *                  `0U` when polling via cmd == 2U). Exercises whichever
 *                  capabilities (`SYNC`, `IPC`, `NOTIFY`, `SWTIMER`) are active.
 *     - cmd == 2U: read `*(os_status_t *)arg` probe pass/fail outcome; returns
 *                  `OS_EBUSY` while armed, `OS_OK` once completed.
 *     - cmd == 3U: arm one-shot SysTick ISR `os_task_notify_from_isr_indexed`
 *                  wakeup targeting `(int)arg` (requires `MOD_HAS_NOTIFY`).
 *     - cmd == 4U: invoke `k_time_advance((mod_tick_t)arg)` (`arg >= 1U`) to
 *                  exercise multi-tick listener catch-up (e.g., `swtimer_isr`).
 *     - cmd == 5U: arm one-shot SysTick ISR `swtimer` start/query/reset probe
 *                  targeting `(k_timer_t *)arg` (requires `MOD_HAS_SWTIMER`).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "modos_autoconf.h"
#include "common/module.h"
#include "hal/hal_cpu.h"
#include "kernel/public/device.h"
#include "kernel/public/ipc.h"
#include "kernel/public/notify.h"
#include "kernel/public/status.h"
#include "kernel/public/swtimer.h"
#include "kernel/public/sync.h"
#include "kernel/public/task.h"
#include "kernel/public/time.h"

#if defined(MOD_HAS_TIME) && MOD_HAS_TIME
#include "kernel/internal/time.h"
#endif

#if defined(MOD_HAS_SCHED) && MOD_HAS_SCHED
#include "kernel/internal/sched.h"
#endif

#define IRQ_PROBE_CMD_ARM           1U
#define IRQ_PROBE_CMD_GET_RESULT    2U
#define IRQ_PROBE_CMD_ARM_NOTIFY    3U
#define IRQ_PROBE_CMD_ADVANCE_TICKS 4U
#define IRQ_PROBE_CMD_ARM_TIMER     5U

#define IRQ_PROBE_NOTIFY_MAGIC 0xA5A54501UL

#if defined(MOD_HAS_TIME) && MOD_HAS_TIME

static bool        s_armed        = false;
static os_status_t s_probe_result = OS_ERR;

#if defined(MOD_HAS_SYNC) && MOD_HAS_SYNC
static k_sem_t   *s_done_sem = NULL;
static k_sem_t    s_isr_sem  = K_SEM_INIT(0U, 1U);
static k_mutex_t  s_isr_mtx  = K_MUTEX_INIT;
#endif

#if defined(MOD_HAS_NOTIFY) && MOD_HAS_NOTIFY
static bool s_notify_armed     = false;
static int  s_notify_target_id = -1;
static int  s_arm_caller_id    = -1;
#endif

#if defined(MOD_HAS_SWTIMER) && MOD_HAS_SWTIMER
static k_timer_t  s_isr_tmr    = K_TIMER_INIT;
static bool       s_tmr_armed  = false;
static k_timer_t *s_tmr_target = NULL;
#endif

#if defined(MOD_HAS_IPC) && MOD_HAS_IPC
static uint32_t s_isr_mbox_buf[1];
static k_msgq_t s_isr_mbox = K_MSGQ_INIT(s_isr_mbox_buf, sizeof(uint32_t), 1U);
static uint32_t s_isr_q2_buf[2];
static k_msgq_t s_isr_q2   = K_MSGQ_INIT(s_isr_q2_buf, sizeof(uint32_t), 2U);
#endif

/*
 * Tick listener executed inside SysTick_Handler (`hal_cpu_in_irq() == true`)
 * to run whichever one-shot ISR probes are currently armed.
 */
static void _probe_on_tick(mod_tick_t now)
{
	(void)now;

	hal_irq_state_t key = hal_irq_save();
	bool run_main = s_armed;
	s_armed = false;

#if defined(MOD_HAS_SYNC) && MOD_HAS_SYNC
	k_sem_t *done = run_main ? s_done_sem : NULL;
	if (run_main) {
		s_done_sem = NULL;
	}
#endif

#if defined(MOD_HAS_NOTIFY) && MOD_HAS_NOTIFY
	int arm_tid = s_arm_caller_id;
	bool run_notify = s_notify_armed;
	int notify_tid = s_notify_target_id;
	if (run_notify) {
		s_notify_armed = false;
		s_notify_target_id = -1;
	}
#endif

#if defined(MOD_HAS_SWTIMER) && MOD_HAS_SWTIMER
	bool run_tmr = s_tmr_armed;
	k_timer_t *tmr_target = s_tmr_target;
	if (run_tmr) {
		s_tmr_armed = false;
		s_tmr_target = NULL;
	}
#endif
	hal_irq_restore(key);

	if (run_main) {
		bool all_ok = hal_cpu_in_irq();

#if defined(MOD_HAS_SYNC) && MOD_HAS_SYNC
		{
			/* Non-ISR sync APIs must reject ISR callers with OS_EPERM. */
			if (k_sem_init(&s_isr_sem, 0U, 1U) != OS_EPERM ||
			    k_sem_take(&s_isr_sem, OS_NO_WAIT) != OS_EPERM ||
			    k_sem_give(&s_isr_sem) != OS_EPERM ||
			    k_mutex_init(&s_isr_mtx) != OS_EPERM ||
			    k_mutex_lock(&s_isr_mtx, OS_NO_WAIT) != OS_EPERM ||
			    k_mutex_unlock(&s_isr_mtx) != OS_EPERM) {
				all_ok = false;
			}

			/* Exercise ISR-safe semaphore round-trip: EBUSY -> give -> take -> EBUSY. */
			if (k_sem_take_from_isr(&s_isr_sem) != OS_EBUSY ||
			    k_sem_give_from_isr(&s_isr_sem) != OS_OK ||
			    k_sem_take_from_isr(&s_isr_sem) != OS_OK ||
			    k_sem_take_from_isr(&s_isr_sem) != OS_EBUSY) {
				all_ok = false;
			}
		}
#endif

#if defined(MOD_HAS_NOTIFY) && MOD_HAS_NOTIFY
		{
			uint32_t dummy_val = 0U;
			int valid_tid = (arm_tid >= 1) ? arm_tid : 1;

			/* Non-ISR notify APIs must reject ISR callers. */
			if (os_task_notify_indexed(valid_tid, 0U, 1U, OS_NOTIFY_SET_BITS) != OS_EPERM ||
			    os_task_notify_wait_indexed(0U, 0U, 0U, &dummy_val, OS_NO_WAIT) != OS_EPERM ||
			    os_task_notify_take_indexed(0U, true, OS_NO_WAIT) != 0U ||
			    os_task_notify_state_clear_indexed(valid_tid, 0U) != OS_EPERM) {
				all_ok = false;
			}

			/* Reject OS_TASK_SELF and idle slot 0 from ISR; exercise valid ISR notify. */
			if (os_task_notify_from_isr_indexed(OS_TASK_SELF, 0U, 1U,
			                                    OS_NOTIFY_SET_OVERWRITE) != OS_EINVAL ||
			    os_task_notify_from_isr_indexed(0, 0U, 1U,
			                                    OS_NOTIFY_SET_OVERWRITE) != OS_EINVAL) {
				all_ok = false;
			}
			if (arm_tid >= 1) {
				if (os_task_notify_from_isr_indexed(arm_tid, 0U, 0xCAFE0045UL,
				                                    OS_NOTIFY_SET_OVERWRITE) != OS_OK ||
				    os_task_notify_from_isr_indexed(arm_tid, 0U, 0xCAFE0046UL,
				                                    OS_NOTIFY_SET_IF_EMPTY) != OS_EBUSY) {
					all_ok = false;
				}
			}
		}
#endif

#if defined(MOD_HAS_IPC) && MOD_HAS_IPC
		{
			uint32_t tx_val = 0x5A5AC33CUL;
			uint32_t v1 = 0x12345678UL;
			uint32_t v2 = 0x87654321UL;
			uint32_t rx = 0U;

			/* Non-ISR queue APIs must reject ISR callers. */
			if (k_msgq_init(&s_isr_q2, s_isr_q2_buf, sizeof(uint32_t), 2U) != OS_EPERM ||
			    k_msgq_send(&s_isr_q2, &tx_val, OS_NO_WAIT) != OS_EPERM ||
			    k_msgq_recv(&s_isr_q2, &rx, OS_NO_WAIT) != OS_EPERM ||
			    k_msgq_purge(&s_isr_q2) != OS_EPERM ||
			    k_msgq_overwrite(&s_isr_mbox, &v1) != OS_EPERM ||
			    k_msgq_peek(&s_isr_mbox, &rx, OS_NO_WAIT) != OS_EPERM) {
				all_ok = false;
			}

			/* Base queue ISR round-trip: EBUSY -> send -> count -> recv -> EBUSY. */
			if (k_msgq_recv_from_isr(&s_isr_q2, &rx) != OS_EBUSY ||
			    k_msgq_send_from_isr(&s_isr_q2, &tx_val) != OS_OK ||
			    k_msgq_count(&s_isr_q2) != 1U ||
			    k_msgq_recv_from_isr(&s_isr_q2, &rx) != OS_OK || rx != tx_val ||
			    k_msgq_recv_from_isr(&s_isr_q2, &rx) != OS_EBUSY) {
				all_ok = false;
			}

			/* Overwrite and non-destructive peek on capacity-1 mailbox. */
			if (k_msgq_peek_from_isr(&s_isr_mbox, &rx) != OS_EBUSY ||
			    k_msgq_overwrite_from_isr(&s_isr_q2, &v1) != OS_EINVAL ||
			    k_msgq_overwrite_from_isr(&s_isr_mbox, &v1) != OS_OK ||
			    k_msgq_overwrite_from_isr(&s_isr_mbox, &v2) != OS_OK ||
			    k_msgq_count(&s_isr_mbox) != 1U ||
			    k_msgq_peek_from_isr(&s_isr_mbox, &rx) != OS_OK || rx != v2 ||
			    k_msgq_count(&s_isr_mbox) != 1U ||
			    k_msgq_recv_from_isr(&s_isr_mbox, &rx) != OS_OK || rx != v2 ||
			    k_msgq_count(&s_isr_mbox) != 0U) {
				all_ok = false;
			}
		}
#endif

#if defined(MOD_HAS_SWTIMER) && MOD_HAS_SWTIMER
		{
			if (k_timer_init(&s_isr_tmr, NULL, NULL, K_TIMER_ONE_SHOT) != OS_OK ||
			    k_timer_is_active(&s_isr_tmr) ||
			    k_timer_start_ms(&s_isr_tmr, 50U) != OS_OK ||
			    !k_timer_is_active(&s_isr_tmr) ||
			    k_timer_remaining_ns(&s_isr_tmr) == 0ULL ||
			    k_timer_reset(&s_isr_tmr) != OS_OK ||
			    !k_timer_is_active(&s_isr_tmr) ||
			    k_timer_stop(&s_isr_tmr) != OS_OK ||
			    k_timer_is_active(&s_isr_tmr) ||
			    k_timer_remaining_ns(&s_isr_tmr) != 0ULL) {
				all_ok = false;
			}
		}
#endif

		key = hal_irq_save();
		s_probe_result = all_ok ? OS_OK : OS_ERR;
		hal_irq_restore(key);

#if defined(MOD_HAS_SYNC) && MOD_HAS_SYNC
		if (done != NULL) {
			(void)k_sem_give_from_isr(done);
		}
#endif
	}

#if defined(MOD_HAS_NOTIFY) && MOD_HAS_NOTIFY
	if (run_notify && notify_tid >= 1 && hal_cpu_in_irq()) {
		(void)os_task_notify_from_isr_indexed(notify_tid, 0U,
		                                    IRQ_PROBE_NOTIFY_MAGIC,
		                                    OS_NOTIFY_SET_OVERWRITE);
	}
#endif

#if defined(MOD_HAS_SWTIMER) && MOD_HAS_SWTIMER
	if (run_tmr && tmr_target != NULL) {
		bool tmr_ok = hal_cpu_in_irq();
		if (k_timer_start_ms(tmr_target, 30U) != OS_OK ||
		    !k_timer_is_active(tmr_target) ||
		    k_timer_remaining_ns(tmr_target) == 0ULL ||
		    k_timer_reset(tmr_target) != OS_OK) {
			tmr_ok = false;
		}
		key = hal_irq_save();
		s_probe_result = tmr_ok ? OS_OK : OS_ERR;
		hal_irq_restore(key);
	}
#endif
}

#endif /* MOD_HAS_TIME */

static int _probe_ioctl(void *priv, uint32_t cmd, uintptr_t arg)
{
	(void)priv;

	if (hal_cpu_in_irq()) {
		return (int)OS_EPERM;
	}

#if defined(MOD_HAS_TIME) && MOD_HAS_TIME
	if (cmd == IRQ_PROBE_CMD_ARM) {
		hal_irq_state_t key = hal_irq_save();
#if defined(MOD_HAS_SYNC) && MOD_HAS_SYNC
		s_done_sem = (k_sem_t *)arg;
#else
		(void)arg;
#endif
#if defined(MOD_HAS_NOTIFY) && MOD_HAS_NOTIFY
#if defined(MOD_HAS_SCHED) && MOD_HAS_SCHED
		tcb_t *curr = sched_get_current();
		s_arm_caller_id = (curr != NULL && curr->id != 0U) ? (int)curr->id : -1;
#else
		s_arm_caller_id = -1;
#endif
#endif
		s_probe_result = OS_ERR;
		s_armed = true;
		hal_irq_restore(key);
		return (int)OS_OK;
	}

	if (cmd == IRQ_PROBE_CMD_GET_RESULT) {
		if (arg == 0U) {
			return (int)OS_EINVAL;
		}
		hal_irq_state_t key = hal_irq_save();
		bool busy = s_armed;
#if defined(MOD_HAS_SWTIMER) && MOD_HAS_SWTIMER
		if (s_tmr_armed) {
			busy = true;
		}
#endif
		os_status_t res = s_probe_result;
		hal_irq_restore(key);
		if (busy) {
			return (int)OS_EBUSY;
		}
		*(os_status_t *)arg = res;
		return (int)OS_OK;
	}

	if (cmd == IRQ_PROBE_CMD_ARM_NOTIFY) {
#if defined(MOD_HAS_NOTIFY) && MOD_HAS_NOTIFY
		if (arg == 0U) {
			return (int)OS_EINVAL;
		}
		hal_irq_state_t key = hal_irq_save();
		s_notify_target_id = (int)arg;
		s_notify_armed = true;
		hal_irq_restore(key);
		return (int)OS_OK;
#else
		(void)arg;
		return (int)OS_ENOSYS;
#endif
	}

	if (cmd == IRQ_PROBE_CMD_ADVANCE_TICKS) {
		if (arg == 0U) {
			return (int)OS_EINVAL;
		}
		k_time_advance((mod_tick_t)arg);
		return (int)OS_OK;
	}

	if (cmd == IRQ_PROBE_CMD_ARM_TIMER) {
#if defined(MOD_HAS_SWTIMER) && MOD_HAS_SWTIMER
		if (arg == 0U) {
			return (int)OS_EINVAL;
		}
		hal_irq_state_t key = hal_irq_save();
		s_probe_result = OS_ERR;
		s_tmr_target = (k_timer_t *)arg;
		s_tmr_armed = true;
		hal_irq_restore(key);
		return (int)OS_OK;
#else
		(void)arg;
		return (int)OS_ENOSYS;
#endif
	}

	return (int)OS_ENOSYS;
#else
	(void)cmd;
	(void)arg;
	return (int)OS_ENOSYS;
#endif
}

static const k_device_ops_t s_irq_probe_ops = {
	.open  = NULL,
	.close = NULL,
	.read  = NULL,
	.write = NULL,
	.ioctl = _probe_ioctl,
	.mmap  = NULL,
};

static k_device_t s_irq_probe_dev = {
	.name = "irq_probe",
	.priv = NULL,
	.ops  = &s_irq_probe_ops,
	.next = NULL,
};

static void _probe_init(void)
{
	(void)k_dev_register(&s_irq_probe_dev);
#if defined(MOD_HAS_TIME) && MOD_HAS_TIME
	(void)k_time_register_listener(_probe_on_tick);
#endif
}

MOD_INIT_DRIVER(_probe_init);
