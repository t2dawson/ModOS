/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef MODOS_KERNEL_PUBLIC_STATUS_H
#define MODOS_KERNEL_PUBLIC_STATUS_H

/*
 * Contract: Shared public OS status codes & opaque wait-queue storage.
 *
 * Visibility: Layer 2 (kernel/), Layer 3 (drivers/), and Layer 4 (apps/).
 *
 * `os_waitq_storage_t` reserves pointer-sized/aligned storage for static
 * Layer 3/4 structs (`k_sem_t`, `k_mutex_t`, `k_msgq_t`) without exposing
 * scheduler `head`/`tail` pointer fields or `tcb_t` outside Layer 2.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int os_status_t;

#define OS_OK         ((os_status_t)0)
#define OS_ERR        ((os_status_t)-1)
#define OS_EINVAL     ((os_status_t)-2)
#define OS_ENOMEM     ((os_status_t)-3)
#define OS_EBUSY      ((os_status_t)-4)
#define OS_EAGAIN     ((os_status_t)-5)
#define OS_ETIMEDOUT  ((os_status_t)-6)
#define OS_EPERM      ((os_status_t)-7)
#define OS_EDEADLK    ((os_status_t)-8)
#define OS_ENOSYS     ((os_status_t)-9)

#define OS_NO_WAIT      0U
#define OS_WAIT_FOREVER 0xFFFFFFFFU

typedef struct {
	void *_priv[2];
} os_waitq_storage_t;

#define OS_WAITQ_STORAGE_INIT { { NULL, NULL } }

#ifdef __cplusplus
}
#endif

#endif /* MODOS_KERNEL_PUBLIC_STATUS_H */
