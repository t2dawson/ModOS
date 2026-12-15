/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Layer 2 Kernel IRQ Probe Module (tests/stage4_irq_probe/stage4_irq_probe.c).
 *
 * Layer boundary: Includes ONLY modos_autoconf.h, common/module.h, Layer 1
 * hal/hal_cpu.h, Layer 2 kernel/public/{device,ipc,status,sync,time}.h, and
 * (when TIME, SYNC, and IPC are active) kernel/internal/time.h. ZERO arch/,
 * soc/, board/, drivers/, or examples/ includes.
 *
 * Purpose:
 *   Registers the `"irq_probe"` device (`MOD_INIT_DRIVER`) so Layer 4 tests
 *   can verify real SysTick ISR behavior through `k_dev_find("irq_probe")`
 *   and `dev->ops->ioctl()` without bypassing Layer 4 include isolation:
 *     - cmd == 1U: arm one-shot ISR probe with `(k_sem_t *)arg` completion sem.
 *     - cmd == 2U: read `*(os_status_t *)arg` probe pass/fail outcome.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "modos_autoconf.h"
#include "common/module.h"
#include "hal/hal_cpu.h"
#include "kernel/public/device.h"
#include "kernel/public/ipc.h"
#include "kernel/public/status.h"
#include "kernel/public/sync.h"
#include "kernel/public/time.h"

#if defined(MOD_HAS_TIME) && MOD_HAS_TIME && \
    defined(MOD_HAS_SYNC) && MOD_HAS_SYNC && \
    defined(MOD_HAS_IPC) && MOD_HAS_IPC
#include "kernel/internal/time.h"
#endif

#define IRQ_PROBE_CMD_ARM        1U
#define IRQ_PROBE_CMD_GET_RESULT 2U

#if defined(MOD_HAS_TIME) && MOD_HAS_TIME && \
    defined(MOD_HAS_SYNC) && MOD_HAS_SYNC && \
    defined(MOD_HAS_IPC) && MOD_HAS_IPC

static k_spinlock_t s_probe_lock  = K_SPINLOCK_INIT;
static bool        s_armed        = false;
static k_sem_t    *s_done_sem     = NULL;
static os_status_t s_probe_result = OS_ERR;

/* Dedicated probe objects kept in clean empty state across one-shot runs. */
static k_sem_t   s_isr_sem  = K_SEM_INIT(0U, 1U);
static k_mutex_t s_isr_mtx  = K_MUTEX_INIT;
static uint32_t  s_isr_q_buf[2];
static k_msgq_t  s_isr_q    = K_MSGQ_INIT(s_isr_q_buf, sizeof(uint32_t), 2U);

/*
 * Tick listener executed inside SysTick_Handler when `s_armed` is true.
 * Asserts real exception context (`hal_cpu_in_irq()`), verifies all 10
 * non-ISR sync/IPC APIs return `OS_EPERM`, exercises `*_from_isr` semaphore
 * and message-queue round-trips, records `s_probe_result`, and wakes the
 * coordinator task via `k_sem_give_from_isr()`.
 */
static void _probe_on_tick(mod_tick_t now)
{
	(void)now;

	k_spin_key_t key = k_spin_lock(&s_probe_lock);
	if (!s_armed) {
		k_spin_unlock(&s_probe_lock, key);
		return;
	}
	s_armed = false;
	k_sem_t *done = s_done_sem;
	s_done_sem = NULL;
	k_spin_unlock(&s_probe_lock, key);

	bool all_ok = hal_cpu_in_irq();
	uint32_t tx_val = 0x5A5AC33CUL;
	uint32_t rx_val = 0U;

	/* Verify all 10 non-ISR sync & IPC primitives reject ISR callers. */
	if (k_sem_init(&s_isr_sem, 0U, 1U) != OS_EPERM) {
		all_ok = false;
	}
	if (k_sem_take(&s_isr_sem, OS_NO_WAIT) != OS_EPERM) {
		all_ok = false;
	}
	if (k_sem_give(&s_isr_sem) != OS_EPERM) {
		all_ok = false;
	}
	if (k_mutex_init(&s_isr_mtx) != OS_EPERM) {
		all_ok = false;
	}
	if (k_mutex_lock(&s_isr_mtx, OS_NO_WAIT) != OS_EPERM) {
		all_ok = false;
	}
	if (k_mutex_unlock(&s_isr_mtx) != OS_EPERM) {
		all_ok = false;
	}
	if (k_msgq_init(&s_isr_q, s_isr_q_buf, sizeof(uint32_t), 2U) != OS_EPERM) {
		all_ok = false;
	}
	if (k_msgq_send(&s_isr_q, &tx_val, OS_NO_WAIT) != OS_EPERM) {
		all_ok = false;
	}
	if (k_msgq_recv(&s_isr_q, &rx_val, OS_NO_WAIT) != OS_EPERM) {
		all_ok = false;
	}
	if (k_msgq_purge(&s_isr_q) != OS_EPERM) {
		all_ok = false;
	}

	/* Verify ISR-safe semaphore round-trip: EBUSY -> give -> take -> EBUSY. */
	if (k_sem_take_from_isr(&s_isr_sem) != OS_EBUSY) {
		all_ok = false;
	}
	if (k_sem_give_from_isr(&s_isr_sem) != OS_OK) {
		all_ok = false;
	}
	if (k_sem_take_from_isr(&s_isr_sem) != OS_OK) {
		all_ok = false;
	}
	if (k_sem_take_from_isr(&s_isr_sem) != OS_EBUSY) {
		all_ok = false;
	}

	/* Verify ISR-safe message queue round-trip: EBUSY -> send -> count -> recv -> EBUSY. */
	if (k_msgq_recv_from_isr(&s_isr_q, &rx_val) != OS_EBUSY) {
		all_ok = false;
	}
	if (k_msgq_send_from_isr(&s_isr_q, &tx_val) != OS_OK) {
		all_ok = false;
	}
	if (k_msgq_count(&s_isr_q) != 1U) {
		all_ok = false;
	}
	if (k_msgq_recv_from_isr(&s_isr_q, &rx_val) != OS_OK || rx_val != tx_val) {
		all_ok = false;
	}
	if (k_msgq_recv_from_isr(&s_isr_q, &rx_val) != OS_EBUSY) {
		all_ok = false;
	}

	key = k_spin_lock(&s_probe_lock);
	s_probe_result = all_ok ? OS_OK : OS_ERR;
	k_spin_unlock(&s_probe_lock, key);

	if (done != NULL) {
		(void)k_sem_give_from_isr(done);
	}
}

#endif /* MOD_HAS_TIME && MOD_HAS_SYNC && MOD_HAS_IPC */

static int _probe_ioctl(void *priv, uint32_t cmd, uintptr_t arg)
{
	(void)priv;

	if (hal_cpu_in_irq()) {
		return (int)OS_EPERM;
	}
	if (arg == 0U) {
		return (int)OS_EINVAL;
	}

#if defined(MOD_HAS_TIME) && MOD_HAS_TIME && \
    defined(MOD_HAS_SYNC) && MOD_HAS_SYNC && \
    defined(MOD_HAS_IPC) && MOD_HAS_IPC
	if (cmd == IRQ_PROBE_CMD_ARM) {
		k_spin_key_t key = k_spin_lock(&s_probe_lock);
		s_done_sem = (k_sem_t *)arg;
		s_probe_result = OS_ERR;
		s_armed = true;
		k_spin_unlock(&s_probe_lock, key);
		return (int)OS_OK;
	}
	if (cmd == IRQ_PROBE_CMD_GET_RESULT) {
		k_spin_key_t key = k_spin_lock(&s_probe_lock);
		*(os_status_t *)arg = s_probe_result;
		k_spin_unlock(&s_probe_lock, key);
		return (int)OS_OK;
	}
	return (int)OS_ENOSYS;
#else
	(void)cmd;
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
#if defined(MOD_HAS_TIME) && MOD_HAS_TIME && \
    defined(MOD_HAS_SYNC) && MOD_HAS_SYNC && \
    defined(MOD_HAS_IPC) && MOD_HAS_IPC
	(void)k_time_register_listener(_probe_on_tick);
#endif
}

MOD_INIT_DRIVER(_probe_init);
