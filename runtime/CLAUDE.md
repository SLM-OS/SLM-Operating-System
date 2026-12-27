# Runtime-Specific Notes

Notes for working on the Rust runtime code.

---

## Crate Structure

```
runtime/
├── Cargo.toml           # Crate configuration (staticlib, no_std)
├── .cargo/
│   └── config.toml      # Cross-compilation settings for aarch64
└── src/
    ├── lib.rs           # Entry points (rust_init, rust_hello, etc.)
    ├── kernel_ffi.rs    # FFI declarations and safe wrappers
    ├── sync.rs          # RtLock: the one lock type (IRQ-saving / try / yielding, lockdep)
    ├── try_vec.rs       # Vecs that return None on a full heap instead of panicking
    ├── log.rs           # Logging infrastructure (via UART FFI)
    ├── msg_router.rs    # Topic-based pub/sub message router (FFI)
    ├── component/       # Component manifests, registry, lifecycle state
    ├── ml/              # Shared ML primitives (xgb_tree: XGBoost traversal)
    ├── slm/             # SLM runtime: GGUF parser, tokenizer, forward pass,
    │                    #   KV cache, sessions, sampler, GPU program, weight
    │                    #   pager (`weight_pager` feature, #1534)
    ├── loader/
    │   ├── mod.rs       # Model loader module
    │   ├── protobuf.rs  # Protobuf wire format parser
    │   ├── onnx_parser.rs # ONNX schema parser
    │   ├── graph.rs     # Operator graph types
    │   ├── registry.rs  # Model registry
    │   └── error.rs     # LoadError
    ├── mm/
    │   ├── mod.rs       # Memory management module
    │   ├── model_mem.rs # Model memory allocator (weight/workspace pools)
    │   ├── eviction/    # Pluggable eviction policies (LRU, LFU, ARC, MLP, XGBoost, ...)
    │   └── weight_cache.rs # Storage-backed weight-cache harness (#979)
    ├── sched/
    │   ├── mod.rs       # Scheduler policy module
    │   ├── deadline.rs  # Deadline-aware scheduling
    │   ├── inference.rs # Inference scheduler skeleton (Phase 5)
    │   ├── heterogeneous.rs  # big.LITTLE CPU topology awareness
    │   └── xgb.rs       # XGBoost cascade scheduler policy (#855)
    └── inference/       # Inference engine + ops kernels
        ├── mod.rs
        ├── tensor.rs    # Tensor view (data ptr + shape)
        ├── workspace.rs # Bump allocator for activations
        ├── mathf.rs     # No-libm scalar math (#141 workaround)
        ├── ops.rs       # Conv2D, MatMul, LayerNorm, GELU, ...
        ├── ops_transformer.rs # Transformer op kernels for the SLM decoder
        ├── par.rs       # Rows and heads on several CPUs (#1170)
        ├── quant.rs     # Dequantizers, Q8_K activations, Q4_K row dot
        ├── quant_dot.rs # Q5_0, Q8_0 and Q6_K row dots, Q8_0 activations
        ├── fp16.rs      # Bulk FP16 conversion, attention dot and weighted sum
        ├── engine.rs    # Top-level Engine::run dispatch
        ├── gpu.rs       # GPU detection, op placement, MNIST GPU fast path
        └── gpu_slm.rs   # SLM GPU backend over the operator library
```

### Module Overview

| Module | Purpose | Status |
|--------|---------|--------|
| `kernel_ffi` | FFI bindings to C kernel | Complete |
| `log` | Logging via UART (log_info, log_error, etc.) | Complete |
| `sync` | `RtLock`, the runtime's one lock type, with lockdep (#1104) | Complete |
| `msg_router` | Topic-based pub/sub message router | Complete |
| `mm::model_mem` | 2MB-aligned model memory allocator | Complete |
| `loader` | ONNX parser, operator graph, model registry, `LoadError` | Complete |
| `sched::deadline` | Deadline-aware task scheduling hints | Complete |
| `sched::inference` | Inference request queue management | Skeleton (Phase 5) |
| `sched::heterogeneous` | CPU topology and core selection | Complete |
| `inference::mathf` | Scalar `sqrtf` / `tanhf` (no-libm, #141 workaround) | Complete |
| `inference::ops` | NEON/SSE inference kernels — matmul, conv2d, layernorm, GELU, ... | Complete |
| `inference::engine` | Top-level `Engine::run` op dispatch | Complete |
| `inference::gpu` | GPU capability detection, op placement, MNIST GPU fast path via `slm_gpu_*` FFI | Partial (`gpu_execute_matmul` is a stub returning `NotReady`) |
| `inference::par` | Rows and heads of a decode step on several CPUs (#1170) | Complete |
| `inference::gpu_slm` | SLM decoder GPU backend over the operator library (cold-channel GA10B) | Wired (M6.A; HMMA, M6.B, deferred) |
| `slm` | GGUF, tokenizer, forward pass, KV cache, sessions, GPU program (`docs/design/slm-gpu-program.md`) | Complete |
| `mm::eviction` | Pluggable eviction policies for the model allocator | Complete |

## `no_std` Conventions

This is a freestanding Rust crate. Key constraints:

- `#![no_std]` — no standard library
- `#![no_main]` — no Rust entry point (C kernel calls us)
- No `println!`, `format!`, or other `std` macros
- Use `core::` instead of `std::` for primitives

### Available from `core`

- `core::ptr`, `core::mem`, `core::slice`
- `core::ffi::c_char`, `core::ffi::c_void`
- `core::panic::PanicInfo`
- Primitive types: `u8`, `u32`, `u64`, `usize`, etc.

### External Dependencies

| Crate | Purpose | Notes |
|-------|---------|-------|
| `linked_list_allocator` | Global heap allocator | Requires `rust_heap_init()` call from C |
| `bitflags` | Type-safe flag enums | For `MemFlags`, `ShmFlags` |
| `libm` | `roundf` / `expf` etc. for `no_std` | Pinned exactly (`=0.2.16`): libm drift can re-trigger the x86-64 rustc "soften operand" ICE (#729). Bump together with `rust-toolchain.toml`. |

The compiler itself is pinned by `rust-toolchain.toml` at the repo root
(currently 1.94.1, with the `aarch64-unknown-none` and
`x86_64-unknown-none` targets). `runtime/Cargo.lock` is committed
(#1072), and the toolchain file plus the exact libm pin keep it from
being re-resolved onto a version that re-triggers #729.

---

## FFI Boundary Guidelines

See `docs/ffi.md` for comprehensive documentation.

### Quick Reference

**Rust → C calls:**
```rust
extern "C" {
    fn slm_print(s: *const c_char);
}
unsafe { slm_print(b"Hello\0".as_ptr() as *const c_char); }
```

**C → Rust calls:**
```rust
#[no_mangle]
pub extern "C" fn rust_init() -> i32 {
    42  // Magic number
}
```

### Safe Wrapper Pattern

Always provide safe wrappers for unsafe FFI:

```rust
// Unsafe raw function
extern "C" {
    fn slm_alloc_pages(count: usize) -> *mut u8;
}

// Safe wrapper
pub fn alloc_pages(count: usize) -> KernelResult<NonNull<u8>> {
    let ptr = unsafe { slm_alloc_pages(count) };
    NonNull::new(ptr).ok_or(KernelError::OutOfMemory)
}
```

---

## Unsafe Code Policies

### When `unsafe` is Required

1. **FFI calls** — calling any `extern "C"` function
2. **Raw pointer dereference** — when interfacing with C data
3. **Global mutable state** — the allocator initialization

### Documentation Requirements

Every `unsafe` block should have a comment explaining why it's safe:

```rust
// SAFETY: ptr was just returned by slm_alloc_pages and is non-null
// (checked above). The memory is valid for count * 4096 bytes.
unsafe {
    core::ptr::write_bytes(ptr, 0, count * 4096);
}
```

### Checked arithmetic at boundaries

Input that crosses the FFI boundary (from C or from a parsed file) can be
malicious or malformed. Use `checked_mul`, `checked_add`, `saturating_*`,
or `usize::try_from` before any buffer-size arithmetic — **never** trust
that multiplication stays in range.

```rust
// Good:
let n_elem = shape.iter().try_fold(1usize, |acc, &d| {
    acc.checked_mul(d as usize).ok_or(EngineError::ShapeOverflow)
})?;
let bytes = n_elem.checked_mul(size_of::<f32>()).ok_or(EngineError::ShapeOverflow)?;

// Bad (can wrap silently and under-allocate):
let n_elem: usize = shape.iter().map(|&d| d as usize).product();
let bytes = n_elem * size_of::<f32>();
```

### Indexes that come from a user task (#1673)

An index that an EL0 task chose (the model index of `SYS_INFER`, the block id
of `SYS_TOUCH_BLOCK`) is masked after its bounds check, at the place that
indexes, with `nospec::index_nospec(idx, len)` (`runtime/src/nospec.rs`: `cmp`,
`sbc`, `csdb`, as the kernel's `array_index_nospec()`). A plain `if idx >= len`
or the slice bounds check alone does not hold on a mispredicted path.
`loader::registry::with_entry` and every `mm::model_mem` function that indexes
the block table with a handle do this; the build checks the instructions
(`scripts/check-ubench-code.py`). A new FFI entry point reachable from a
system call does the same.

### C-string bounds-before-deref

When converting a `*const c_char` to a slice, bound-check the index
**before** the dereference. A pointer that is not NUL-terminated must not
be read past `max_len`.

```rust
// Good:
while len < MAX_NAME_LEN {
    let c = unsafe { *p };  // SAFETY: len < MAX_NAME_LEN
    if c == 0 { break; }
    len += 1;
    p = unsafe { p.add(1) };
}

// Bad (reads *p before bound check):
while unsafe { *p } != 0 {
    len += 1;
    p = unsafe { p.add(1) };
    if len >= MAX_NAME_LEN { break; }
}
```

`msg_router::str_copy` takes an explicit `max_src_len` for the same
reason.

---

## Locking

### One lock type: `sync::RtLock` (#1104)

Every lock in `runtime/src` is a `sync::RtLock` (`runtime/src/sync.rs`).
It protects data the module keeps in statics, carries a class name, and
is taken in one of three ways:

```rust
static LOCK: RtLock = RtLock::new("mm::model_mem");   // class name

let _g = LOCK.lock_irqsave();       // masks IRQs, spins; short, no allocation
let g = LOCK.try_lock();            // one attempt, never waits; Option<RtGuard>
let _g = LOCK.lock_yielding();      // task context only: spins, yield()s, then sleeps 1 ms per try
```

| Method | IRQs while held | Use for |
|---|---|---|
| `lock_irqsave` | masked | short sections with no allocation, reachable from IRQs-off code |
| `try_lock` | unchanged | a caller that must not wait (an IRQs-off reader of a long-held lock) |
| `lock_yielding` | unchanged (on) | sections that allocate or run long; task context only |

A guard does not drop when its task is killed (`panic = "abort"`, no
unwinding). `lock_yielding` therefore records the holder's task token
(`kernel_ffi::task_token()`: slot and generation) in the lock word, and
`take_over_gone()` takes the lock over only when that task no longer exists
(#1641). The caller must then repair what the dead holder may have left
half-changed: `slm::registry` empties a slot whose `SlotWrite` was open. Only
`slm::registry` and the prompt gate (`ffi_cb::HOLDER`) are recovered this
way. Running in `kernel_ffi::kill_deferred` only delays a kill: after the
bound the task is stopped where it is, and any other `lock_yielding` lock it
holds then stays held, with its waiters asleep for ever. An SLM section that
takes another one needs its own recovery in `rust_slm_recover_killed()`. One
does, in `WEIGHT_PAGER=ON` builds only (#1534): a forward pass holds
`slm::registry` while `slm::pager` evicts under `mm::eviction::registry` and
`::store`. `pager::holder_was_killed()` takes those two over, and the
pager's next step or control call empties the pool. The pager's own state has
no lock: it belongs to the `slm::registry` holder. No lock that masks IRQs is
held during a fill.

`lock_yielding` yields 16 times (`SLEEP_AFTER_YIELDS`), then sleeps 1 ms
per attempt: the scheduler is strict priority per CPU, so a waiter that
only yields starves a lower-priority holder on its CPU
(`test_rtlock_high_waiter_lower_holder_same_cpu`). Called with IRQs masked
(an ISR, a `spin_lock_irqsave` section) it never yields or sleeps; it
spins and prints `RTLOCK: class=<name> lock_yielding called with IRQs
masked: spinning without yielding (#1104)` once per lock, in every
build. That is a bug to fix, not a mode to use.

Tasks that run with IRQs masked by design would otherwise hit that branch
on every task-side call. They are the tasks that start on a Pi 5 or
Jetson secondary built without `SECONDARY_PREEMPT` (e.g.
`JETSON_HW_TICK=OFF`): `task_entry_unmasks_irq()` is false there, so
`task_entry_trampoline` leaves the task masked and sets its
`entry_masked` byte. `slm_task_runs_masked()` reads it (false for idle
tasks, `is_idle_task()`), and `RtLock` then counts the caller as IRQs on:
`lock_yielding` yields and sleeps, prints nothing, and lockdep records a
held class instead of a masked wait. The flag belongs to the task, not
the CPU, because `schedule()` restores the task's saved DAIF wherever work
stealing or `CPU_AFFINITY_ANY` moves it: a masked-by-design task stolen
by CPU 0 still counts as IRQs on, and a task that started unmasked on CPU
0 is a masked caller in its ISRs and `irqsave` sections on any CPU. Such
a task is descheduled only at its own yields and takes no ISR while
masked in the kernel (an EL0 user task with the flag runs with IRQs on in
user mode, and an ISR taken from EL0 would count as IRQs on: #1456); on
these builds a secondary's idle loop waits with WFE and never
unmasks. The cost: an `irqsave` section inside a masked-by-design task
looks like its plain task context, so a `lock_yielding` there yields;
lockdep on the default builds (all tasks unmasked) catches that shape.
Kernel test: `test_rtlock_task_runs_masked_predicate`. This path has only
been built (`make kernel PLATFORM=JETSON_ORIN_NANO JETSON_HW_TICK=OFF`),
not run on a board. The gaps are tracked in #1456. In production images
`lock_irqsave` makes no call for this; only lockdep asks.

The back-off sleep is `task_backoff_sleep_ms` (`kernel/sched/task_sleep.c`),
not `task_sleep_ms`: it sleeps even with a wake pending and hands that
`task_sleep_wake` (`TASK_FLAG_WAKEUP_PENDING`) back for the caller's own
later wait instead of consuming it. A wake that ends the back-off sleep
early is handed back too: `task_sleep_wake` records it on the task as
`TASK_FLAG_SLEEP_WOKEN` under `sleep_queue_lock`, so it does not depend on
when the task runs again. Kernel tests
`test_rtlock_backoff_sleep_keeps_pending_wake`,
`test_rtlock_backoff_sleep_keeps_early_wake` and the pending-wake check in
`test_rtlock_high_waiter_lower_holder_same_cpu` (through `lock_yielding`).
A task that exits with a wake still pending does not pass it on: task
creation and `task_destroy` zero `flags`
(`test_rtlock_reused_slot_has_no_stale_flags`; before that, the next task
in the slot had its first `task_sleep_ms` return at once).

The guard (`RtGuard`) releases the lock on drop (and restores IRQs for
`lock_irqsave`), so `?` early returns cannot leak it. Panics compile to
`abort` (`Cargo.toml [profile.*] panic = "abort"`), so the guard does not
protect against unwinding.

Every place that touches `static mut` must hold the corresponding lock.
Mutable statics without a held lock are UB under the Rust memory model;
the compiler warns `static_mut_refs` on any unguarded reference.

**No other spin lock.** `make check-rust-locks` (run by `make test`,
`scripts/check-rust-locks.py`) matches across line breaks and rejects a
test-and-set (`compare_exchange[_weak]` on two literals or UPPER_CASE
constants such as `false, true`, `0, 1`, `FREE, HELD`; `swap` or
`fetch_or` of `true`, `1` or a constant), a `spin_loop()` wait, a
`*LOCK*: AtomicBool` static, a lock crate (`spin::`, `spinning_top`,
`lock_api`, `parking_lot`, `critical_section`, `LockedHeap`), a lock type
other than `RtLock` (`Mutex`, `RwLock`, `Spinlock`, ...), the kernel's C
`spin_lock*()` called over FFI, any other `.lock()` call, a `try_lock()`
inside a loop or loop condition (a busy wait lockdep cannot see), and two
`RtLock`s with the same class name (lockdep state is per lock, so a class
names one lock), unless `scripts/rust-lock-allowlist.txt` lists the file
and item with a reason. At module scope the item is the statement head
(`static NAME`, `use path::Item`). The allowlist holds the `RtLock`
implementation, one-shot flags and bounded waits that are not locks, and
the `#[cfg(test)]` host-test modules. The heap needs no entry since #1435:
its lock is an `RtLock` too (`rust::heap`, below). An entry that matches nothing
fails the check. One CAS shape is exempt without an entry: a release
`(true, false)` / `(1, 0)` whose result is discarded, `let _ =
X.compare_exchange(true, false, ..);` with the `;` right after the call;
in a loop or `if` condition, or with its result used, the same shape is
an inverted-polarity acquire and is flagged. The check is lexical; its
known misses (lowercase CAS operands, UFCS calls, `fetch_update`, a
ticket lock, a `try_lock` loop behind a helper) are #1457.

**Lockdep.** Under the `lockdep` cargo feature (on in the `make test`
kernels and in every host test build, off in production images;
`LOCKDEP=ON|OFF`) each acquisition records how its class is used:
*waited on with IRQs masked* (`lock_irqsave`, or `lock_yielding` called
with IRQs already masked) or *held with IRQs on* (`lock_yielding`, or a
`try_lock` with IRQs on). The first time one class has both, one line is
printed and the kernel keeps running:

```text
LOCKDEP: rust class=<name> held with IRQs on by a preemptible task (<how>, task <id>) and waited on with IRQs masked (<how>[, IRQs already masked], task <id>) (#1093)
```

`IRQs already masked` marks a waiter whose caller had IRQs masked (net_pump,
an ISR); the report prefers such a waiter when the class has one. Only a
CPU whose scheduler has not started (no current task:
`slm_task_current_or_none()` returns `UINT32_MAX`) is skipped. Idle tasks
have ordinary ids and are recorded, named by their idle flag
(`task 2 (idle)`); an ISR is recorded under the task it interrupted. The kernel test
`test_rtlock_netpump_path_irqs_masked` (`kernel/tests/test_rtlock.c`)
runs the real net_pump telemetry path once with IRQs on and once with IRQs
masked and fails if the report count moves. The test kernel's Rust boot
tests include a self-test
(`rust_lockdep_reports_preemptible_holder_vs_irqs_off_waiter`) that
triggers the report on a private class named
`lockdep_selftest.expected_report`; any other `LOCKDEP: rust` line is a
real finding.

### Locks reached from IRQs-off context (#1093)

A spin lock that leaves IRQs enabled lets its holder be preempted. If
kernel code with IRQs masked then spins on the same lock on that CPU,
the holder never runs again and the CPU hangs. On Jetson this took down
CPU 0, so the network and the serial shell died with it: `net_pump`
(pinned to CPU 0, inside the IRQ-masking lwIP core lock) read
model-memory and eviction stats for the 1 Hz telemetry publish, while
the telnet shell (also pinned to CPU 0) was preempted holding those
locks during `bench eviction-e2e`.

Before calling a Rust function from an IRQs-off path (the lwIP core
lock, `spin_lock_irqsave` sections, the GPU dispatch lock, ISRs), check
every lock it takes:

- **Short critical sections with no allocation:** `lock_irqsave`, as
  `msg_router`, `mm::model_mem`, `sched::xgb` and the inference queue do.
  Size any `Vec` before taking the lock, and move anything that would be
  freed out of the section and drop it after the guard (`sched::xgb`).
- **Locks held across long work** (an eviction policy consult, model
  inference, GPU dispatch): `lock_yielding` for task callers, and a
  `try_lock` that skips the data when busy for the IRQs-off reader
  (`mm::eviction::try_with_active_policy`).
- A class must not mix `lock_irqsave` with `lock_yielding` (or a
  `try_lock` from a task with IRQs on): that is the #1093 shape, and
  lockdep reports it.
- Do not allocate or free from IRQs-off context. The telemetry path uses
  `count_evictable_blocks`, not `snapshot_evictable_blocks().len()`.
  The heap's own lock is IRQ-saving since #1435 (`IrqSafeHeap` in
  `lib.rs`, class `rust::heap`), so an allocation there can no longer
  hang on a preempted holder, but a large free still lengthens the
  IRQs-off window; `sched::xgb` retires cascades so `predict` (IRQ
  context) never frees one (#1436). With the `heap_stats` cargo
  feature (test kernels; `make kernel HEAP_STATS=ON`) the heap records
  its longest lock section per alloc and free
  (`rust_heap_section_max_ns`; the `mem` shell command prints it,
  `mem heapmax-reset` clears it). Production images leave it off, so the
  allocator reads no clock there.
- The heap's IRQs-off section is not bounded. `linked_list_allocator`
  walks its hole list on every alloc and free, and the list grows as
  the heap fragments. Measured on jetson-nano-2 (UEFI-direct, production
  image of S5 round 2 `657bfcf3`, which recorded the stats in production,
  SLMOS sha256 prefix `b56eb010c6ec4785`), Qwen 2.5 1.5B Q4_K_M: after a
  load and one `slm ask`, alloc max 768 ns and free max 608 ns over
  1,259,442 heap operations; after one `slm unload` and a reload, free
  max **483,424 ns** (3,168,642 operations; alloc max still 768 ns).
  So a single free held IRQs masked for 0.48 ms on a fragmented heap.
  Before #1435 the same walk ran with IRQs on, under a lock a preempted
  holder could keep. No Pi 5 figure exists: pi-5-1 has no model to load,
  and nothing else in its production image fragments the heap. A bound
  needs a different allocator (#1511).
- Test-only lock hooks (holds, force-unlock rescues) go under the
  `boot_test_hooks` cargo feature (boot-test kernels only), never in
  production images; a rescue and the holder's release decide who
  clears the lock word through `sync::test_hold::Handoff`.
- The kernel UART lock is a real IRQ-saving cross-CPU spinlock on
  every platform. A Rust guard that calls `uart_puts`/`uart_printf`
  while held therefore nests `<rust lock>` → `uart_lock`; that is safe
  only because the UART code never calls back into Rust. Keep such
  guards IRQ-saving, as `msg_router` does.

The classes and how each is taken (#1104):

| Class (`RtLock::new`) | File | Taken with | Why |
|---|---|---|---|
| `msg_router` | `msg_router.rs` | `lock_irqsave` | published from IRQs-off paths (`net_pump` telemetry inside the lwIP core lock); short array scans; prints under it (UART lock nests inside) |
| `mm::model_mem` | `mm/model_mem.rs` | `lock_irqsave` | pool stats read by `net_pump` telemetry with IRQs masked (#1093) |
| `rust::heap` | `lib.rs` (`IrqSafeHeap`) | `lock_irqsave` | the global allocator: every alloc and free, from any context; a holder must not be preempted (#1435, #1441) |
| `sched::xgb` | `sched/xgb.rs` | `lock_irqsave` | `predict` runs from `assign_cpu` in IRQ context; O(1) sections; displaced cascades are retired, so `predict`'s drop never frees (#1436) |
| `sched::inference::queue` | `sched/inference.rs` | `lock_irqsave` | short slot-table and pending-list updates |
| `component::registry` | `component/registry.rs` | `lock_irqsave` | short scans of a fixed array; taken under `msg_router` in `msg_router_list` |
| `mm::eviction::registry` | `mm/eviction/registry.rs` | `lock_yielding`; `try_lock` for the stats read | held while a policy runs; IRQs-off telemetry read must not wait |
| `mm::eviction::store` | `mm/eviction/store.rs` | `lock_yielding` | clones and frees blob payloads; policy consults only |
| `mm::weight_cache` | `mm/weight_cache.rs` | `lock_yielding` | held across a scenario replay that allocates |
| `loader::registry` | `loader/registry.rs` | `lock_yielding` | clones graphs and weight tables, frees model memory |
| `inference::engine` | `inference/engine.rs` | `lock_yielding` | held across a whole inference |
| `inference::ops` | `inference/ops.rs` | `lock_yielding` | held across im2col/matmul on static scratch |
| `sched::inference::scratch` | `sched/inference.rs` | `lock_yielding` | held across a batched engine dispatch |
| `slm::registry` | `slm/registry.rs` | `lock_yielding` | `with_loaded_slm` closures run forward passes; load/unload allocate |
| `slm::session` | `slm/session.rs` | `lock_irqsave` | `rust_slm_session_busy` / `rust_slm_stop` must work with IRQs masked (`test_runner_parks_without_a_lock`); sections only move sessions, bump `Arc` counts or reset one (stores, `Vec<u32>::clear`). `unload_slm` takes it under `slm::registry` (#1865), so never take the registry lock under this one |
| `infer_stress.busy` | `lib.rs` | `try_lock` | one stress run at a time; a second caller gets -3 |

### FFI output buffers — prefer stack-local arrays over `static mut`

`rust_infer_bench`, `rust_infer_classify`, and `rust_infer_and_print`
each own a small (64 × f32 = 256 B) inference output buffer. Earlier
revisions held this as `static mut` and serialised concurrent callers
with an `FfiBusyGuard` busy-flag. The simpler, race-free approach used
here is to declare the output buffer as a local stack array:

```rust
static INPUT: [f32; 784] = [0.0; 784];      /* read-only, shareable */
let mut output: [f32; 64] = [0.0; 64];      /* stack-local, per call */
```

A 256 KB kernel-task stack (`STACK_SIZE`, `kernel/include/config.h`) absorbs the 256 B comfortably, and there's
no shared state to race over. Add new FFI entrypoints in this same
shape — keep input buffers `static` (immutable) and output buffers
local-stack.

### unsafe fn for raw-pointer escape hatches

`runtime/src/mm/eviction/store.rs::store_mut` and `store_ref` are
declared `unsafe fn` because they return a raw pointer to a slot in
a `static mut` array. The `unsafe` marker forces callers to
acknowledge that the lock must be held before the returned pointer
is dereferenced — a previous "safe fn" form materialised an
intermediate `&mut` reference that defeated the `addr_of_mut!`
discipline. When you write a similar helper that returns a raw
pointer derived from a `static mut`, mark the function `unsafe fn`
and use `addr_of_mut!(STATIC) as *mut T` arithmetic, never
`&mut (*addr_of_mut!(STATIC))[i] as *mut T`.

### Publish/ack deadlock avoidance

`msg_router::publish_internal` holds `MSG_ROUTER_LOCK` only while it
scans the topic/wildcard arrays and gathers target mailbox pointers.
The lock is released *before* the ack-wait loop — otherwise a subscriber
calling `msg_router_ack()` (which also acquires the lock) would
deadlock. Mailbox `ready`/`ack` atomics handle cross-CPU sync on the
individual slot; the lock is only needed for array-level consistency.

The release-before-yield discipline is pinned by the concurrency stress
tests (#67 / PRs #878 / #888 / #894): a publisher on one CPU and two
subscribers on two other CPUs round-trip 5 messages without deadlock
through this exact lock-release point. The same applies to two
concurrent publishers (different priorities) fanning out to a shared
subscriber. If you ever refactor `publish_internal` and accidentally
keep the guard alive across the `sched_yield()` call, every multi-CPU
publish/ack sequence wedges immediately — `kernel/tests/test_integration.c`
`test_msg_router_multi_subscriber` and `test_msg_router_priority_concurrent`
are the regression catch-points.

### Single-slot mailbox flow control (#869, reject-when-busy)

`Mailbox` carries a single set of `ready`/`ack`/`data` atomics per
subscription. `Mailbox::try_deliver` (formerly `deliver`) refuses to
write when the mailbox is busy — a prior message is still unacked
(`READY_FULL`) or another publisher is mid-write (`READY_WRITING`,
#1058) — and returns `false`. Two flavors of caller behavior follow:

- **`publish_internal` (ack-waiting):** if `try_deliver` returns
  `false`, the publisher bumps `FLOW_CONTROL_BUSY_RETRIES`, yields,
  and retries inside the same overall `ACK_TIMEOUT_SECS` budget. A
  slow subscriber spends the budget either in the busy-retry loop or
  in the post-deliver ack-wait — the publisher's `delivered` return
  value distinguishes "successfully sent" (was acked in time) from
  "subscriber never acked" (delivered=0).
- **`publish_internal_nowait` (fire-and-forget):** if `try_deliver`
  returns `false`, the publisher bumps `FLOW_CONTROL_NOWAIT_DROPS`,
  does NOT retry (caller asked for non-blocking), and excludes the
  failed target from the `delivered` return count. Pre-#869 this
  path silently overwrote the prior message; post-fix the caller is
  told the message didn't land.

The two counters are read via `msg_router_flow_control_stats(busy_out,
drops_out)` and reset by `msg_router_flow_control_reset()`. The shell
`msg stats` surfaces them so operators can distinguish "publisher
waited briefly" (busy retries > 0, drops = 0) from "data was lost on a
nowait path" (drops > 0).

This fix preserves zero-loss on the ack-waiting path and converts
silent loss to explicit, observable loss on the nowait path — the
contract a non-blocking publisher implicitly accepts. The queued-
mailbox redesign (option 1 in #869's scope comment) remains a future
option if measured publisher latency under contention proves too
high; it's a strictly larger change (per-mailbox ring + lock +
sequence counter) and isn't needed for the workloads in tree today.

Regression coverage:
- `kernel/tests/test_msg_router.c::test_publish_nowait_basic_contract`
  pins the new "no silent overwrite + nowait_drops counter increments"
  contract.
- `kernel/tests/test_integration.c::test_msg_router_same_mailbox_zero_loss`
  exercises two concurrent publishers writing to the same mailbox; the
  invariant is that publisher counts and subscriber-seen counts match
  exactly. QEMU's serial TCG hides the race window, so this test's
  primary value is on real Pi 5 / Jetson SMP hardware.

This is distinct from the LAST_RECEIVED ack-targeting case
(`msg_router_ack` clears the right mailbox when the component has
multiple mailboxes), which works correctly and is pinned by the
67c tests.

### Concurrent-publisher claim (#1058)

`try_deliver` used to check `ready == 0` and then write, as two
separate steps. `publish_internal` holds `MSG_ROUTER_LOCK` only across
the gather phase, so two publishers to the SAME topic with one
subscriber could both see the mailbox idle, both write, and the second
overwrote the first while both publishers counted the message as
delivered. This was documented here as a residual window that "the
workloads in tree today don't sustain"; it surfaced as the intermittent
`test_msg_router_same_mailbox_zero_loss` failure ("subscriber lost
B-payloads") on QEMU `make test AI_SCHED=ON` (#1058).

`ready` is now three-valued: `READY_IDLE` (0) → `READY_WRITING` (2) →
`READY_FULL` (1). A publisher claims the mailbox with a single
`compare_exchange(IDLE, WRITING)` before writing; the loser sees
`WRITING` or `FULL`, returns `false`, and retries like any busy
mailbox. Receive and ack only act on `READY_FULL`, so a mailbox
mid-write is invisible to the subscriber.

Two rules keep the claimed state from getting stuck or racing a reset:

- `try_deliver` masks IRQs (`slm_irq_save`) from the claim to the
  `READY_FULL` store. A publisher preempted inside that window and then
  destroyed (`slm.task_kill` removes any non-current task) would
  otherwise leave the mailbox `READY_WRITING` forever, with every later
  publish to it timing out as busy.
- `Mailbox::clear()` (unsubscribe / init) claims the mailbox the same
  way before zeroing it: it waits out an in-flight writer and CASes
  `IDLE`/`FULL` into `WRITING`. Otherwise a writer could finish into a
  just-cleared slot and a later subscriber reusing it would receive a
  stale message. A healthy writer holds the claim only across two
  short copies with IRQs masked. The wait is still capped at
  `CLEAR_WAIT_MS` (5 ms, timed with `timer_get_count`), because callers
  hold `MSG_ROUTER_LOCK` with IRQs masked: a claim that never completes
  (a writer destroyed while running on another CPU, or a store another
  CPU never observes, cf. #80 on Pi 5) would otherwise hang the whole
  router. On timeout the reset takes the mailbox over and logs
  `[msg_router] WARN: mailbox reset forced past a stuck write claim`.

Pinned deterministically by `mailbox_claim_self_test()` (Rust boot test
29, "mailbox claim rejects concurrent writer"), which also checks that
`clear()` resets a full mailbox and gives up on a stuck claim; the
cross-CPU integration test remains the end-to-end check.

Not changed: the `ack` flag is a single bit, so when two publishers
contend for one mailbox the ack one of them observes may belong to the
other's message. That only shifts which publisher is credited first;
every claimed message is still received and acked, so nothing is lost.
Per-message ack identity would need a sequence counter (the
queued-mailbox option in #869).

---

## SIMD

### `#[target_feature]` on unsafe NEON helpers

`unsafe` functions that use NEON intrinsics are annotated with:

```rust
#[cfg_attr(target_arch = "aarch64", target_feature(enable = "neon"))]
unsafe fn foo_simd(ptr: *mut f32, n: usize) {
    #[cfg(target_arch = "aarch64")]
    { use core::arch::aarch64::*; /* ... */ }
    #[cfg(not(target_arch = "aarch64"))]
    { /* scalar fallback */ }
}
```

`cfg_attr` applies `target_feature` only on aarch64, leaving the
function callable (via the scalar branch) on x86_64 test builds. NEON
is mandated by ARMv8-A, so the attribute mostly documents intent and
matches the explicit `+neon` in `.cargo/config.toml`.

### Hot loops: inline asm, not `vld1q_*` (#1544)

`aarch64-unknown-none` is `+strict-align`, so `vld1q_*` and `vst1q_*` compile
to one load or store per byte, assembled through general registers or the
stack. `opt-level = "z"` then moves pieces of the loop into
`OUTLINED_FUNCTION_*` calls. The results stay right and the loop runs several
times slower: the Q4_K kernel spent about 230 instructions around every 4
SDOTs. So a loop that matters is written like this:

- The whole loop is one `core::arch::asm!` block in an `#[inline(never)]
  unsafe fn neon_*`, loading whole vectors with `ld1`. `ld1` needs only the
  alignment of its element type: byte pointers (packed weights, quantized
  activations, GGUF bytes) use `{v.16b}`, which needs none, and `.8h` / `.4s`
  are used only on pointers from a `&[u16]` / `&[f32]`, which Rust aligns. An
  asm block is immune to both problems, so the target flags and
  `opt-level = "z"` stay as they are for the rest of the runtime.
- The block's `options` leave out `preserves_flags` if it compares (`subs`) or
  does FP or saturating arithmetic: on AArch64 the option covers FPSR as well
  as NZCV.
- A scalar reference (`*_scalar`) defines the result bit for bit: products
  rounded before they are added and a fixed order of additions. Other
  architectures run the reference. In NEON that means `fmul` + `fadd`. `fmla`
  is allowed only where every product is exact in F32, so that there is nothing
  to round: both factors widened from FP16 (at most 22 significant bits,
  `neon_kv_dot3`), or one of them a 6-bit weight (`neon_dot_q6_k`). The
  kernel's comment says why. The wrapper takes the FP16 values themselves or
  documents that its input must hold FP16 values.
- `exp` is `vec_ops::exp_scalar`, a polynomial that NEON can match: within
  1 ULP of `libm::expf` where the result is a normal number, and 0 where it
  would be subnormal. A change to it needs the exhaustive host test
  `exp_is_close_to_libm_for_every_input` (ignored by default).
- A safe wrapper checks every length before it passes pointers. Weights come
  from a file.
- A self-test called from `rust_run_tests` compares the two and returns how
  many values it compared (`fp16::SelfTest`).
- The function is listed in `scripts/check-neon-kernels.py`, which `make test`
  runs on the disassembly of the test kernel.

FPCR is 0 in every task (no code sets it; the context switch and the trap frame
save it), which `FCVTL` / `FCVTN` need for bit-exact FP16 conversion. The
`vld1q_f32` loops of the ONNX engine (`ops.rs`) still have the byte loads.

### `mathf` — scalar libm replacements (issue #141 workaround)

`runtime/src/inference/mathf.rs` provides no-libm scalar
implementations of the two libm functions whose code paths trigger
the rustc-LLVM f16 soften-operand crash on `x86_64-unknown-none`:

- `mathf::sqrtf` — bit-magic init + 3 Newton-Raphson iterations,
  ≤ 1e-6 relative error. Used by LayerNorm and RMSNorm.
- `mathf::tanhf` — Padé(7,7) rational approximation with hard
  saturation past `±4` (where the Padé numerator outgrows the
  denominator). Used by GELU. Tight to ~1e-6 inside `[-3, 3]`,
  growing to ~1.5e-5 toward the saturation boundary — well inside
  GELU's actual input range.

**`libm::roundf` and `libm::expf` are still allowed** — empirically
those don't trigger the f16 soften crash (the SLM decoder uses
`vec_ops::exp_scalar` instead, for its NEON kernels). If they ever do, the
same `mathf` pattern applies: write a scalar replacement and swap
the call sites in `ops.rs` and the matching reference in `lib.rs`
test code so bit-equality stays preserved.

The kernel-boot test suite (`rust_run_tests` in `lib.rs`) covers
`mathf::sqrtf` and `mathf::tanhf` against known values on every
platform, so a regression shows up in both ARM64 QEMU `make test`
and the x86-64 disk boot output.

Issue **#141** (closed 2026-04-16) was fixed by this workaround; it
can be removed once the upstream LLVM legalizer fix lands or libm 0.2
splits its f16 paths.

---

## Splitting an SLM op over the CPUs (#1170)

`inference::par` runs independent items of an op (matmul rows, attention heads)
on the CPUs that `forward_one` claimed for the step. The pool is C
(`kernel/src/cpu_par.c`, `docs/scheduler.md` "Loops split over the CPUs"). A new
op uses it by implementing the unsafe trait `par::Job`, whose contract must hold
at every call site:

- an item is computed whole by one lane, so the result has the same bits for any
  number of threads: never sum across items;
- outputs are stored, never added to, and overlap no input, because every item
  is done again after a worker was lost;
- scratch memory is per lane (`par::lanes()` parts);
- nothing the job points to is on the caller's stack: pass a kernel as a `fn`
  pointer and slices by value, not a closure that borrows locals;
- no lock, allocation, sleep or nested `par::run`.

`par::with_threads_for_test` runs an op split down to single items in host
tests, on real threads.

---

## Memory Management

### Allocator Initialization

The Rust heap is initialized by C during boot. Size is per-platform via
`RUST_HEAP_MB` in `<kernel/include/config.h>` (Jetson 1024 MB, Pi 5 256 MB,
QEMU/x86-64 4 MB). The KV cache and `ForwardScratch` from the SLM
forward path are the dominant consumers — see the comment block in
`config.h` for the per-platform sizing rationale.

A failed allocation in `vec![..]`, `resize`, `push`, `Box::new` and the like
panics, which halts the kernel. New code allocates a buffer whose size follows a
model, `--ctx` or other input with `try_vec::zeroed` / `try_vec::grow` (or
`try_reserve_exact`) and returns the failure to its caller. So far the SLM
session path does this: opening and configuring a session, and a prompt's
buffers (#1698, tested by `slm/oom_tests.rs`), and so do the tokenizer's lookup
tables at model load (#1744). The rest of model load, encoding a prompt and the
ONNX engine, among others, still panic (#1781).

```c
// In kernel/src/main.c
const size_t rust_heap_pages = (size_t)RUST_HEAP_MB * (size_t)256; /* 256 pages = 1 MB */
void *rust_heap = pmm_alloc_pages(rust_heap_pages);
rust_heap_init(rust_heap, rust_heap_pages * (size_t)4096);
```

After this, Rust can use `Box`, `Vec`, etc. (with `alloc` crate if added).

### Ownership Rules

- Memory allocated by C → freed by C (`slm_free_pages`)
- Memory allocated by Rust → freed by Rust (drop)
- Never mix allocators!

---

## Panic Handling

Rust panics are routed to C:

```rust
#[panic_handler]
fn rust_panic(_info: &PanicInfo) -> ! {
    static MSG: &[u8] = b"Rust panic!\0";
    unsafe { kernel_ffi::panic(MSG.as_ptr()); }
}
```

To test: `rust_test_panic()` (does not return)

---

## Building

The runtime is built automatically as part of `make kernel`:

```bash
make kernel          # Builds runtime then kernel
make runtime         # Builds runtime only
make runtime-clean   # Cleans runtime build
```

Debug vs Release:
```bash
make BUILD_TYPE=Release kernel  # Default (BUILD_TYPE ?= Release); optimized, LTO enabled
make BUILD_TYPE=Debug kernel    # dev profile: unoptimised, no LTO
```

On x86-64 the Makefile sets `RUSTFLAGS` for Release (`-C lto=thin`, #141),
which replaces the `rustflags` in `.cargo/config.toml`; a Debug build uses
that file's flags. Don't turn on SSE there: with this target's soft-float ABI
it miscompiles (#1248).

---

## Adding New FFI Functions

1. **Add C declaration** in `kernel/include/slm_ffi.h`
2. **Add C implementation** in `kernel/src/slm_ffi.c`
3. **Add Rust extern** in `runtime/src/kernel_ffi.rs`
4. **Add safe wrapper** in `runtime/src/kernel_ffi.rs`
5. **Update docs** in `docs/ffi.md`

---

*Last updated: 23 December 2026*
