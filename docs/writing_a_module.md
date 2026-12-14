# Writing a modOS Module

`modOS` lets you author new modules in **C**, **C++20**, or **`#![no_std]` Rust** across any layer without modifying core OS CMake scripts. This guide covers `modos_define_*` category macros, zero-overhead symbol binding (`MOD_FUNC_IMPL`), composite schedulers, and multi-language examples.

---

## 1. Named Category Macros (`modos_define_*`)

Every module directory's `CMakeLists.txt` registers itself using the unified `modos_define_*` category macros (all built atop `modos_define_module`, supporting optional `PROVIDES <CAP...>` and `PROVIDES_EXCLUSIVE <CAP...>` capability declarations that emit `MOD_HAS_<CAP>` and `MOD_COUNT_<CAP>` in `modos_autoconf.h`):

| Macro | Layer | Purpose |
| :--- | :--- | :--- |
| `modos_define_arch` | Layer 0 | Architecture startup, trap/context primitives |
| `modos_define_soc` | Layer 0 | SoC register maps and stateless peripheral helpers |
| `modos_define_board` | Layer 0 | Board clock config, pinmux, linker script |
| `modos_define_runtime` | Layer 0 | Language-agnostic runtime initialization (`.data`/`.bss` + `.mod_init`; Assembly, C, C++20, or `#![no_std]` Rust) |
| `modos_define_hal` | Layer 1 | Hardware abstraction units (`hal/cpu`, `hal/uart`, `hal/mem`) |
| `modos_define_kernel` | Layer 2 | Kernel core, boot, schedulers, `mm`, `alloc`, `vfs`, `hv` (supports `ALLOW_DYNAMIC TRUE`) |
| `modos_define_driver` | Layer 3 | Device, bus, and filesystem drivers (`STATIC` or `DYNAMIC`) |
| `modos_define_app` | Layer 4 | User applications and microkernel services (`STATIC` or `DYNAMIC`) |

### Multi-File vs. Single-File Modules

- **Single-file module:** Can be added directly from a `.conf` via `modos_add_module(path/to/my_driver.c LAYER 3 STATIC)` without needing its own `CMakeLists.txt`.
- **Multi-file module:** Place a `CMakeLists.txt` (and optional `default.conf`) in the module directory:

```cmake
# kernel/my_sched/CMakeLists.txt (declaring PROVIDES SCHED so any custom name works)
modos_define_kernel(
    NAME my_custom_policy
    PROVIDES SCHED
    SOURCES my_policy.c
)
```

```cmake
# drivers/my_sensor/CMakeLists.txt
modos_define_driver(
    NAME my_sensor
    SOURCES sensor_core.c sensor_bus.c
)
```

```cmake
# kernel/vfs/CMakeLists.txt (Layer 2 subsystem opting into dynamic loading)
modos_define_kernel(
    NAME vfs
    SOURCES vfs_core.c vfs_mount.c
    ALLOW_DYNAMIC TRUE
)
```

---

## 2. Zero-Overhead Binding & Optional Hooks in Layers 0–2

### A. `MOD_FUNC_IMPL(contract_fn, impl_fn)` (Zero Wrapper Overhead at `-O0`)

Instead of forcing identical internal function names or emitting thin forwarding functions at `-O0`, Layers 0–2 use `MOD_FUNC_IMPL` from layer-agnostic `include/common/module.h` (`extern __typeof__(contract_fn) contract_fn __attribute__((alias(#impl_fn)))`, C and C++20 compatible):

```c
/* Contract in include/hal/hal_cpu.h:
 *   void hal_cpu_idle(void);
 */
static void cm3_wfi_idle(void)
{
    __arch_wfi();
}

/* Type-checked via __typeof__() at compile time; zero wrapper overhead even at -O0. */
MOD_FUNC_IMPL(hal_cpu_idle, cm3_wfi_idle);
```

If `cm3_wfi_idle` does not match `hal_cpu_idle`'s exact signature, compilation fails immediately.

### B. Optional Hooks (`__attribute__((weak))`) & Capability Pass-Throughs

- **Downward reschedule callbacks & weak hooks:** Reschedule selection flows strictly downward (`Layer 2 -> Layer 1 -> Layer 0`): Layer 2 schedulers register their selection callback via `hal_set_reschedule_cb()` -> `__arch_set_reschedule_cb()` and bind `hal_context_set_cur()` / `hal_context_set_next()` (`hal_context_t` / `arch_context_t`) without Layer 0/1 ever knowing `tcb_t`. For tick and syscall entry, Layer 0 defines `__attribute__((weak))` hooks (`__arch_on_tick`, `__arch_on_syscall`) bridged through Layer 1 (`hal_on_tick`) into Layer 2 `.c` files via `MOD_FUNC_IMPL(...)` (and when `MOD_HAS_HAL_CPU == 0`, `hal_cpu.h` passes `hal_set_reschedule_cb()` / `hal_context_set_*()` inline while `kernel/time/time.c` aliases `__arch_on_tick` directly—never inside a multi-included header and never including `arch/irq.h`).
- **Capability pass-throughs & annotations (`ARCH_HAS_*`, `MOD_HAS_*`):** Every `include/` contract header documents its governing capability token at the top of the file (`/* Capability: PROVIDES_EXCLUSIVE HAL_CPU */` or `/* Capability: PROVIDES HAL_UART (multi-instance) */`). When a capability (`HAL_CPU`, `HAL_TIMER`, `HAL_MEM`, `HAL_UART`, `TIME`, `IO`, `DEVICE`, `SCHED`, `ALLOC`) is not provided by any active module (`MOD_HAS_<CAP> == 0`), headers expose `static inline` pass-throughs or stubs.

### C. Opt-In `ops` Adapters: Generic HAL Buses (`hal_bus_ops_t`) & Composite Schedulers (`sched_composite`)

Polymorphic subsystems use plain C `ops` tables (`hal_bus_ops_t`, `k_device_t`, `sched_ops_t`) rather than per-peripheral kernel wrappers:

- **Multi-Instance Peripheral Bus HALs (`include/hal/hal_bus.h`):** Byte-stream and transaction bus HALs (`hal/uart`, `hal/i2c`, `hal/spi`, `hal/can`, `hal/usb_cdc`) declare additive `PROVIDES HAL_<TYPE> HAL_BUS` and register named `hal_bus_dev_t` instances (`"uart0"`, `"i2c1"`, `"spi0"`) via `MOD_INIT_EARLY` (`hal_bus_register`), allowing Layer 2 and Layer 3 to look up any active bus via `hal_bus_find(name)` uniformly through `hal_bus_ops_t` (`init`, `write`, `read`, `xfer`, `ctrl`).
- **Hierarchical Composite Schedulers (`sched_composite`):** Chains independent `sched_ops_t` policies in priority order without monolithic `#ifdef` bloat:

```c
typedef struct sched_ops {
    const char *name;
    void (*init)(void);
    int  (*enqueue)(tcb_t *task);
    tcb_t *(*pick_next)(void);
    void (*on_tick)(tcb_t *current);
} sched_ops_t;
```

1. **Real-Time policy (`sched_rt_ops`):** Polled first; any runnable real-time task preempts lower classes.
2. **Normal policy (`sched_other_ops`, e.g., round-robin or CFS):** Polled only when the real-time runqueue is empty.
3. **Idle fallback (`tasks[0]`):** Selected when every chained policy returns `NULL`.

---

## 3. Multi-Language Module Examples (C, C++20, `#![no_std]` Rust)

### C Driver Module (`STATIC` or `DYNAMIC`)

```c
/* drivers/my_console.c — zero hardcoded bus names! */
#include <stddef.h>
#include "common/module.h"
#include "kernel/public/bus.h"
#include "kernel/public/device.h"

static os_bus_t s_stream_bus = OS_BUS_INVALID;

static int my_console_write(void *priv, const void *buf, size_t len)
{
    (void)priv;
    if (buf == NULL || s_stream_bus < 0) {
        return -1;
    }
    return os_bus_write(s_stream_bus, buf, len);
}

static const k_device_ops_t my_console_ops = {
    .write = my_console_write,
};

static k_device_t my_console_dev = {
    .name = "console",
    .priv = NULL,
    .ops  = &my_console_ops,
    .next = NULL,
};

static int my_console_probe(const os_dev_bind_t *bind)
{
    if (bind == NULL || bind->bus_name == NULL) {
        return -1;
    }
    if (os_bus_open(bind->bus_name, &s_stream_bus) < 0) {
        return -1;
    }
    my_console_dev.name = (bind->name != NULL) ? bind->name : "console";
    return k_dev_register(&my_console_dev);
}

static k_driver_t my_console_driver = {
    .compatible = "modos,console",
    .probe      = my_console_probe,
};

/* Matched order-independently against board `.conf` (`modos_bind_device`) or DTB `os_dev_bind_t` entries. */
static void register_my_console_driver(void)
{
    (void)k_driver_register(&my_console_driver);
}

/* Emits .mod_init.2 in STATIC builds or .mod_meta in DYNAMIC builds. */
MOD_INIT_DRIVER(register_my_console_driver);
```

Bind that driver to any stream bus in a `.conf` without editing driver code:

```cmake
modos_bind_device(NAME "console" COMPATIBLE "modos,console" BUS "uart0")
```

### C++20 Application Module (`-fno-exceptions -fno-rtti` + `concept`)

```cmake
# apps/cpp_demo/CMakeLists.txt
modos_define_app(NAME cpp_demo SOURCES main.cpp)
```

```cpp
/* apps/cpp_demo/main.cpp */
#include <concepts>

extern "C" {
#include "kernel/public/io.h"
#include "kernel/public/task.h"
}

template <typename T>
concept ConsoleSink = requires(T s, const char *msg) {
    { s.puts(msg) } -> std::same_as<void>;
};

struct PublicConsole {
    void puts(const char *msg) const { os_puts(msg); }
};

template <ConsoleSink S>
static void print_banner(const S &sink) {
    sink.puts("Hello from C++20 modOS app!\n");
}

extern "C" int main(void) {
    PublicConsole console;
    print_banner(console);
    return 0;
}
```

### `#![no_std]` Rust Driver Module (`staticlib` + `#[repr(C)]`)

```cmake
# drivers/rust_sensor/CMakeLists.txt
modos_define_driver(NAME rust_sensor SOURCES src/lib.rs)
```

```rust
/* drivers/rust_sensor/src/lib.rs */
#![no_std]
use core::ffi::c_char;

extern "C" {
    fn os_puts(s: *const c_char);
}

#[repr(C)]
pub struct KDeviceOps {
    pub open:  Option<extern "C" fn(*mut core::ffi::c_void) -> i32>,
    pub close: Option<extern "C" fn(*mut core::ffi::c_void) -> i32>,
    pub read:  Option<extern "C" fn(*mut core::ffi::c_void, *mut core::ffi::c_void, usize) -> i32>,
    pub write: Option<extern "C" fn(*mut core::ffi::c_void, *const core::ffi::c_void, usize) -> i32>,
    pub ioctl: Option<extern "C" fn(*mut core::ffi::c_void, u32, usize) -> i32>,
    pub mmap:  Option<extern "C" fn(*mut core::ffi::c_void, usize, usize, *mut *mut core::ffi::c_void) -> i32>,
}

#[repr(C)]
pub struct KDevice {
    pub name: *const c_char,
    pub priv_data: *mut core::ffi::c_void,
    pub ops: *const KDeviceOps,
    pub next: *mut KDevice,
}

#[export_name = "rust_sensor_init"]
pub extern "C" fn rust_sensor_init() {
    unsafe { os_puts(b"Rust sensor initialized\n\0".as_ptr() as *const c_char); }
}

#[link_section = ".mod_init.2"]
#[used]
static RUST_SENSOR_HOOK: extern "C" fn() = rust_sensor_init;
```

---

## 4. Standalone Out-of-Tree Public SDK (`${CMAKE_BINARY_DIR}/sdk/`)

Every build (or `cmake --build build --target modos_sdk`) exports a self-contained public SDK tree under `${CMAKE_BINARY_DIR}/sdk/`:

- `build/sdk/include/kernel/public/*.h` (`bus.h`, `device.h`, `hw.h`, `io.h`, `task.h`, `time.h`)
- `build/sdk/include/common/*.h` (`config_check.h`, `module.h`)
- `build/sdk/include/modos_autoconf.h`
- `build/sdk/lib/libmodos_public_api.a`

Internal and hardware headers (`include/kernel/internal/`, `include/hal/`, `include/arch/`, `include/soc/`, `include/board/`) are strictly excluded, letting external C, C++20, or `#![no_std]` Rust drivers and applications compile out-of-tree against `-Ibuild/sdk/include` and drop into `modos_add_module(<path>.a|.elf ...)` cleanly.
