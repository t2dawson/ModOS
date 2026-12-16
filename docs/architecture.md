# ModOS Architecture Guide

This document describes the converged 5-layer architecture of `ModOS`: how every layer hosts independently swappable and removable modules (`MOD_MODULE_<UPPER_NAME>=1`), how `static inline` pass-throughs eliminate unused-layer overhead, how the same 5-layer DAG scales across six OS paradigms, and how boot/ABI contracts support C, C++20, and `#![no_std]` Rust modules.

---

## 1. Unified Layer-Based Module Model (`LAYER 0`..`4`)

`ModOS` enforces a strict adjacent-layer directed acyclic graph (DAG) from silicon to applications. Lower layers **never** include headers from upper layers, and upper layers **never** skip intermediate layers (e.g., Layer 2 never includes Layer 0 `arch/` or `soc/`). Layer-agnostic contracts (`include/common/config_check.h`, `include/common/module.h`) and `modos_autoconf.h` are staged into every layer (`layer0`..`layer4`).

```text
Layer 4: Application (apps/*, examples/*, user services)        [modos_app]
   |  #include "kernel/public/*.h" ONLY (+ standalone build/sdk/ export)
   v
Layer 3: Device Drivers (drivers/console, ...)                  [modos_drivers]
   |  #include "kernel/public/{device,bus,hw,io,ipc,status,sync,task,time}.h" ONLY (NO hal/ or soc/)
   v
Layer 2: Kernel Core (kernel/: boot_*, bus, time, sched_*, ...) [modos_kernel]
   |  #include "hal/*.h", "kernel/internal/*.h", "kernel/public/*.h"
   v
Layer 1: Hardware Abstraction (hal/cpu, hal/uart, or inline)    [modos_hal]
   |  #include "hal/*.h" + Layer 0 arch/soc/board headers
   v
Layer 0: Silicon & BSP Startup (arch/, soc/, boards/, runtime/) [modos_arch]
```

Each layer supports multiple independent modules rather than monolithic per-layer blobs:
- **Layer 0 (BSP):** `arch/*` (`PROVIDES_EXCLUSIVE ARCH`), `soc/*` (`PROVIDES_EXCLUSIVE SOC`), `boards/*` (`PROVIDES_EXCLUSIVE BOARD`), `runtime/` (`PROVIDES_EXCLUSIVE RUNTIME`)
- **Layer 1 (HAL):**
  - *Exclusive core system HALs:* `hal/cpu` (`PROVIDES_EXCLUSIVE HAL_CPU`), `hal/mem` (`PROVIDES_EXCLUSIVE HAL_MEM`), and portable `hal/timer` (`PROVIDES_EXCLUSIVE HAL_TIMER` via `include/hal/hal_timer.h` — written once across architectures using `__arch_timer_freq_hz()` and `ARCH_TIMER_MAX_CYCLES`, owning tick↔cycle scaling, 24-bit clamping, and sub-tick residual drift carry-over).
  - *Multi-instance peripheral bus HALs:* `hal/uart` (`PROVIDES HAL_UART HAL_BUS`), plus future `hal/i2c`, `hal/spi`, `hal/can`, `hal/usb_cdc` (`PROVIDES HAL_I2C/HAL_SPI/... HAL_BUS`), all exposing one uniform `hal_bus_ops_t` interface (`include/hal/hal_bus.h`, registered during `MOD_INIT_EARLY` via `hal_bus_register()` and queried via `hal_bus_find()`) so Layer 2's generic bus router and Layer 3 drivers bind to `"uart0"`, `"i2c1"`, `"spi0"`, etc. without per-peripheral kernel wrappers.
- **Layer 2 (Kernel):** `kernel/boot_rtos` / `kernel/boot_baremetal` (`PROVIDES_EXCLUSIVE BOOT`), `kernel/bus` (`PROVIDES_EXCLUSIVE BUS`, routing `os_bus_*` handles to Layer 1 `hal_bus_dev_t`), `kernel/time` (`PROVIDES_EXCLUSIVE TIME`, notifying decoupled `k_time_register_listener()` callbacks, consulting `k_time_register_wake_probe()` during tickless WFI sleep, exposing `os_uptime_ns()`/`os_uptime_ms()`, and orchestrating `k_time_tickless_sleep()` / `k_time_advance()`), `kernel/sched_rr` / `kernel/sched_prio` (`PROVIDES_EXCLUSIVE SCHED`, exposing 3-state `sched_next_wake_tick()` for tickless idle and wait-queue block/unblock primitives), `kernel/sync` (`PROVIDES_EXCLUSIVE SYNC`: `k_spinlock_t`, `k_sem_t`, `k_mutex_t` with priority inheritance), `kernel/ipc` (`PROVIDES_EXCLUSIVE IPC`: fixed-size `k_msgq_t` with `k_msgq_overwrite*()` and `k_msgq_peek*()`), `kernel/swtimer_daemon` / `kernel/swtimer_isr` (`PROVIDES_EXCLUSIVE SWTIMER`: opaque `k_timer_t` software timers), `kernel/notify` (`PROVIDES_EXCLUSIVE NOTIFY`: indexed direct-to-task notifications), `kernel/device` (`PROVIDES_EXCLUSIVE DEVICE`), `kernel/io` (`PROVIDES_EXCLUSIVE IO`, with early `hal_uart` fallback), plus future `kernel/hw` (`os_mmio_t`), `kernel/mm_sv39`, `kernel/vfs`, `kernel/hv`, `kernel/alloc`
- **Layer 3 (Drivers):** Bus- and topology-agnostic drivers (`drivers/console` [`PROVIDES CONSOLE`], future `drivers/i2c_sensor`, `drivers/virtio_blk`) registering `k_driver_t` (`compatible` + `probe`) via `k_driver_register()` (`include/kernel/public/device.h`). Declarative `.conf` board bindings (`modos_bind_device()`, generating `board_devices.c`) and future runtime DTB bus enumerators feed the exact same `os_dev_bind_t` contract so drivers never hardcode bus names like `"uart0"` (`os_dev_bind_t` `"modos,console"` -> `drivers/console` `probe()` -> `os_bus_open(bind->bus_name)` -> `kernel/bus` -> `hal/uart` `"uart0"`).
- **Layer 4 (Apps & Public SDK):** `apps/*` / `examples/*`, plus the standalone out-of-tree SDK exported to `${CMAKE_BINARY_DIR}/sdk/` (`modos_sdk` target: `sdk/include/kernel/public/*.h`, `sdk/include/common/*.h`, `sdk/include/modos_autoconf.h`, and `sdk/lib/libmodos_public_api.a`).

Users can invent and plug in new source modules (`.c`, `.cpp`, `.rs`, `.s`) or pre-compiled binary drops (`.a` static archives, `.elf`/`.so` dynamic payloads) in any layer via unified `modos_define_*` / `modos_add_module()` helpers and declarative `.conf` files **without editing core CMake scripts**. Modules declare explicit `PROVIDES <CAP>` (shared/additive), `PROVIDES_EXCLUSIVE <CAP>` (singleton, failing fast at configure time if two modules claim the same token, with zero hardcoded CMake singleton lists), and `REQUIRES <CAP...>` (configure-time dependency validation). `cmake/modos_config.cmake` emits `#define MOD_HAS_<CAP> 1|0` and `#define MOD_COUNT_<CAP> <N>` alongside `#define MOD_MODULE_<UPPER_NAME> 1` and `#define CONFIG_SYSCLK_HZ <Hz>ULL` in `${CMAKE_BINARY_DIR}/modos_inc/modos_autoconf.h`, and each contract header documents its governing capability token (`/* Capability: PROVIDES_EXCLUSIVE ... */`).

### Compile-Time Include Isolation (`modos_inc/layer0`..`layer4`)

`cmake/modos_module.cmake` stages isolated per-layer symlink trees under `${CMAKE_BINARY_DIR}/modos_inc/layer0` .. `layer4` alongside pure zero-dependency `common/` (`include/common/config_check.h`, `include/common/module.h`—never containing device or driver structs) and `modos_autoconf.h`:
- `layer0`: `common/`, `arch/`, `soc/` (`include/soc/soc.h`), `board/` (`include/board/board.h`) (+ active Layer 0 `arch`/`soc`/`board` dirs)
- `layer1`: `common/`, `arch/`, `soc/`, `board/`, `hal/` (+ active Layer 0 `arch`/`soc`/`board` dirs)
- `layer2`: `common/`, `hal/`, `kernel/internal/`, `kernel/public/` (physically blocks `arch/`, `soc/`, and `board/`)
- `layer3`: `common/`, `kernel/public/` ONLY (physically blocks `arch/`, `soc/`, `board/`, `hal/`, and `kernel/internal/`)
- `layer4`: `common/`, `kernel/public/` ONLY (physically blocks `arch/`, `soc/`, `board/`, `hal/`, and `kernel/internal/`)
- `${CMAKE_BINARY_DIR}/sdk/include`: standalone out-of-tree SDK export containing ONLY `common/*.h`, `kernel/public/*.h`, and `modos_autoconf.h` (plus `sdk/lib/libmodos_public_api.a`).

---

## 2. Irreducible Layer 0 vs. Full Removability

In `ModOS`, **"Everything is a module"** means only the canonical `include/` C interface contracts (`common/`, `arch/`, `soc/`, `board/`, `hal/`, `kernel/`) and the **irreducible Layer 0 BSP boot chain** (`arch/`, `soc/`, `boards/`, `runtime/`) are permanent:

1. **`arch/` (`PROVIDES_EXCLUSIVE ARCH`):** Provides target ISA compiler/linker flags (`CPU_FLAGS`), vector/reset entry (`startup.c`), weak arch-to-kernel hooks (`include/arch/irq.h`), stateless cycle-level timer primitives (`include/arch/timer.h`: `__arch_timer_freq_hz()`, `ARCH_TIMER_MAX_CYCLES`, `__arch_timer_start/resume/oneshot/stop_and_elapsed`), and conditional `context.s`.
2. **`soc/` (`PROVIDES_EXCLUSIVE SOC`):** Provides chip MMIO register maps, stateless peripheral primitives, and optional early chip init (`void __soc_init(void);` in `include/soc/soc.h`).
3. **`boards/` (`PROVIDES_EXCLUSIVE BOARD`):** Defines physical Flash/RAM regions (`linker.ld`), board defaults (`board.cmake`), and validated timing constants (`board_config.h` + `include/board/board.h`, exporting `#define CONFIG_SYSCLK_HZ <Hz>ULL`).
4. **`runtime/` (`PROVIDES_EXCLUSIVE RUNTIME`):** Top-level language-agnostic runtime (`runtime/runtime.c`) that copies `.data` (`_sidata` -> `_sdata.._edata`), zeroes `.bss` (`_sbss.._ebss`), invokes optional `__soc_early_init()` / `__board_early_init()`, runs `.mod_init.1`..`.4`, and hands off `boot_args_t` to weak `os_boot_entry(args)` (or weak `main()` directly when `MOD_KERNEL=none`)—with zero knowledge of Layer 1 HAL buses or Layer 2/3 kernel devices. All canonical linker symbols live in `include/arch/runtime.h`.
   - *Why `runtime/` stays separate from `Reset_Handler`:* Decoupling `runtime/` from the hardware reset vector allows future **non-XIP RAM-loaded targets** (where a bootloader or ELF loader loads the image directly into RAM before jumping to `runtime`) to reuse the exact same runtime setup. `runtime/` itself may be written in Assembly, C, C++20, or `#![no_std]` Rust.

### Combinatorial Matrix of Removable Modules

Every implementation module above the irreducible boot chain is independently swappable **and removable**:

| Module | Option / Granularity | When Enabled | When Removed (`none` / omitted) |
| :--- | :--- | :--- | :--- |
| **Context Switch** | `context.s` | Built into `modos_arch` for task switching | Omitted in `MOD_KERNEL=none` and `baremetal` |
| **Granular HAL** | `hal/cpu`, `hal/mem`, `hal/timer` (`PROVIDES_EXCLUSIVE`); `hal/uart`, `hal/i2c`, `hal/spi` (`PROVIDES` + `hal_bus.h`) | Builds active HAL units and registers peripheral buses (`"uart0"`, etc.) via `MOD_INIT_EARLY` | Omitting any HAL unit (`MOD_HAS_HAL_* == 0`) turns its `include/hal/*.h` contract into zero-overhead `static inline` pass-throughs to `__arch_*` / `__soc_*` |
| **Kernel** | `MOD_KERNEL` | `rtos` or `baremetal` builds `libmodos_kernel.a` | `MOD_KERNEL=none`: `runtime` runs `.mod_init` and `device.h` / `io.h` bind via `static inline` so `Layer 0 + drivers + app` runs with zero kernel or HAL |
| **Scheduler** | `MOD_SCHEDULER` | `rr`, `composite`, or custom `MOD_SCHEDULER_SRC` | `MOD_SCHEDULER=none`: valid in `baremetal` and `none` |
| **Memory Mgmt** | `MOD_MM` | `mpu` or `mmu` (`Sv39`) enforcement | `MOD_MM=none`: `hal_mem_init()` / `hal_mem_switch()` expand to `static inline` no-ops |
| **Allocator** | `MOD_ALLOC` | Page/slab/heap via `include/kernel/internal/alloc.h` | `MOD_ALLOC=none`: static compile-time pools only (`static inline` no-ops) |
| **Drivers** | `MOD_DRIVER_SRCS` | Builds `libmodos_drivers.a` auto-registered in `.mod_init.2` | `MOD_DRIVER_SRCS=""`: omitted; `os_puts()` falls back to HAL/SoC serial |
| **Application** | `MOD_APP_DIR` | Builds `libmodos_app.a` against `modos_public_api` | `MOD_APP_DIR=""`: valid when `CONFIG_ENABLE_LOADER=ON` |
| **Loader** | `CONFIG_ENABLE_LOADER` | Dynamic ELF/app loader in Layer 2 | `OFF`: static firmware image with linked `modos_app` |

### Zero-Overhead Header Contract Pass-Throughs & Removability Semantics

**What "removable" means in `ModOS`:** Removable does **not** mean "everything still behaves identically when the module is removed"—if it did, the module would serve no purpose. Rather, removing a module guarantees that calls against its permanent `include/` contract compile cleanly against a minimal baseline fallback (or no-op stub), while any extra policy or state that module provided (for instance, `hal/timer`'s sub-tick residual drift accumulator) can be omitted altogether if unused or handled cleanly by the layer above or below. Going forward (Stage 4+ and new modules), omitted-module header fallbacks follow one strict rule: either a pure 1-to-1 pass-through (`Layer N -> Layer N-1`) or a minimal no-op/error stub—never subsystem policy or math inside headers.

When a module or sub-module is disabled (`MOD_HAL=none`, `hal/uart` or `hal/timer` omitted, `MOD_KERNEL=none`, `MOD_MM=none`, or `MOD_ALLOC=none`), the canonical `include/` header switches to `static inline` pass-throughs:
- **Stateless HAL forwarding:** With `hal/timer` omitted (`MOD_HAS_HAL_TIMER == 0`), `include/hal/hal_timer.h` maps calls directly to Layer 0's stateless cycle primitives (`__arch_timer_*`) without residual-cycle tracking; with `hal/uart` omitted (`MOD_HAS_HAL_UART == 0`), `include/hal/hal_uart.h` forwards `hal_uart_putc(c)` to `__soc_uart_putc(c)` and implements `hal_uart_puts(s)` inline without building an archive.
- **Kernel-less direct bindings (`MOD_KERNEL=none`):** `include/kernel/public/device.h` uses an intrusive singly linked list (`struct k_device *next` + weak `__modos_inline_dev_head`) and `include/kernel/public/io.h` dispatches inline via `k_dev_find("console")` -> `dev->ops->write(...)` so `Layer 0 + drivers + app` compiles with zero kernel or HAL libraries and zero device symbols in `runtime.c`.
- **Generic Bus Routing & Capability-Checked MMIO (`bus.h` & `hw.h`):** `include/kernel/public/bus.h` (`kernel/bus/`) caches `hal_bus_dev_t *` pointers behind `os_bus_t` handles for O(1) runtime I/O, while `include/kernel/public/hw.h` (`os_mmio_t`) strictly separates `os_hw_open_mmio()` + bounds-checked `os_mmio_read32()`/`os_mmio_write32()` from explicit opt-in `os_hw_mmap_mmio()`.

---

## 3. Three Execution Tiers & Configurable OS Spectrum

`ModOS` supports three execution tiers:
1. **`MOD_KERNEL=rtos`:** Full kernel boot (`kernel/boot_rtos/`) + pluggable scheduler (`kernel/sched_rr/`, etc.) + conditional `context.s` + optional `mm`/`alloc`/`userspace`/`loader`.
2. **`MOD_KERNEL=baremetal`:** Kernel services (`kernel/device/`, `kernel/io/`, optional `mm`/`alloc`) with `kernel/boot_baremetal/` invoking `main()` -> `hal_cpu_idle()`, without a scheduler or `context.s`.
3. **`MOD_KERNEL=none`:** Irreducible Layer 0 + `runtime` `.mod_init` + direct `main()`. Zero kernel, zero scheduler, and zero HAL libraries (when HAL modules are omitted).

The **exact same 5-layer bottom-up DAG** scales across six OS paradigms without adding extra vertical layers:

| Paradigm | Configuration Shape | How the 5-Layer DAG Maps |
| :--- | :--- | :--- |
| **1. Bare-Metal Firmware** | `MOD_KERNEL=none`, `MOD_HAL=none` | Single execution context; `runtime` runs `.mod_init` and calls `main()` with `static inline` pass-throughs. |
| **2. Unikernel** | `MOD_KERNEL=rtos` or `baremetal`, `MOD_MM=none`, `CONFIG_USERSPACE=OFF` | Single address space, direct function calls across `include/kernel/public/*.h`, dead code stripped by linker. |
| **3. Preemptive RTOS** | `MOD_KERNEL=rtos`, `MOD_SCHEDULER=rr` (or `composite`) | `boot_rtos` + pluggable scheduler + deterministic `PendSV`/trap context switch in Layer 0/1. |
| **4. Full Monolithic OS** | `MOD_KERNEL=rtos`, `MOD_MM=mm_sv39`, `VFS`, `CONFIG_ENABLE_LOADER=ON` | Layer 2 hosts `Sv39` MMU, `VFS`, and ELF `loader`; Layer 3 runs in-kernel drivers; Layer 4 runs isolated user ELFs. |
| **5. Microkernel** | `MOD_KERNEL=rtos`, `CONFIG_USERSPACE=ON`, `SVC`/`ecall` IPC | `SVC`/`ecall` transport sits behind `include/kernel/public/*.h`; drivers and services run unprivileged in Layer 4 over IPC. |
| **6. Host Hypervisor & Guest VM** | Host: `EL2`/`H-ext`/`VT-x` (L0/1) + `kernel/hv/` (L2); Guest: additive `soc/`/`board/`/`drivers/` | Host schedules `vCPU`s in Layer 2 `kernel/hv/` with `virtio-*` backends in Layer 3/4. Guest VMs (full, hardware-assisted, or paravirtualized) swap only `soc/`/`board/`/`drivers/` with zero edits to `kernel/` or `app/`. |

---

## 4. Boot Sequence & Dynamic Module Lifecycle

`ModOS` executes a deterministic startup sequence:

```text
Reset_Handler (passes boot_args_t *args; NULL on Cortex-M3)
  -> runtime (.data copy from _sidata, .bss zero)
  -> .mod_init.1 (MOD_INIT_EARLY)
  -> .mod_init.2 (MOD_INIT_DRIVER)
  -> .mod_init.3 (MOD_INIT_SUBSYS)
  -> .mod_init.4 (MOD_INIT_APP)
  -> os_boot_entry(args) [rtos: hal/sched init -> main() -> sched_start();
                          baremetal: hal init -> main() -> hal_cpu_idle() loop]
     OR direct main() [when MOD_KERNEL=none and os_boot_entry is NULL]
```

### Static vs. Dynamic Module Registration (`.mod_init.*` vs. `.mod_meta`)

Identical module source code works in both monolithic static images and dynamically loaded `.elf` modules:
- **Static build (`STATIC`):** `MOD_INIT_DRIVER(fn)` and `MOD_INIT_SUBSYS(fn)` place function pointers into `.mod_init.1`..`.mod_init.4`, sorted by `boards/<board>/linker.ld` (`KEEP(*(SORT(.mod_init.*)))`) and linked with `-Wl,--whole-archive`.
- **Dynamic build (`DYNAMIC` `.elf`):** The same `MOD_INIT_*` macros emit `.mod_meta` (`mod_module_desc_t`) descriptors containing entry/exit metadata and dependency tags so the Layer 2 ELF loader can load, resolve, and initialize modules at runtime without modifying driver or subsystem code.

---

## 5. Future-Proofing ABI Contracts

The permanent contracts in `include/` lock in key ABI invariants before Stage 2+ features land:

- **`arch_context_t`, `hal_context_t`, & `tcb_t` Layout (`include/arch/context.h`, `include/hal/hal_cpu.h`, `include/kernel/internal/sched.h`):**
  - `arch_context_t` (`include/arch/context.h`) owns the CPU-level execution context: `uintptr_t *sp;` at **offset 0** (plus `ksp` and `priv_mode` when `CONFIG_USERSPACE` is enabled). Layer 0 assembly (`PendSV_Handler`, `__arch_start_first_task`) operates strictly on `__arch_cur_ctx` and `__arch_next_ctx`, and `__arch_start_first_task` resets `MSP` to 8-byte-aligned `_estack` so boot call-stack RAM is reclaimed for exception handling before launching Thread mode on `PSP`.
  - `hal_context_t` (`include/hal/hal_cpu.h`) mirrors the ABI layout of `arch_context_t` (checked via `_Static_assert` in `hal/cpu/hal_cpu.c`), so Layer 2 never needs `arch/*.h`.
  - `hal_context_t ctx;` is pinned at **offset 0** of `tcb_t` (`_Static_assert(offsetof(tcb_t, ctx) == 0)`), allowing `&task->ctx` to double cleanly as the `hal_context_t *` / `arch_context_t *` passed down via `hal_context_set_cur()` / `hal_context_set_next()`.
  - `mem_domain_t mem;` carries stack bounds (`stack_base`, `stack_size`) or MMU roots (`page_table_root`).
  - Opaque `uintptr_t sched_priv;` lets pluggable schedulers attach per-task policy state without altering `tcb_t`.
- **Architecture-Width Types & Stage 2–4.5 Time, Task, Sync, IPC, Timer & Notify Contracts:**
  - Uses `uintptr_t`, `size_t`, configurable `mod_tick_t` / signed `mod_s_tick_t` (`uint32_t`/`int32_t` by default, or `uint64_t`/`int64_t` via `CONFIG_64BIT_TICKS`), and `MOD_MAX_SLEEP_TICKS` for rollover-safe two's-complement tick deltas `(mod_s_tick_t)(now - target) >= 0`.
  - `kernel/time` implements `__arch_on_tick()`, `os_get_ticks()`, `os_uptime_ns()`, `os_uptime_ms()`, `k_time_advance()`, `k_time_tickless_sleep()`, `k_time_register_wake_probe()` (so tickless WFI sleep honors active kernel wake deadlines without coupling `kernel/time` to timer/scheduler headers), and chunked `os_sleep_ms()` (calling `sched_sleep_until()` in `rtos` mode or `k_time_tickless_sleep()` / `hal_cpu_idle()` WFI loops in `baremetal` mode). `kernel/sched_rr` and `kernel/sched_prio` register their selection callback downward via `hal_set_reschedule_cb()` -> `__arch_set_reschedule_cb()` and implement `sched_tick(now)`, `sched_sleep_until()`, `sched_next_wake_tick()` (`SCHED_WAIT_IMMEDIATE` / `SCHED_WAIT_DEADLINE` / `SCHED_WAIT_INDEFINITE`), `sched_yield()` / `os_task_yield()`, `sched_pick_next()`, wait-queue blocking (`sched_block_current()`, `sched_unblock_one()`, `sched_unblock_all()`), and `os_task_get_prio()` (validated in `sched_rr` to return `0` for `OS_TASK_SELF`/active slots and `OS_EINVAL` for invalid IDs) via `hal_trigger_reschedule()` + `PendSV_Handler` -> `__arch_reschedule_cb()`.
  - **Wait-queue & priority contracts:** Public Layer 3/4 structs (`k_sem_t`, `k_mutex_t`, `k_msgq_t`) embed opaque `os_waitq_storage_t` (`include/kernel/public/status.h`), overlaid inside Layer 2 by `k_wait_queue_t` in `include/kernel/internal/sched.h` (`_Static_assert` verified for matching size and alignment, keeping `head`/`tail` pointers and `tcb_t` private to Layer 2). `kernel/sched_prio` schedules `CONFIG_MAX_PRIORITIES` (`1..32`, default `32`) in O(1) via a 32-bit `ready_bitmap` and supports dynamic priority inheritance boosts via `sched_set_prio_boost()` (with `CONFIG_IDLE_STACK_SIZE=512` accommodating `-O0` tickless idle and priority timeout PI de-boost callbacks).
  - **Sync, IPC & ISR context detection:** `include/hal/hal_cpu.h` provides `hal_cpu_in_irq()` (inline pass-through to `__arch_in_isr()` when `MOD_HAS_HAL_CPU == 0`) so `kernel/sync` (`k_spinlock_t`, `k_sem_t`, `k_mutex_t` with transitive priority inheritance) and `kernel/ipc` (`k_msgq_t`, including capacity-1 `k_msgq_overwrite*()` mailbox updates and non-destructive `k_msgq_peek*()` with zero-steal peeker+receiver handoff) reject ISR callers with `OS_EPERM` on blocking task APIs while exposing dedicated `*_from_isr()` entry points.
  - **Opaque Software Timers & Direct-to-Task Notifications (`swtimer.h` & `notify.h`):** `include/kernel/public/swtimer.h` defines an opaque 64-byte / 8-byte-aligned `k_timer_t` and a unified task/ISR nanosecond-canonical API (`k_timer_start_ns()`, `k_timer_remaining_ns()`, plus `static inline` `*_us` / `*_ms` helpers using libgcc-free 64-by-32 division), allowing `kernel/swtimer_daemon` (daemon task at `CONFIG_SWTIMER_TASK_PRIO` fed by a bounded `CONFIG_SWTIMER_QUEUE_LEN` ring, `REQUIRES SCHED TIME`) and `kernel/swtimer_isr` (direct-ISR tick listener + `k_time_register_wake_probe()`, `REQUIRES TIME`, usable in both baremetal and RTOS) to be swapped cleanly. `include/kernel/public/notify.h` (`kernel/notify`, `REQUIRES SCHED`) stores per-task notification slots (`CONFIG_TASK_NOTIFY_COUNT`) privately in Layer 2 backed by `os_waitq_storage_t` without modifying `tcb_t` or `kernel/internal/sched.h`.
  - When `CONFIG_TICKLESS_IDLE=ON`, `idle_task()` (RTOS) and `os_sleep_ms()` (baremetal) reprogram `hal/timer` into drift-free oneshot sleep (`hal_timer_enter_tickless()` -> `hal_cpu_idle()` -> `hal_timer_exit_tickless()`), skipping redundant periodic ticks while preserving `MOD_HAS_HAL_TIMER == 0` pass-through compatibility.
- **Downward Context Callbacks, Weak Hooks, & Early Boot Forwarding:**
  - Context switching flows strictly downward (`Layer 2 -> Layer 1 -> Layer 0`): the scheduler calls `hal_set_reschedule_cb()`, `hal_context_set_cur()`, and `hal_context_set_next()`, keeping Layer 0/1 completely unaware of `tcb_t`.
  - Standardized weak hooks (`__arch_on_tick`, `__arch_on_syscall`) remain for fixed interrupt/trap dispatch while keeping Layer 0 decoupled from Layer 2 policies.
  - `boot_args_t` (`include/arch/runtime.h`) forwards early bootloader/hypervisor registers (e.g., DTB address or hypervisor boot arguments) from `Reset_Handler` -> `runtime` -> `os_boot_entry(args)`.

---

## 6. Multi-Language Module Support (C, C++20, Rust)

Only the canonical `include/**/*.h` C interface headers and low-level CPU context-switch assembly (`context.s`) have fixed language requirements. Every other module across Layers 0–4 can be written in:
- **C:** Freestanding C (`-ffreestanding -nostdlib`) directly implementing `include/` contracts.
- **C++20:** Compiled with `-fno-exceptions -fno-rtti`, using optional `include/cpp/*.hpp` `concept` adapters to verify contracts at compile time before exporting `extern "C"` symbols via `modos_add_module()`.
- **`#![no_std]` Rust:** Compiled as a `staticlib` (`#[repr(C)]` structs, `#[export_name = "..."]`, `#[link_section = ".mod_init.*"]`), with optional `include/rust/` / `bindgen` trait adapters via `modos_add_module()`.

---

## 7. Overall Milestones & Incremental Implementation Stages

`ModOS` separates **Overall Milestones** (end-to-end system capabilities) from **Incremental Implementation Stages** (scoped module/contract deliverables). Every feature added across milestones remains independently **swappable and removable** under the same 5-layer DAG rules.

### Overall Milestones

| Milestone | Goal | Key Capabilities |
| :--- | :--- | :--- |
| **Milestone 1** | **Full FreeRTOS Parity (ARM Cortex-M3)** | Priority-preemptive & round-robin scheduling, dynamic/optional heap & page allocation (`kernel/alloc/`), synchronization (`k_sem_t`, `k_mutex_t` w/ priority inheritance), queues/IPC, software timers, IRQ-safe primitives, tickless idle, and hardware MPU + `SVC` privilege isolation (`CONFIG_USERSPACE=ON`)—all modular and removable. |
| **Milestone 2** | **FreeRTOS Parity on RISC-V** | Port Layer 0 (`arch/riscv*`, `soc/riscv*`, PMP isolation) and run all Milestone 1 Layer 1–4 FreeRTOS-class capabilities across RISC-V without touching `kernel/` contracts. |
| **Milestone 3** | **FreeRTOS Parity on ARM64 (`AArch64`)** | Port Layer 0 (`arch/aarch64`, GIC, ARM generic timer, EL0/EL1 boundary) and prove 64-bit portability across Layers 1–4. |
| **Milestone 4** | **Kernel Booted to Terminal** | Interrupt/RX-driven serial TTY, interactive shell (`apps/shell/`), and basic terminal commands (`help`, `ps`, `uptime`, `free`, `cat`, `ls`, etc.). |
| **Milestone 5** | **Complete Headless OS** | Virtual memory (`Sv39` / `AArch64` MMU), VFS + block/filesystem drivers (`kernel/vfs/`, `drivers/block/`, `drivers/fs/`), dynamic ELF loader (`kernel/loader/`, `rootfs/`), `libs/libc/`, and isolated user processes/services. |
| **Milestone 6** | **Multi-Core / Multi-Hardware-Thread (SMP)** | Per-CPU contexts (`__arch_cur_ctx[cpu]`), `k_spinlock_t`, IPI reschedule triggers, secondary-core bring-up, and SMP-aware scheduling. |
| **Milestone 7+** | **Accelerator Offloading, GUI, & Beyond** | Heterogeneous accelerator offloading (DSP, GPU, NPU via `hal_bus_ops_t` / DMA / `k_device_ops_t` + `mmap`), display compositor & GUI, and Type-1/2 host hypervisor (`kernel/hv/`). |

### Incremental Stage-to-Milestone Mapping

| Stage | Scope | Status / Target Milestone |
| :--- | :--- | :--- |
| **Stage 1–2** | 5-layer DAG, `boot_rtos`/`baremetal`/`none`, `.conf` + `PROVIDES_EXCLUSIVE`, timekeeping (`os_sleep_ms`), bus/device/driver matching, public SDK export | **Done** (foundation for Milestone 1) |
| **Stage 3** | Stateless Layer 0 `timer.h`, `hal/timer`, `k_time_tickless_sleep()`, `sched_next_wake_tick()`, `CONFIG_TICKLESS_IDLE`, downward context callbacks | **Done** (Milestone 1) |
| **Stage 4** | Sync (`k_sem_t`, `k_mutex_t` w/ PI, `k_spinlock_t`), fixed-size message queues/IPC (`k_msgq_t`), O(1) priority scheduler (`sched_prio`), `*_from_isr()` paths (`hal_cpu_in_irq()`) | **Done** (Milestone 1) |
| **Stage 4.5** | Software timers (`swtimer_daemon` / `swtimer_isr` behind opaque `k_timer_t` & `ns` APIs), direct-to-task notifications (`kernel/notify`), 1-slot queue overwrite/peek (`k_msgq_overwrite*`/`k_msgq_peek*`), `os_uptime_ns`/`os_uptime_ms` + `k_time_register_wake_probe()`, declarative `REQUIRES <CAP...>` guards, & `MOD_HAS_*` minimal stubs | **Done** (Milestone 1) |
| **Stage 5** | MPU (`hal_mem_mpu.c`), `CONFIG_USERSPACE=ON`, `SVC`/`ecall` syscall trap (`libmodos_syscall.a`), MMIO capability policy (`kernel/hw`) | **Next** (Milestone 1) |
| **Stage 6** | Heap & page allocator (`kernel/alloc/`, completing Milestone 1 FreeRTOS parity) -> RISC-V & ARM64 BSP bring-up + MMU (`Sv39` / `AArch64`) | Milestone 1 (`alloc`), Milestones 2, 3 & 5 |
| **Stage 7** | Virtual File System (`kernel/vfs/`), block drivers, and filesystems (`drivers/fs/`) | Milestones 4 & 5 |
| **Stage 8** | Dynamic ELF loader (`kernel/loader/`, `rootfs/modules/`, `rootfs/bin/`) | Milestone 5 |
| **Stage 9** | `libs/libc/` (`<stdio.h>`, `<unistd.h>`, `<stdlib.h>`) & interactive terminal shell (`apps/shell/`) | Milestones 4 & 5 |
| **Stage 10+** | SMP multi-core bring-up, Type-1/2 hypervisor (`kernel/hv/`), DSP/GPU/NPU offloading, & GUI | Milestones 6 & 7+ |
