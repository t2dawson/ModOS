# Modules & Configuration Reference

`ModOS` replaces Kconfig and `#ifdef` macro soup with a **declarative, composable CMake `.conf` system**, append-only module selection (`modos_add_module`), hardware capability flags, and strict configure/compile-time validation.

---

## 1. Declarative, Composable `.conf` Workflow

Instead of editing core `CMakeLists.txt` files, you select a complete board + OS profile using `-DMOD_CONFIG=<path>`:

```bash
cmake -B build -DMOD_CONFIG=configs/lm3s6965_rtos.conf
cmake --build build
```

### `configs/` Directory Layout

```text
configs/
├── boards/                 # Hardware presets (CPU_FLAGS, ARCH_HAS_*, SOC_HAS_*, Layer 0)
│   └── lm3s6965evb.conf
├── profiles/               # OS personality presets (rtos_rr, rtos_prio, baremetal)
│   ├── rtos_rr.conf
│   ├── rtos_prio.conf
│   └── baremetal.conf
├── lm3s6965_rtos.conf                 # Top-level master .conf composing board + profile + HAL + driver + app
├── lm3s6965_rtos_prio.conf            # O(1) priority RTOS + sync/IPC test suite & Stage 4 IRQ probe
├── lm3s6965_rtos_stage4_5.conf        # Priority RTOS + swtimer_daemon, notify, IPC overwrite/peek & Stage 4.5 probe
├── lm3s6965_rtos_rr_swtimer_isr.conf  # Round-robin RTOS + direct-ISR swtimer_isr, notify & Stage 4.5 probe
├── lm3s6965_baremetal_swtimer_isr.conf # Bare-metal kernel services + direct-ISR swtimer_isr & Stage 4.5 probe
├── lm3s6965_baremetal.conf
└── lm3s6965_raw.conf
```

### Composition, Defaults, Precedence & `modos_autoconf.h`

- **`modos_include(<relative_path>)`:** Composes reusable `.conf` fragments relative to the repository root (e.g., a board `.conf` plus a profile `.conf`).
- **`modos_set_default(<var> <val>)`:** Used inside optional module `default.conf` files so a module supplies sensible defaults without overwriting user choices.
- **Override precedence (highest to lowest):**
  1. CLI `-D` flags (`-DCONFIG_SYS_TICK_HZ=200`, `-DCONFIG_64BIT_TICKS=ON`)
  2. Top-level `.conf` (`-DMOD_CONFIG=...`) and included fragments
  3. Module `default.conf` (`modos_set_default(...)`) and opt-in `"none"` defaults (`MOD_MM=none`, `MOD_ALLOC=none`, `MOD_SCHEDULER=none`)
- **Auto-generated `modos_autoconf.h`:** At configure time, CMake writes `${CMAKE_BINARY_DIR}/modos_inc/modos_autoconf.h` with every resolved `CONFIG_*` (including `#define CONFIG_SYSCLK_HZ <Hz>ULL`), `ARCH_HAS_*`, `SOC_HAS_*`, `MOD_HAS_<CAP>` (`1` or `0`), `MOD_COUNT_<CAP>` (`<N>`), and `MOD_MODULE_<UPPER_NAME>=1` flag for every active module. `modos_define_module()` automatically injects `-include ${CMAKE_BINARY_DIR}/modos_inc/modos_autoconf.h` for all in-tree and out-of-tree CMake C/C++20 modules, and `modos_sdk` copies it to `build/sdk/include/modos_autoconf.h` for standalone `-Ibuild/sdk/include` builds.

Example master `.conf`:

```cmake
# configs/lm3s6965_rtos.conf
modos_include(configs/boards/lm3s6965evb.conf)
modos_include(configs/profiles/rtos_rr.conf)

modos_add_hal(hal/cpu)
modos_add_hal(hal/mem)
modos_add_hal(hal/timer)
modos_add_hal(hal/uart)

modos_add_static_driver(drivers/console)
modos_add_static_app(examples/01_uart_multitask)
```

---

## 2. Append-Only Module Selection (`modos_add_module` & Aliases)

Modules are added declaratively from `.conf` files without editing core CMake scripts:

```cmake
modos_add_module(<path> [LAYER <0..4>] [STATIC|DYNAMIC] [PROVIDES <caps...>] [PROVIDES_EXCLUSIVE <caps...>] [REQUIRES <caps...>])
```

- **Accepted `<path>` targets (source or pre-compiled binary drops):**
  - **Multi-file directories** (containing a `CMakeLists.txt` + optional `default.conf`).
  - **Single source files** (`.c`, `.cpp`, `.rs`, `.s`/`.S`; `.rs` builds require `MODOS_RUST_TARGET` to be explicitly set by the active board `.conf`).
  - **Pre-compiled static archives (`.a`):** Registered as `IMPORTED STATIC` targets (supporting `PROVIDES` and `PROVIDES_EXCLUSIVE`) and linked into `kernel.elf` inside `-Wl,--whole-archive`.
  - **Pre-compiled dynamic payloads (`.elf`, `.so`):** Copied directly into `build/rootfs/modules/` (Layer 2/3) or `build/rootfs/bin/` (Layer 4) during build without requiring source files.
  - All paths resolve relative to the repository root or as absolute out-of-tree paths (`modos_define_board` resolves `board.cmake`, `linker.ld`, and `board_config.h` relative to `${CMAKE_CURRENT_SOURCE_DIR}`).
- **Exclusive vs. Shared Capabilities & Dependencies (`PROVIDES_EXCLUSIVE`, `PROVIDES`, `REQUIRES`):**
  - `PROVIDES_EXCLUSIVE <CAP>` enforces singleton capability ownership dynamically (zero hardcoded singleton lists in CMake): if two active modules claim the same `PROVIDES_EXCLUSIVE` token (e.g., `ARCH`, `SOC`, `BOARD`, `RUNTIME`, `SWTIMER`, `NOTIFY`), configure fails immediately naming both conflicting modules.
  - Both `PROVIDES` and `PROVIDES_EXCLUSIVE` emit `#define MOD_HAS_<CAP> 1` and `#define MOD_COUNT_<CAP> <N>` into `modos_autoconf.h`.
  - `REQUIRES <CAP...>` declares capability dependencies evaluated in `modos_validate_config()`, failing fast with `FATAL_ERROR` if any required capability has no active provider (for example, `kernel/swtimer_daemon` declares `REQUIRES SCHED TIME`, `kernel/swtimer_isr` declares `REQUIRES TIME`, and `kernel/notify` declares `REQUIRES SCHED`).
- **Convenience category aliases (avoid raw `LAYER <N> STATIC` arguments; forward optional `PROVIDES` / `PROVIDES_EXCLUSIVE` / `REQUIRES`):**
  - `modos_add_arch(<path>)` -> `modos_add_module(<path> LAYER 0 STATIC)`
  - `modos_add_soc(<path>)` -> `modos_add_module(<path> LAYER 0 STATIC)`
  - `modos_add_board(<path>)` -> `modos_add_module(<path> LAYER 0 STATIC)`
  - `modos_add_runtime(<path>)` -> `modos_add_module(<path> LAYER 0 STATIC)`
  - `modos_add_hal(<path>)` -> `modos_add_module(<path> LAYER 1 STATIC)`
  - `modos_add_kernel(<path> [STATIC|DYNAMIC])` -> `modos_add_module(<path> LAYER 2 <mode>)` (defaults to `STATIC`)
  - `modos_add_static_driver(<path>)` -> `modos_add_module(<path> LAYER 3 STATIC)`
  - `modos_add_dynamic_driver(<path>)` -> `modos_add_module(<path> LAYER 3 DYNAMIC)`
  - `modos_add_static_app(<path>)` -> `modos_add_module(<path> LAYER 4 STATIC)`
  - `modos_add_dynamic_app(<path>)` -> `modos_add_module(<path> LAYER 4 DYNAMIC)`
- **Declarative board device topology (`modos_bind_device`):**
  ```cmake
  modos_bind_device(NAME <dev_name> COMPATIBLE <compat_str> [BUS <bus_name>] [ADDR <addr>] [IRQ <irq>])
  ```
  Generates `${CMAKE_BINARY_DIR}/modos_gen/board_devices.c` (as a `LAYER 3 STATIC` module during `modos_finalize_config()`) registering `os_dev_bind_t` entries via `k_dev_bind_register()` in `MOD_INIT_EARLY` so Layer 0 `boards/` stays free of `kernel/` includes and Layer 3 drivers never hardcode bus names. (No-op when empty, such as `lm3s6965_raw.conf`.)

### Why Deployment Mode Lives in `.conf` (Not Module `CMakeLists.txt`)

Whether a module links **`STATIC`** directly into `kernel.elf` (via `.mod_init.*`) or builds **`DYNAMIC`** as a standalone `.elf` into `build/rootfs/modules/` (drivers/subsystems) or `build/rootfs/bin/` (applications) is controlled strictly by the `.conf` file. Keeping deployment policy out of the module's own `CMakeLists.txt` allows the exact same driver or application source code to be statically linked in an RTOS/unikernel build or dynamically loaded in a monolithic/microkernel build.

---

## 3. Layer Deployment & Dependency Validation Rules

### Permitted Deployment Modes by Layer

| Layer | Modules | Permitted Deployment | Rationale |
| :--- | :--- | :--- | :--- |
| **Layer 0** (`arch/`, `soc/`, `boards/`, `runtime/`) | Silicon, vectors, SoC/board contracts, runtime, `context.s` | **Strictly `STATIC`** | Required before any loader exists; each claims `PROVIDES_EXCLUSIVE` (`ARCH`, `SOC`, `BOARD`, `RUNTIME`). |
| **Layer 1** (`hal/`) | Exclusive system HALs (`hal/cpu`, `hal/mem`, `hal/timer` via `PROVIDES_EXCLUSIVE`) & multi-instance bus HALs (`hal/uart`, `hal/i2c`, `hal/spi` via `PROVIDES` + `hal_bus_ops_t`) | **Strictly `STATIC`** | Bootstrap dependency for kernel/loader; omitted units compile as zero-overhead `static inline` pass-throughs (`MOD_HAS_HAL_* == 0`). |
| **Layer 2** (`kernel/`) | `boot_*` (`BOOT`), `bus` (`BUS`), `time` (`TIME`), `sched_rr` / `sched_prio` (`SCHED`), `sync` (`SYNC`), `ipc` (`IPC`), `swtimer_daemon` / `swtimer_isr` (`SWTIMER`), `notify` (`NOTIFY`), `device` (`DEVICE`), `io` (`IO`), `hw` (`HW`), `mm_*`, `alloc_*`, `vfs`, `hv` | **`STATIC` default** (opt-in `ALLOW_DYNAMIC TRUE`) | Core boot/bus/time/MM/scheduler/sync/IPC/timers/notify are static; optional subsystems (e.g., `vfs`, filesystems) may opt into `ALLOW_DYNAMIC TRUE`. |
| **Layer 3** (`drivers/`) | Bus-agnostic device drivers (e.g., `drivers/console` over `os_bus_*`) | **`STATIC` or `DYNAMIC`** | Compiled strictly against `common/` + `kernel/public/`; linked via `.mod_init.2` or built into `build/rootfs/modules/` via `.mod_meta`. |
| **Layer 4** (`examples/`, `apps/`) | User applications, services, & out-of-tree SDK (`build/sdk/`) | **`STATIC` or `DYNAMIC`** | Compiled strictly against `common/` + `kernel/public/` (`modos_sdk` exports `build/sdk/{include,lib}`). |

### Configure-Time (`FATAL_ERROR`) & Compile-Time (`#error`) Guards

`ModOS` validates all module combinations before code compiles:

1. **Mandatory Layer 0 boot artifacts:** Missing `soc/startup.c` reset vector, `board/linker.ld` + `board_config.h`, `runtime`, or `arch` ISA flags fails at configure time.
2. **Kernel-mode & Layer 2 consistency:** Setting `MOD_KERNEL == "none"` while any Layer 2 kernel module is active fails with `FATAL_ERROR`. Any `DYNAMIC` module requires `CONFIG_ENABLE_LOADER=ON` and `MOD_KERNEL != "none"`.
3. **Kernel & scheduler pairing (`PROVIDES_EXCLUSIVE SCHED`):** `MOD_KERNEL == "rtos"` requires an active `SCHED` provider (`kernel/sched_rr` or `kernel/sched_prio`); activating a `SCHED` module when `MOD_KERNEL != "rtos"` fails at configure time.
4. **Privilege & memory isolation (`CONFIG_USERSPACE=ON`):** Requires an active `MM` module (or `CONFIG_ENABLE_MPU`/`CONFIG_ENABLE_MMU`) paired with hardware support (`ARCH_HAS_MPU` or `ARCH_HAS_MMU`), and physically blocks Layer 4 from including Layer 0/1 headers.
5. **Application entry guard:** Zero registered Layer 4 `modos_add_*_app` modules without `CONFIG_ENABLE_LOADER=ON` fails at configure time.
6. **Hardware mutual exclusion & capability checks:** `CONFIG_ENABLE_MPU && CONFIG_ENABLE_MMU` fails in both CMake and `config_check.h`; enabling MPU/MMU without matching `ARCH_HAS_MPU`/`ARCH_HAS_MMU` fails at configure time.
7. **TCB, priority & stack invariants (`include/common/config_check.h`):** `CONFIG_MAX_TASKS < 2`, `CONFIG_MAX_PRIORITIES` outside `[1..32]`, and non-power-of-2 `CONFIG_TASK_STACK_SIZE` fail at configure time (`FATAL_ERROR`) and compile time (`#error`).
8. **Tickless idle dependency:** Setting `CONFIG_TICKLESS_IDLE=ON` without an active `PROVIDES_EXCLUSIVE TIME` module (`MOD_HAS_TIME == 0`, e.g., `MOD_KERNEL=none`) fails immediately at configure time with `FATAL_ERROR`.
9. **Sync, IPC & Notification scheduler dependency (`SYNC` / `IPC` / `NOTIFY` -> `SCHED`):** Activating a `SYNC`, `IPC`, or `NOTIFY` module (`MOD_HAS_SYNC == 1`, `MOD_HAS_IPC == 1`, or `MOD_HAS_NOTIFY == 1`) without an active `SCHED` provider fails at configure time (`FATAL_ERROR`) and compile time (`#error` in `config_check.h`).
10. **Declarative `REQUIRES <CAP...>` & Stage 4.5 bounds (`SWTIMER` / `NOTIFY`):** `modos_validate_config()` validates every module's `REQUIRES` tokens against active providers (failing with `FATAL_ERROR` on missing capabilities such as `swtimer_daemon` missing `SCHED`/`TIME`, `swtimer_isr` missing `TIME`, or `notify` missing `SCHED`). Both CMake and `config_check.h` also enforce `CONFIG_SWTIMER_QUEUE_LEN >= 1`, `CONFIG_TASK_NOTIFY_COUNT >= 1`, and non-negative `CONFIG_SWTIMER_TASK_PRIO < CONFIG_MAX_PRIORITIES` when `SWTIMER_DAEMON` is active.

---

## 4. Configuration & Capability Variable Reference

| Variable | Default / Options | Purpose |
| :--- | :--- | :--- |
| `MOD_CONFIG` | `configs/lm3s6965_rtos.conf` | Master `.conf` file loaded by `cmake/modos_config.cmake` (composes fragments via `modos_include()`). |
| `MOD_KERNEL` | `none` / `baremetal` / `rtos` | Selects execution tier (opt-in default `none`; profiles set `rtos` or `baremetal`). |
| `CPU_FLAGS`, `MODOS_RUST_TARGET` | `-mcpu=cortex-m3 -mthumb`, `thumbv7m-none-eabi` | Target ISA compiler/linker flags and explicit Rust target triple required by board `.conf` whenever `.rs` files are compiled. |
| `ARCH_HAS_MPU`, `ARCH_HAS_MMU`, `ARCH_HAS_FPU`, `ARCH_HAS_HYP`, `SOC_HAS_UART` | Set by board `.conf` | Hardware capability flags validated at configure/compile time and emitted into `modos_autoconf.h`. |
| `MOD_HAS_<CAP>`, `MOD_COUNT_<CAP>` (`ARCH`, `SOC`, `BOARD`, `RUNTIME`, `HAL_CPU`, `HAL_TIMER`, `HAL_MEM`, `HAL_BUS`, `HAL_UART`, `BOOT`, `BUS`, `HW`, `TIME`, `SCHED`, `SYNC`, `IPC`, `SWTIMER`, `NOTIFY`, `DEVICE`, `IO`, `ALLOC`, `MM`, `CONSOLE`) | Auto-generated (`1`/`0` and `<N>`) in `modos_autoconf.h` | Capability flags and provider counts driven by `PROVIDES` (multi-instance, e.g., `HAL_UART`, `HAL_BUS`) and `PROVIDES_EXCLUSIVE` (singleton, e.g., `BOOT`, `BUS`, `TIME`, `SCHED`, `SYNC`, `IPC`, `SWTIMER`, `NOTIFY`, `DEVICE`, `IO`). |
| `CONFIG_SYSCLK_HZ`, `CONFIG_SYS_TICK_HZ`, `CONFIG_MAX_TASKS`, `CONFIG_MAX_PRIORITIES`, `CONFIG_MAX_BUS_HANDLES`, `CONFIG_TASK_STACK_SIZE`, `CONFIG_IDLE_STACK_SIZE` | `12000000ULL`, `100`, `8`, `32`, `16`, `1024`, `512` | Board clock (`ULL` exported from board `.conf` / `board.cmake`), tick rate, max tasks, priority levels (`1..32` for `sched_prio`), initial bus handle slots (auto-expanded via `alloc.h` when `MOD_HAS_ALLOC=1`), and stack sizes (`512`B idle stack accommodates `-O0` tickless idle + priority timeout PI de-boost callbacks). |
| `CONFIG_SWTIMER_QUEUE_LEN`, `CONFIG_SWTIMER_TASK_PRIO`, `CONFIG_TASK_NOTIFY_COUNT` | `16`, `24`, `1` | Stage 4.5 software timer daemon queue length (`>= 1`), daemon task priority (`0 .. CONFIG_MAX_PRIORITIES - 1`), and per-task notification slot count (`>= 1`). |
| `CONFIG_UART_IRQ_SAFE`, `CONFIG_USERSPACE`, `CONFIG_ENABLE_MPU`, `CONFIG_ENABLE_MMU`, `CONFIG_ENABLE_LOADER`, `CONFIG_TICKLESS_IDLE`, `CONFIG_64BIT_TICKS` | `ON`, `OFF`, `OFF`, `OFF`, `OFF`, `OFF`, `OFF` | UART IRQ lock, userspace isolation, MPU/MMU, dynamic ELF loader, Stage 3 tickless idle (`hal/timer` + `k_time_tickless_sleep()`), and 64-bit ticks. |
