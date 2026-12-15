/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef ARCH_RUNTIME_H
#define ARCH_RUNTIME_H

#include <stdint.h>

#include "common/module.h"

/*
 * Capability: PROVIDES_EXCLUSIVE ARCH / PROVIDES_EXCLUSIVE RUNTIME
 *
 * Layer 0 Startup-to-Runtime Contract & Canonical Linker Symbol Interface.
 *
 * Visibility: Layer 0 (arch/, soc/, boards/, runtime/) ONLY.
 *
 * Language-agnostic contract: the runtime module can be implemented in
 * Assembly, C, C++20, or #![no_std] Rust. All board linker scripts must export
 * the canonical section boundary symbols declared below so runtime modules
 * never scatter duplicate extern declarations across source files.
 */

/* Canonical linker script symbols exported by boards/<board>/linker.ld. */
extern uint32_t _sidata; /* Flash/ROM load address (LMA) of .data section. */
extern uint32_t _sdata;  /* Start of initialized .data in SRAM (VMA). */
extern uint32_t _edata;  /* End of initialized .data in SRAM (VMA). */
extern uint32_t _sbss;   /* Start of zero-initialized .bss in SRAM. */
extern uint32_t _ebss;   /* End of zero-initialized .bss in SRAM. */
extern uint32_t _estack; /* Top of initial main stack (MSP) in SRAM. */

extern const mod_init_fn_t __mod_init_start[]; /* First .mod_init.* entry. */
extern const mod_init_fn_t __mod_init_end[];   /* Past-the-end .mod_init.* marker. */

/* Implemented by the Layer 0 runtime module (e.g., runtime/runtime.c). */
__attribute__((noreturn)) void arch_runtime_init(const boot_args_t *args);

#endif /* ARCH_RUNTIME_H */
