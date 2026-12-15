/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef KERNEL_INTERNAL_BOOT_H
#define KERNEL_INTERNAL_BOOT_H

#include "common/module.h"

/*
 * Capability: PROVIDES_EXCLUSIVE BOOT
 *
 * Internal Kernel Contract: Layer 2 Boot Entry Point.
 *
 * Visibility: Layer 2 (`kernel/`) ONLY (NEVER exposed to Layer 3/4).
 * Uses boot_args_t from layer-agnostic common/module.h so Layer 2 never
 * includes Layer 0 arch/ headers directly.
 */
__attribute__((noreturn)) void os_boot_entry(const boot_args_t *args);

#endif /* KERNEL_INTERNAL_BOOT_H */
