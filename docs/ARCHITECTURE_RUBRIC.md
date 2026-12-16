# ModOS Design & Verification Rubric

Before finishing ANY code generation, module addition, or refactoring task in `ModOS`, verify all changes against every rule below. If any check fails, fix the code before reporting completion.

---

## 1. Core Philosophies

### Philosophy 1 — "Everything is a module"
- **Irreducible Layer 0 BSP + canonical `include/` contracts:** Only the canonical C interface contracts in `include/` (`common/`, `arch/`, `soc/`, `board/`, `hal/`, `kernel/internal/`, `kernel/public/`) and the irreducible Layer 0 BSP boot chain (`arch/` [`PROVIDES_EXCLUSIVE ARCH`], `soc/` [`PROVIDES_EXCLUSIVE SOC`], `boards/` [`PROVIDES_EXCLUSIVE BOARD`], and top-level `runtime/` [`PROVIDES_EXCLUSIVE RUNTIME`], implementable in Assembly, C, C++20, or `#![no_std]` Rust) are permanent. Every implementation module across Layers 0–4 (`context.s`, `hal/cpu`, `hal/uart`, `hal/mem`, `kernel/*`, `drivers/*`, `app`, `loader`) is independently swappable **and removable**, and may be supplied as source (`.c`, `.cpp`, `.rs`, `.s`) or pre-compiled binary drops (`.a`, `.elf`, `.so`).
- **Declarative `.conf` & capability-driven (`PROVIDES` / `PROVIDES_EXCLUSIVE`):** Users add, swap, or remove modules via `.conf` files (`-DMOD_CONFIG=configs/...`, `modos_include()`, `modos_add_*()`, `modos_define_*()`) without editing core CMake scripts. Modules declare explicit `PROVIDES <CAP>` (additive) or `PROVIDES_EXCLUSIVE <CAP>` (singleton; colliding providers fail at configure time naming both modules, with zero hardcoded CMake singleton lists), emitted as `#define MOD_HAS_<CAP> 1|0` and `#define MOD_COUNT_<CAP> <N>` in `modos_autoconf.h`. Contract headers document their capability token via `/* Capability: PROVIDES_EXCLUSIVE ... */` / `/* Capability: PROVIDES ... */`.
- **Zero-overhead capability pass-throughs (`MOD_HAS_*`):** When `MOD_HAS_HAL_CPU == 0`, `MOD_HAS_HAL_TIMER == 0`, `MOD_HAS_HAL_MEM == 0`, `MOD_HAS_HAL_UART == 0`, `MOD_HAS_BUS == 0`, `MOD_HAS_HW == 0`, `MOD_HAS_TIME == 0`, `MOD_HAS_DEVICE == 0`, `MOD_HAS_IO == 0`, `MOD_HAS_SCHED == 0`, `MOD_HAS_SYNC == 0`, `MOD_HAS_IPC == 0`, `MOD_HAS_SWTIMER == 0`, `MOD_HAS_NOTIFY == 0`, or `MOD_HAS_ALLOC == 0`, headers compile as self-contained `static inline` pass-throughs or stubs without building unused archives. Note that *removable* means calls map cleanly down to a basic fallback without breaking callers—not that omitted modules still provide identical extra logic/state (any extra behavior the module supplied can instead be handled in the layer above/below by the system designer or omitted if unused).
- **Strict 1-to-1 / Minimal Stub Pass-Through Rule (for Stage 4+ & future modules):** When a module is omitted (`MOD_HAS_* == 0`), its header fallback MUST be strictly either a direct 1-to-1 pass-through to the adjacent lower layer (`Layer N -> Layer N-1`) or a minimal no-op / error-return stub (`0` / `-1`), NEVER duplicating subsystem math, loops, or policy inside `.h` headers. (Earlier headers containing inline fallback logic—`hal_timer.h`, `hal_uart.h`, `public/time.h`—are scheduled for a dedicated cleanup pass after Stage 4.5.)
- **Static & dynamic `.mod_init` registration (`include/common/module.h`):** `MOD_INIT_EARLY` (`.mod_init.1`), `MOD_INIT_DRIVER` (`.mod_init.2`), `MOD_INIT_SUBSYS` (`.mod_init.3`), and `MOD_INIT_APP` (`.mod_init.4`) drive static boot order and emit `.mod_meta` (`mod_module_desc_t`) in `DYNAMIC` builds.
- **Multi-language modules:** Modules across Layers 0–4 (outside `include/**/*.h` and `context.s`) can be written in C, C++20 (`-fno-exceptions -fno-rtti` + `concept` adapters), or `#![no_std]` Rust (`#[repr(C)]` + `staticlib` + `#[link_section = ".mod_init.*"]`). All `include/kernel/public/*.h` headers MUST include `#ifdef __cplusplus extern "C" { #endif` guards.

### Philosophy 2 — "Improve on Zephyr/Linux/FreeRTOS"
- **NO Kconfig / token-pasting macro soup:** Use declarative `.conf` files (`modos_autoconf.h`), plain C structs, `static inline` helpers, `MOD_FUNC_IMPL(contract_fn, impl_fn)` (`extern __typeof__(contract_fn) contract_fn __attribute__((alias(#impl_fn)))`), and `ops` vtables (`k_device_t`, `sched_ops_t`).
- **NO hardcoded upward ISR names or skip-layer coupling:** Layer 0 invokes downward-registered callbacks (`__arch_set_reschedule_cb` via `hal_set_reschedule_cb`, `hal_timer_init` tick callback) and retained weak hooks (`__arch_on_tick`, `__arch_on_syscall`), bridged through Layer 1 (`hal_on_tick`). Layer 0 and Layer 1 NEVER reference `tcb_t`, `current_tcb`, or `next_tcb`—hardware context switching operates solely on `arch_context_t` (`__arch_cur_ctx` / `__arch_next_ctx`) and `hal_context_t`. When `MOD_HAS_HAL_CPU == 0`, `kernel/time/time.c` binds `__arch_on_tick` via `MOD_FUNC_IMPL` directly without `#include "arch/*.h"`.
- **NO giant monolithic files with `#ifdef` spaghetti:** Put each module variant in its own directory/file selected by `.conf`.

### Philosophy 3 — "Only Add, Never Redesign"
- **Permanent, layer-pure contracts:** New architectures, SoCs, boards, schedulers, drivers, and OS personalities plug into existing `include/` contracts and CMake capability tokens (`PROVIDES` / `PROVIDES_EXCLUSIVE`) additively without mutating unrelated layers or leaking upper-layer types downward.

---

## 2. Strict Adjacent-Layer Dependency Matrix (Zero Upward & Zero Skip-Layer Includes)

Verify `#include` statements and staged `modos_inc/layer0`..`layer4` directories across all five layers:

- **`include/common/` (`config_check.h`, `module.h`) + `modos_autoconf.h`:** 100% layer-agnostic ABI/config contracts staged into `layer0`..`layer4`. `include/common/` MUST NEVER contain device, driver, console, or upper-layer structs (`config_check.h` depends ONLY on `modos_autoconf.h`).
1. **Layer 0 (`arch/`, `soc/`, `boards/`, `runtime/`):**
   - Strictly `STATIC`. Conditional `context.s` omitted when `MOD_KERNEL != "rtos"`.
   - Symmetrical contracts (`include/arch/*.h`, `include/soc/soc.h`, `include/board/board.h`) are staged into `layer0` and `layer1` ONLY.
   - May include **ONLY** freestanding standard headers (`<stdint.h>`, `<stddef.h>`, `<stdbool.h>`), `common/*.h`, `modos_autoconf.h`, and Layer 0 headers (`arch/*.h`, `soc/*.h`, `board/*.h`, `board_config.h`). **MUST NOT** include `hal/`, `kernel/`, `drivers/`, or `examples/`.
   - **MUST NOT** contain OS locking primitives (mutexes/semaphores), HAL bus registries, kernel/driver device symbols (`runtime/runtime.c` has zero `hal_bus` or `device` globals), or stateful OS tick / residual-cycle accumulators (`include/arch/timer.h` operates strictly in stateless hardware timer cycles).
2. **Layer 1 (`hal/` & `include/hal/`):**
   - Strictly `STATIC` (linked under `--whole-archive` so `MOD_INIT_EARLY` bus registrations are preserved).
   - Splits into **exclusive core system HALs** (`hal/cpu` [`PROVIDES_EXCLUSIVE HAL_CPU`], `hal/mem` [`PROVIDES_EXCLUSIVE HAL_MEM`], portable `hal/timer` [`PROVIDES_EXCLUSIVE HAL_TIMER`, written once across architectures using `__arch_timer_freq_hz()` / `ARCH_TIMER_MAX_CYCLES` and zero `libgcc` `__aeabi_uldivmod`]) and **multi-instance peripheral bus HALs** (`hal/uart`, `hal/i2c`, `hal/spi`, etc. [`PROVIDES HAL_<BUS> HAL_BUS`], registering named `hal_bus_dev_t` instances into `include/hal/hal_bus.h` via `MOD_INIT_EARLY`). Every `include/hal/*.h` header MUST document its exact `/* Capability: ... */` token at the top.
   - May include **ONLY** standard headers, `common/*.h`, `modos_autoconf.h`, Layer 0 headers (`arch/*.h`, `soc/*.h`, `board/*.h`, `board_config.h`, `soc_uart.h`), and `hal/*.h`. **MUST NOT** include `kernel/`, `drivers/`, or `examples/`.
3. **Layer 2 (`kernel/` & `include/kernel/`):**
   - Portable OS core (`boot_rtos/` & `boot_baremetal/` [`PROVIDES_EXCLUSIVE BOOT`], `bus/` [`PROVIDES_EXCLUSIVE BUS`], `time/` [`PROVIDES_EXCLUSIVE TIME`, notifying decoupled `k_time_register_listener()` listeners with zero direct `sched_tick()` calls], `sched_rr/` [`PROVIDES_EXCLUSIVE SCHED`], `device/` [`PROVIDES_EXCLUSIVE DEVICE`], `io/` [`PROVIDES_EXCLUSIVE IO`], `hw` [`os_mmio_t`, separating `os_hw_open_mmio()` from opt-in `os_hw_mmap_mmio()`], future `mm_*`, `alloc_*`, `vfs`, `hv`). `STATIC` by default (`ALLOW_DYNAMIC TRUE` opt-in).
   - `include/kernel/internal/*.h` is staged **ONLY** into `layer2` (100% private to `kernel/`).
   - May include **ONLY** standard headers, `common/*.h`, `modos_autoconf.h`, `hal/*.h`, `kernel/internal/*.h`, and `kernel/public/*.h`. **MUST NEVER** skip Layer 1 to include `arch/*.h`, `soc/*.h`, or `board/*.h`.
4. **Layer 3 (`drivers/`):**
   - Bus- and topology-agnostic device, bus, and filesystem drivers (`STATIC` or `DYNAMIC`, e.g., `drivers/console` [`PROVIDES CONSOLE`]), registering `k_driver_t` (`compatible` + `probe`) via `k_driver_register()` (`MOD_INIT_DRIVER(...)`) and matching order-independently against static board binding tables (`k_dev_bind_register()`) or runtime DTB enumerators—never hardcoding board bus names (such as `"uart0"`) in driver code (`grep -rn "uart" drivers/` must return zero matches).
   - Compiled **ONLY** with `common/*.h`, `modos_autoconf.h`, and `include/kernel/public/*.h` (`layer3`). **MUST NEVER** include `arch/`, `soc/`, `board/`, `hal/`, or `kernel/internal/`.
5. **Layer 4 (`examples/`, `apps/`, & `${CMAKE_BINARY_DIR}/sdk/`):**
   - User applications, microkernel services (`STATIC` or `DYNAMIC`), and the standalone out-of-tree Public SDK (`modos_sdk` -> `${CMAKE_BINARY_DIR}/sdk/`).
   - Compiled **ONLY** with `common/*.h`, `modos_autoconf.h`, and `include/kernel/public/*.h` (`modos_public_api` / `layer4`). Physically blocked from `arch/`, `soc/`, `board/`, `hal/`, and `kernel/internal/` (`${CMAKE_BINARY_DIR}/sdk/include/` MUST contain ONLY `common/`, `kernel/public/`, and `modos_autoconf.h`).

---

## 3. Build-Time & Hardware Safety Rules

- **Configure/Compile-Time Dependency & Privilege Guards (`cmake/modos_config.cmake` & `include/common/config_check.h`):**
  - Missing mandatory Layer 0 boot artifacts (`arch`, `soc`, `board`, `runtime`, `LINKER_SCRIPT`, `BOARD_CONFIG_H`) -> `FATAL_ERROR`
  - `MOD_KERNEL == "none"` combined with any Layer 2 kernel module -> `FATAL_ERROR`
  - `DYNAMIC` modules without `CONFIG_ENABLE_LOADER=ON` or with `MOD_KERNEL == "none"` -> `FATAL_ERROR`
  - `MOD_KERNEL == "rtos"` without a module declaring `PROVIDES SCHED`, or `PROVIDES SCHED` active when `MOD_KERNEL != "rtos"` -> `FATAL_ERROR`
  - `CONFIG_USERSPACE=ON` without `PROVIDES MM` (or `CONFIG_ENABLE_MPU`/`CONFIG_ENABLE_MMU`) + hardware `ARCH_HAS_MPU`/`ARCH_HAS_MMU` -> `FATAL_ERROR`
  - `CONFIG_ENABLE_MPU && CONFIG_ENABLE_MMU` -> `FATAL_ERROR` / `#error`
  - Zero Layer 4 app modules (`modos_add_*_app`) with `CONFIG_ENABLE_LOADER=OFF` -> `FATAL_ERROR`
  - `CONFIG_MAX_TASKS < 2` or non-power-of-2 `CONFIG_TASK_STACK_SIZE` -> `FATAL_ERROR` / `#error`
  - `CONFIG_TICKLESS_IDLE=ON` without a module declaring `TIME` -> `FATAL_ERROR`
- **Out-of-Tree Board Resolution & `MODOS_RUST_TARGET`:** `modos_define_board` MUST resolve `LINKER_SCRIPT`, `BOARD_CONFIG_H`, and `board.cmake` relative to `${CMAKE_CURRENT_SOURCE_DIR}`, and export `#define CONFIG_SYSCLK_HZ <Hz>ULL` into `modos_autoconf.h`. Compiling `.rs` sources MUST require `MODOS_RUST_TARGET` to be explicitly set by the active board `.conf` (never silently guessed).
- **Self-Contained Public Header Fallbacks & `extern "C"` Guards:** Every `include/kernel/public/*.h` header MUST include `extern "C"` guards for C++20 compatibility, and when its capability (`MOD_HAS_IO`, `MOD_HAS_TIME`, `MOD_HAS_SCHED`) is `0`, provide self-contained `static inline` fallbacks without referencing `kernel/internal/` or Layer 0/1 headers.
- **Single-Definition Rule for `MOD_FUNC_IMPL`:** Never place `MOD_FUNC_IMPL` (or any non-inline symbol definition) inside multi-included headers (such as `include/hal/hal_cpu.h`); emit `MOD_FUNC_IMPL(...)` strictly inside C/C++ implementation files using ISO-clean `__typeof__` (cross-TU C/C++ or Rust binds via `extern "C"` / `#[export_name = "..."]`).
- **Shared Cross-Translation-Unit State for Inline Pass-Throughs:** Never declare mutable `static` state inside headers for cross-TU handoff, never place device/driver structs inside `include/common/`, and keep Layer 0 `runtime/runtime.c` 100% free of HAL bus or kernel device symbols. Layer 1 `include/hal/hal_bus.h` (`__modos_hal_bus_head`) and Layer 2 `include/kernel/public/device.h` (`__modos_inline_dev_head` when `!MOD_HAS_DEVICE`) use intrusive linked lists (`next` pointer) rooted at a single `__attribute__((weak))` `.bss` head pointer.
- **`MOD_HAS_HAL_CPU == 0` Reschedule & Tick Binding:** When `MOD_HAS_HAL_CPU == 0 && MOD_HAS_SCHED == 1`, `include/hal/hal_cpu.h` routes `hal_context_set_cur()`, `hal_context_set_next()`, and `hal_set_reschedule_cb()` via `static inline` pass-throughs directly to `__arch_*` (with zero `tcb_t` exposure to Layer 0), while `kernel/time/time.c` binds `__arch_on_tick` via `MOD_FUNC_IMPL` with zero `#include "arch/*.h"` directives in `kernel/`.
- **Silicon-Accurate Register Access & ABI Alignment:** Poll hardware status flags (`UART_FR_TXFF_Msk`), keep `hal_context_t ctx;` (`arch_context_t` with `uintptr_t *sp;` at offset 0) at **offset 0** of `tcb_t`, reclaim the boot `MSP` (`_estack` aligned down to 8 bytes) in `__arch_start_first_task`, maintain 8-byte `AAPCS` stack alignment, keep `rr_sched_init()` idempotent across `.mod_init.4`, and standardize tick rate on `CONFIG_SYS_TICK_HZ`.

---

## 4. Code Quality & Verification Checklist (Run Before Completing Any Task)

1. **Comments:** Every new or modified C, C++, Rust, header, assembly, `.conf`, and CMake file includes clear, concise comments explaining layer boundaries, hardware register bitfields, rollover math, callback/alias bindings, and API contracts.
2. **Strict Adjacent-Layer Include Audit (Zero Matches Required):**
   - `grep -rnE '#include\s+"(hal|kernel|drivers|examples)/' arch/ soc/ boards/ runtime/ include/arch/ include/soc/ include/board/ include/common/`
   - `grep -rnE '#include\s+"(kernel|drivers|examples)/' hal/ include/hal/`
   - `grep -rnE '#include\s+"(arch|soc|board|drivers|examples)/' kernel/ include/kernel/`
   - `grep -rnE '#include\s+"(arch|soc|board|hal|kernel/internal)/' drivers/ examples/ include/kernel/public/`
3. **Standalone Public SDK & Capability (`PROVIDES` / `PROVIDES_EXCLUSIVE` / `MOD_HAS_*` / `MOD_COUNT_*`) Compliance:** Verify `${CMAKE_BINARY_DIR}/sdk/include/` contains ONLY `kernel/public/`, `common/`, and `modos_autoconf.h` (zero internal or hardware headers), verify zero filename-regex checks and zero hardcoded singleton lists in `cmake/`, verify duplicate `PROVIDES_EXCLUSIVE` tokens trigger `FATAL_ERROR` naming both conflicting modules, verify `MOD_HAS_*` pass-throughs (`MOD_HAL=none`, partial HAL, `MOD_HAS_BUS=0`, `MOD_HAS_TIME=0` with no hardcoded clock fallback, `MOD_HAS_DEVICE=0`, `MOD_HAS_IO=0`, `MOD_KERNEL=none`), verify zero device/bus symbols in `runtime/runtime.c` and `include/common/`, verify zero `tcb_t` / `current_tcb` / `next_tcb` / `on_reschedule` symbols or comments in Layer 0/1, verify `kernel/time` has zero `sched.h` / `sched_tick()` coupling, verify `MOD_HAS_HAL_CPU == 0 && MOD_HAS_SCHED == 1` compiles cleanly without `#include "arch/*.h"` in `kernel/` (`time.c` binds `__arch_on_tick`), and verify `extern "C"` guards on all `include/kernel/public/*.h`.
4. **Single-Definition `MOD_FUNC_IMPL` & Clean Compile:** Confirm zero `MOD_FUNC_IMPL` definitions appear in multi-included headers, and build with `-Wall -Wextra -ffreestanding -nostdlib -g -O0` with **zero compiler or linker warnings**, verifying `__typeof__`-checked `MOD_FUNC_IMPL` aliases and conditional `context.s`.
5. **Multi-Config QEMU Boot Verification (`qemu-system-arm -M lm3s6965evb -nographic -icount shift=3`):**
   - `configs/lm3s6965_rtos.conf` (`CONFIG_TICKLESS_IDLE=OFF` and `-DCONFIG_TICKLESS_IDLE=ON`, verifying reduced SysTick/WFI wakeups)
   - `configs/lm3s6965_baremetal.conf` (`OFF` and `-DCONFIG_TICKLESS_IDLE=ON`)
   - `configs/lm3s6965_raw.conf`
   - `rtos` without `kernel/time` (verifying calibrated `nop` delay fallback + `os_get_ticks()` returning `0`, plus internal `sched_rr` monotonic `fallback_ticks`)
   - partial HAL / `MOD_HAL=none` RTOS (including `-DCONFIG_TICKLESS_IDLE=ON` with `hal/timer` omitted) and `L0 + drivers + app`.
