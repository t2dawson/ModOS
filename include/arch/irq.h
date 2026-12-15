/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef ARCH_IRQ_H
#define ARCH_IRQ_H

/*
 * Capability: PROVIDES_EXCLUSIVE ARCH
 *
 * Layer 0 Standardized Arch-to-Kernel Weak Hooks.
 *
 * Visibility: Layer 0 (arch/, soc/) and Layer 2 (kernel/) overrides.
 *
 * Architecture exception handlers (SysTick_Handler, SVC_Handler) route through
 * these weak hooks rather than hardcoding Layer 2 time or syscall symbols.
 * Default empty implementations live in arch/ so bare-metal and zero-kernel
 * builds link cleanly.
 */

#ifdef __cplusplus
extern "C" {
#endif

void __arch_on_tick(void);
void __arch_on_syscall(void);

#ifdef __cplusplus
}
#endif

#endif /* ARCH_IRQ_H */
