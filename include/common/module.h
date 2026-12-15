/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef COMMON_MODULE_H
#define COMMON_MODULE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Layer-Agnostic Module ABI & Registration Contract (Layers 0-4).
 *
 * Visibility: Staged into modos_inc/layer0..layer4. Contains ONLY pure
 * zero-dependency ABI/linker primitives (MOD_FUNC_IMPL, .mod_init/.mod_meta
 * registration macros, mod_init_fn_t, mod_module_desc_t, and boot_args_t).
 * NEVER place device, driver, or upper-layer structs in include/common/.
 */

/*
 * Zero-Overhead Contract Binding Macro (single-definition: use in C/C++ .c/.cpp
 * implementation files only, never inside multi-included headers).
 *
 * Binds a canonical include/ contract symbol (`contract_fn`) directly to a
 * module-private implementation (`impl_fn`) via an ELF symbol alias while
 * validating exact prototype compatibility via ISO-clean __typeof__().
 * Emits zero wrapper instructions even at -O0.
 *
 * Cross-TU / multi-language note: ELF __attribute__((alias(...))) requires the
 * target symbol to reside in the same translation unit; cross-TU C/C++20 or
 * #![no_std] Rust modules bind contract symbols directly via `extern "C"` or
 * `#[export_name = "<contract_fn>"]`.
 */
#define MOD_FUNC_IMPL(contract_fn, impl_fn) \
	extern __typeof__(contract_fn) contract_fn __attribute__((alias(#impl_fn)))

/*
 * Architecture-neutral early boot arguments forwarded from Reset_Handler
 * through the Layer 0 runtime into Layer 2 os_boot_entry(args). Cortex-M3
 * passes NULL; RISC-V, ARM64, and guest VMs populate DTB / hart / HV fields.
 */
typedef struct boot_args {
	uintptr_t dtb_addr;     /* Device tree blob address (0 if unused). */
	uintptr_t hart_id;      /* Boot CPU / hart identifier. */
	uintptr_t hv_info_addr; /* Hypervisor / bootloader info pointer (0 if unused). */
} boot_args_t;

/* Function pointer type stored in the sorted .mod_init.* linker section. */
typedef void (*mod_init_fn_t)(void);

#define MOD_META_MAGIC 0x4D4F444Fu /* "MODO" signature for dynamic .mod_meta. */

typedef enum {
	MOD_PRIO_EARLY  = 1U,
	MOD_PRIO_DRIVER = 2U,
	MOD_PRIO_SUBSYS = 3U,
	MOD_PRIO_APP    = 4U
} mod_init_prio_t;

typedef struct mod_module_desc {
	uint32_t magic;
	uint32_t priority;
	const char *name;
	mod_init_fn_t init;
} mod_module_desc_t;

/*
 * Dual-mode module registration:
 *   - STATIC build (!MODOS_BUILD_DYNAMIC): emits function pointers into
 *     numbered linker sections (.mod_init.1 .. .mod_init.4) gathered via
 *     KEEP(*(SORT(.mod_init.*))) and executed by Layer 0 runtime.
 *   - DYNAMIC build (MODOS_BUILD_DYNAMIC): emits a mod_module_desc_t metadata
 *     descriptor into .mod_meta for the dynamic ELF loader.
 */
#ifndef MODOS_BUILD_DYNAMIC

#define MOD_INIT_EARLY(fn) \
	static const mod_init_fn_t __mod_init_early_##fn \
		__attribute__((section(".mod_init.1"), used)) = (fn)

#define MOD_INIT_DRIVER(fn) \
	static const mod_init_fn_t __mod_init_driver_##fn \
		__attribute__((section(".mod_init.2"), used)) = (fn)

#define MOD_INIT_SUBSYS(fn) \
	static const mod_init_fn_t __mod_init_subsys_##fn \
		__attribute__((section(".mod_init.3"), used)) = (fn)

#define MOD_INIT_APP(fn) \
	static const mod_init_fn_t __mod_init_app_##fn \
		__attribute__((section(".mod_init.4"), used)) = (fn)

#else /* MODOS_BUILD_DYNAMIC: emit .mod_meta descriptors for dynamic ELF loader. */

#define _MOD_DEFINE_META(tag, prio, fn) \
	static const mod_module_desc_t __mod_meta_##tag##_##fn \
		__attribute__((section(".mod_meta"), used)) = { \
			.magic    = MOD_META_MAGIC, \
			.priority = (prio), \
			.name     = #fn, \
			.init     = (fn), \
		}

#define MOD_INIT_EARLY(fn)  _MOD_DEFINE_META(early,  MOD_PRIO_EARLY,  fn)
#define MOD_INIT_DRIVER(fn) _MOD_DEFINE_META(driver, MOD_PRIO_DRIVER, fn)
#define MOD_INIT_SUBSYS(fn) _MOD_DEFINE_META(subsys, MOD_PRIO_SUBSYS, fn)
#define MOD_INIT_APP(fn)    _MOD_DEFINE_META(app,    MOD_PRIO_APP,    fn)

#endif /* MODOS_BUILD_DYNAMIC */

#ifdef __cplusplus
}
#endif

#endif /* COMMON_MODULE_H */
