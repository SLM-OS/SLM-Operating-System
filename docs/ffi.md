# FFI (Foreign Function Interface)

How the C kernel and the Rust runtime call each other, and the rules both
sides follow. The C headers are the function reference; this page does not
repeat them. The Rust entry points are grouped by subsystem in
[`api/runtime.md`](api/runtime.md).

The C kernel owns boot, memory, scheduling, drivers and the shell. The Rust
runtime (`runtime/`, a `no_std` static library) owns ONNX loading and
inference, the language-model engine, model memory and eviction, the component
registry and the message router.

---

## Where the declarations are

| File | Contents |
|------|----------|
| `kernel/include/slm_ffi.h` | Most of the boundary, both directions, with a contract comment on each function |
| `kernel/include/slm_prog.h` | GPU programs for language models (`slm_prog_*`, [ADR 0003](adr/0003-slm-gpu-graph.md)) |
| `kernel/include/slm_runner.h` | Message-router additions and session sequence numbers used by `slm-runner` |
| `kernel/include/cpu_boost.h` | Clock boost around SLM prompts and, on the Jetson, ONNX inference |
| `kernel/include/component.h` | Component registry |
| `kernel/include/admin_telemetry.h` | Telemetry hooks the eviction code calls |
| `kernel/src/slm_ffi.c` | C implementations |
| `runtime/src/kernel_ffi.rs` | Rust declarations of the C functions, with safe wrappers |
| `runtime/src/lib.rs` | Most Rust entry points |

Not every export has a C header. Several message-router functions
(`msg_router_subscribe`, `msg_router_receive`, `msg_router_ack` and others),
the logging functions and the test hooks are declared with a local `extern` in
the C files that use them. Such a declaration has to be checked against the
Rust signature by hand: the linker does not compare types.

To list the Rust exports, search for `#[no_mangle]` under `runtime/src/`. The
`slm_*`, `uart_puts` and `admin_telemetry_*` functions defined that way in
`runtime/src/lib.rs` are stand-ins for host tests (`cargo test`), not exports
of the kernel build.

---

## Calling conventions

- Every function uses the C ABI: `extern "C"` in Rust, plus `#[no_mangle]` on
  an export.
- Shared structs are `#[repr(C)]`.
- **Floating point by value needs care.** Most of the kernel is compiled
  without floating point (`-mgeneral-regs-only` on ARM64, `-mno-sse` on
  x86-64), and such a file can't pass a `float` argument. Pass a pointer, an
  integer bit pattern, or a scaled integer (`*_milli`). A C file that must pass
  a `float` by value is built as its own library without those flags, as
  `kernel/src/slm_shell.c` and `kernel/src/slm_runner.c` are in
  `CMakeLists.txt`.

```rust
// Rust calls C
extern "C" { fn slm_print(s: *const c_char); }
unsafe { slm_print(b"Hello\0".as_ptr() as *const c_char); }

// C calls Rust: exported here, declared in slm_ffi.h
#[no_mangle]
pub extern "C" fn rust_model_count() -> u32 { /* ... */ }
```

---

## Errors

The general codes are in `slm_ffi.h`, mirrored by `KernelError` in
`kernel_ffi.rs`:

| Code | C | Rust |
|------|---|------|
| 0 | `SLM_OK` | `Ok` |
| -1 | `SLM_ERR_NOMEM` | `OutOfMemory` |
| -2 | `SLM_ERR_INVALID` | `InvalidParam` |
| -3 | `SLM_ERR_BUSY` | `Busy` |
| -4 | `SLM_ERR_TIMEOUT` | `Timeout` |
| other | | `Unknown(i32)` |

**They are not universal.** Many functions return -1 for any failure, or give
each negative value its own meaning. `rust_model_swap`, for example, returns
-3 for a backend that can't swap. The comment on the declaration decides.

The wrappers in `kernel_ffi.rs` return `KernelResult<T>`:

```rust
match map_region(virt, phys, 0x20_0000, MemFlags::KERNEL_DATA) {
    Ok(()) => { /* mapped */ }
    Err(KernelError::OutOfMemory) => { /* ... */ }
    Err(e) => { /* ... */ }
}
```

---

## Ownership

### Memory

Each side frees what it allocated, with its own allocator.

| Allocated with | Freed with |
|----------------|------------|
| `slm_alloc_pages()` (C page allocator) | `slm_free_pages()` with the same count |
| Rust `Box`, `Vec` (Rust heap) | Rust drop |
| `rust_model_alloc_weights()` / `_workspace()` | `rust_model_free()` on the handle |

Two language-model loaders differ. `rust_slm_load_take_pages()` takes over the
caller's pages when it succeeds; on failure the caller still owns them.
`rust_slm_load_borrow_pages()` only borrows boot-reserved pages
(`kernel/include/boot_models.h`), which must stay unmodified until reboot.

### Pointers

- A pointer argument is borrowed for the duration of the call, unless the
  declaration says otherwise. The callee does not keep it.
- The same holds in callbacks: the `bytes` given to a token callback
  (`RustSlmTokenCb`) are invalid after it returns.
- Strings are NUL-terminated unless a length is passed. Rust code checks the
  bound before it reads each byte, because a C caller may pass an unterminated
  buffer.
- A pointer returned by `msg_router_receive()` points into the router's
  mailbox and is valid until `msg_router_ack()`.

### Opaque handles

`TaskId` is the kernel's task id. `QueueHandle` and `BufferHandle` are opaque
pointers to C structs:

- Rust never dereferences them.
- A null handle means failure.
- A handle is not used after its object is gone.

Models, sessions and components are named by a slot index instead. A slot can
be reused, so code that keeps a session index across a wait uses the `_seq`
functions, which also take the number returned by
`rust_slm_session_open_seq()` and fail if the session was replaced. Task ids
are never reused.

`slm_task_create()` returns the id that was read before the task was queued
(#1396). The task can already have run and exited when the caller gets the id,
so a lookup by that id may find nothing.

---

## Types and layouts

| C | Rust |
|---|------|
| `int`, `int32_t` | `i32` |
| `uint32_t` | `u32` |
| `int64_t` / `uint64_t` | `i64` / `u64` |
| `size_t` | `usize` (64-bit on every target) |
| `void *` | `*mut c_void` |
| `const char *` | `*const c_char` |
| `const uint8_t *` (byte string) | `*const u8` |

Flags are `bitflags` types: `MemFlags` mirrors part of `VMM_FLAG_*` in
`kernel/include/vmm.h`, and `ShmFlags` mirrors `SHM_*` in
`kernel/include/ipc.h`. `MemFlags` has no `USER`, `PMM_OWNED` or `NONSHARE`.

A shared struct has two definitions that must match. Their sizes are pinned at
compile time on both sides for the newer structs:

- C: `_Static_assert(sizeof(SlmStatsC) == 32, ...)`
- Rust: `const _: () = assert!(core::mem::size_of::<SlmStatsC>() == 32);`

`GpuInfoFfi` in `kernel_ffi.rs` also pins each field offset with
`offset_of!`. It shows why a size alone is not enough: `memory_size` is at
offset 112, not 108, because `#[repr(C)]` pads before a `u64`.

`rust_ffi_validate()` checks the basic sizes again at run time. `rust_init()`
calls it and returns 42, or a negative value if it failed.

---

## Context rules

- **Locks.** A Rust lock that code with IRQs masked can reach must be taken
  with the IRQ-saving or the try form. A plain spin on a lock held by a
  preempted task deadlocked CPU 0 (#1093). The rules are in
  `runtime/CLAUDE.md` ("Locking") and [`lockdep.md`](lockdep.md).
- **The shell lock.** Functions that print through the shell can block on a
  remote session; don't call them with a spinlock held.
- **Blocking calls** such as `msg_router_publish_reliable()`,
  `rust_slm_prompt()` and `rust_infer_stress_run()` need task context, IRQs on
  and no lock held.
- **Killed tasks.** `task_kill()` ends a task without running Rust destructors,
  so a guard alone does not give a kernel resource back. Two ways deal with
  that. A kill-deferred section (`kernel_ffi::kill_deferred`,
  `kernel/include/kill_defer.h`, #1636) turns a kill from the shell's `kill`
  or Lua's `slm.task_kill` into a stop request: `rust_slm_prompt_ex_seq` runs
  in one, so a killed prompt stops as for `slm stop`, drops its gate, session
  lease, registry lock guard, clock boost and heap on the normal return path,
  and only then does the task end. Session open, close and configure,
  `rust_slm_session_gpu_profile`, model load and unload run in one too
  (#1641). Where even a raw `task_kill()` must be covered, the kernel records
  the task and its generation and checks from another task that it still
  exists: `cpu_boost_begin_for()` / `cpu_boost_end()` (the `CpuBoost` guard,
  `kernel/sched/cpu_boost.c`) work this way.
- **Forced kills.** The kill waits 5 s (`KILL_DEFER_WAIT_MS`), or 20 s in a
  section that can go longer between two polls (a prompt on a session that is
  not `--gpu cpu`, load, unload, configure; `kill_defer_set_bound_ms()`). A
  task still inside then is stopped with `task_kill()`, the console says so, and
  `rust_slm_recover_killed()` gives back what it can from outside, by owner:
  the prompt gate, the registry lock (`RtLock::take_over_gone()`; a model slot
  caught halfway through a change is emptied) and the session. That session
  then answers `SLM_ERR_NEEDS_RELOAD` (-17) until it is closed. Prompts and
  session calls run the same recovery first, so a raw `task_kill()` is covered
  as well. With the weight pager on (`WEIGHT_PAGER=ON`, #1534) it also takes
  over the two eviction locks, and the next prompt or `slm pager` call empties
  the weight pool, so no block stays pinned. Lost until a reboot: the dead
  task's heap, the session's KV cache, a pin on GPU-mapped weights (the model cannot be freed), and the GPU program
  lock if it was held (other GPU prompts then report busy).
- **The GPU dispatch lock.** Code under it runs with IRQs masked and must not
  print to the UART (`scripts/check-gpu-lock-print.py`).

---

## GPU memory and caches

On Jetson the CPU and GPU share DRAM, so the runtime tells the driver when a
buffer changes hands:

| Function | When |
|----------|------|
| `slm_gpu_sync_for_device(addr, size)` | After the CPU wrote, before the GPU reads |
| `slm_gpu_sync_for_cpu(addr, size)` | After the GPU wrote, before the CPU reads |

Both call the active GPU driver's hook through `gpu_sync_for_gpu()` and
`gpu_sync_for_cpu()` in `kernel/gpu/gpu.c`, and do nothing without a driver.
The CPUs are coherent with each other, so data shared only between CPUs needs
neither ([ADR 0007](adr/0007-cross-cpu-coherency.md)).

---

## Panics

`rust_panic()` in `runtime/src/lib.rs` prints `RUST PANIC:` and the source
location to the UART and to the current shell session, then calls the C
`panic()` (bound in Rust as `slm_panic`), which halts. A panic never unwinds into C. A second
panic during the first one spins instead of printing again.
`rust_test_panic()` triggers one on purpose.

---

## Adding a function

1. Declare it in `slm_ffi.h` (or the subsystem's header) with a comment that
   states each return value, who owns each pointer, and the context it needs.
2. **Rust calls C:** implement it in `kernel/src/slm_ffi.c`, declare it in the
   `extern "C"` block of `kernel_ffi.rs`, and add a safe wrapper that returns
   `KernelResult`. Add a host stand-in to `runtime/src/lib.rs` if host tests
   reach it.
3. **C calls Rust:** export it with `#[no_mangle] pub extern "C"`. Check every
   pointer for null and every index and length against its bound before use.
   Mark it `unsafe` and document `# Safety` when the caller must guarantee
   something.
4. Pin the size of a new shared struct on both sides.
5. Add a test: a kernel test in `kernel/tests/` for the boundary, a host test
   in the module for the logic.

`unsafe` blocks need a `SAFETY:` comment; the policy is in
`runtime/CLAUDE.md` ("Unsafe Code Policies").

---

## Syscalls are not FFI

A user-mode (EL0) task enters the kernel with `SVC #0`, not a C call. The
handlers in `kernel/src/syscall.c` then call functions such as `rust_infer`.
The ABI and the syscall list are in
[`component-isolation.md`](component-isolation.md) and
[`api/syscalls.md`](api/syscalls.md).

---

*Last updated: 23 December 2026*
