/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef MODOS_KERNEL_PUBLIC_IPC_H
#define MODOS_KERNEL_PUBLIC_IPC_H

/*
 * Capability: PROVIDES_EXCLUSIVE IPC
 *
 * Public Kernel API: Fixed-Size Message Queues (`k_msgq_t`).
 *
 * Visibility: Layer 2 (kernel/), Layer 3 (drivers/), and Layer 4 (apps/).
 * Zero Layer 0/1 (`arch/`, `hal/`) or `kernel/internal/` includes.
 *
 * Capability-gated removability: when no module providing IPC is active
 * (MOD_HAS_IPC == 0), primitives collapse to minimal static inline stubs
 * (OS_ENOSYS / 0U) without duplicating ring-buffer logic in headers.
 */

#include <stddef.h>
#include <stdint.h>

#include "modos_autoconf.h"
#include "kernel/public/status.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
	void              *buf;
	size_t             msg_size;
	uint32_t           capacity;
	uint32_t           head;
	uint32_t           tail;
	uint32_t           used;
	os_waitq_storage_t send_waiters;
	os_waitq_storage_t recv_waiters;
} k_msgq_t;

#define K_MSGQ_INIT(buffer, size, cap) \
	{ (void *)(buffer), (size_t)(size), (uint32_t)(cap), 0U, 0U, 0U, OS_WAITQ_STORAGE_INIT, OS_WAITQ_STORAGE_INIT }

#if defined(MOD_HAS_IPC) && MOD_HAS_IPC

os_status_t k_msgq_init(k_msgq_t *q, void *buf, size_t msg_size, uint32_t capacity);
os_status_t k_msgq_send(k_msgq_t *q, const void *msg, uint32_t timeout_ms);
os_status_t k_msgq_recv(k_msgq_t *q, void *msg_out, uint32_t timeout_ms);
os_status_t k_msgq_send_from_isr(k_msgq_t *q, const void *msg);
os_status_t k_msgq_recv_from_isr(k_msgq_t *q, void *msg_out);
/* Mailbox-style overwrite for capacity-1 queues (OS_EINVAL if capacity != 1). */
os_status_t k_msgq_overwrite(k_msgq_t *q, const void *msg);
os_status_t k_msgq_overwrite_from_isr(k_msgq_t *q, const void *msg);
/* Non-destructive read of the oldest queued message (without waking send_waiters). */
os_status_t k_msgq_peek(k_msgq_t *q, void *msg_out, uint32_t timeout_ms);
os_status_t k_msgq_peek_from_isr(k_msgq_t *q, void *msg_out);
uint32_t    k_msgq_count(const k_msgq_t *q);
os_status_t k_msgq_purge(k_msgq_t *q);

#else /* !MOD_HAS_IPC: minimal public API stubs. */

static inline os_status_t k_msgq_init(k_msgq_t *q, void *buf, size_t msg_size, uint32_t capacity)
{
	(void)q;
	(void)buf;
	(void)msg_size;
	(void)capacity;
	return OS_ENOSYS;
}

static inline os_status_t k_msgq_send(k_msgq_t *q, const void *msg, uint32_t timeout_ms)
{
	(void)q;
	(void)msg;
	(void)timeout_ms;
	return OS_ENOSYS;
}

static inline os_status_t k_msgq_recv(k_msgq_t *q, void *msg_out, uint32_t timeout_ms)
{
	(void)q;
	(void)msg_out;
	(void)timeout_ms;
	return OS_ENOSYS;
}

static inline os_status_t k_msgq_send_from_isr(k_msgq_t *q, const void *msg)
{
	(void)q;
	(void)msg;
	return OS_ENOSYS;
}

static inline os_status_t k_msgq_recv_from_isr(k_msgq_t *q, void *msg_out)
{
	(void)q;
	(void)msg_out;
	return OS_ENOSYS;
}

static inline os_status_t k_msgq_overwrite(k_msgq_t *q, const void *msg)
{
	(void)q;
	(void)msg;
	return OS_ENOSYS;
}

static inline os_status_t k_msgq_overwrite_from_isr(k_msgq_t *q, const void *msg)
{
	(void)q;
	(void)msg;
	return OS_ENOSYS;
}

static inline os_status_t k_msgq_peek(k_msgq_t *q, void *msg_out, uint32_t timeout_ms)
{
	(void)q;
	(void)msg_out;
	(void)timeout_ms;
	return OS_ENOSYS;
}

static inline os_status_t k_msgq_peek_from_isr(k_msgq_t *q, void *msg_out)
{
	(void)q;
	(void)msg_out;
	return OS_ENOSYS;
}

static inline uint32_t k_msgq_count(const k_msgq_t *q)
{
	(void)q;
	return 0U;
}

static inline os_status_t k_msgq_purge(k_msgq_t *q)
{
	(void)q;
	return OS_ENOSYS;
}

#endif /* MOD_HAS_IPC */

#ifdef __cplusplus
}
#endif

#endif /* MODOS_KERNEL_PUBLIC_IPC_H */
