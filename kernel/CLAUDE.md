# Kernel-Specific Notes

Notes for working on the C kernel code.

---

## Critical Struct Layout Rules

### struct task Field Ordering

The offset of `context` in `struct task` is `TASK_CONTEXT_OFFSET` (0x20 on both architectures), defined once in `kernel/include/task_layout.h`. Both `kernel/arch/arm64/context.S` and `kernel/arch/x86_64/context.S` include that header, and so does `task.h`, where `_Static_assert(offsetof(struct task, context) == TASK_CONTEXT_OFFSET)` fails the build on ARM64 and x86-64 if the struct and the define disagree (#1365 L1). The `CTX_*` offsets inside `struct cpu_context` live in the same header and are pinned the same way.

**When adding a field to `struct task`:** nothing has to be kept in sync by hand. A field after `context` changes nothing. A field before `context` (or a resize of one) moves the offset, and the build stops at the assert; either put the field after `context` or update `TASK_CONTEXT_OFFSET` in `task_layout.h` (it must stay 16-byte aligned, which is asserted too). A wrong offset can no longer reach a context switch.

---

## Assembly/C Interface

### Struct Offsets in Assembly

**Issue:** Any other hardcoded struct offset in an assembly file must match the C struct layout. When a C struct changes, especially through alignment attributes such as `alignas(16)`, a hand-written offset goes stale and causes subtle bugs (typically corrupted registers, or alignment faults that jump to the exception vectors).

**Example:** Adding `alignas(16)` to a struct member inserts padding, shifting all subsequent field offsets.

**Prevention:**
- Follow the `task_layout.h` pattern: put the offsets in a header of `#define`s that both the `.S` file and C include, and pin each value with `_Static_assert(offsetof(...) == ...)` next to the struct
- Where that is not done yet, update the `.S` offsets with the struct and add a comment linking each offset to its C definition

**Example of the pattern:**
- `kernel/include/task_layout.h` — `TASK_CONTEXT_OFFSET` and the `CTX_*` offsets (assembler-safe, `#define`s only)
- `kernel/include/task.h` — `struct cpu_context`, `struct task` and the `_Static_assert`s
- `kernel/arch/arm64/context.S`, `kernel/arch/x86_64/context.S` — include `task_layout.h`

---

## C23 Freestanding Headers

In bare-metal code, only these standard headers are safe (no libc required):

| Header | Provides |
|--------|----------|
| `<float.h>` | Floating-point limits |
| `<iso646.h>` | Alternative operator spellings |
| `<limits.h>` | Integer limits |
| `<stdarg.h>` | `va_list`, `va_start`, `va_arg`, `va_end` |
| `<stddef.h>` | `NULL`, `nullptr`, `size_t`, `ptrdiff_t`, `offsetof` |
| `<stdint.h>` | `uint32_t`, `int64_t`, `uintptr_t`, etc. |

**C23 keywords (no header needed):**
- `bool`, `true`, `false` — boolean type and constants
- `alignas`, `alignof` — alignment specifiers
- `nullptr` — type-safe null pointer
- `static_assert` — compile-time assertions

**NOT safe:** `<stdio.h>`, `<stdlib.h>`, `<string.h>`, `<math.h>` — these require libc.

`#include <string.h>` in kernel code (and in the vendored Lua) resolves to
`kernel/include/string.h`, SLM-OS's own declarations. A function used
without a prototype there is implicitly `int`-returning: on AArch64 GCC
sign-extends the result (`sxtw`), which turns a pointer above 0x80000000
(all of Jetson's RAM) into `0xffffffff8xxxxxxx`. That was #1199 (`memchr`
in Lua's `string.find`); QEMU's RAM is below 0x80000000, so it never
showed there. Declare every libc-style function the stubs define, and keep
`-Werror=implicit-function-declaration` on third-party code built with
`-Wno-error` (the Lua target has it).

---

## C23 Strict Compliance

The kernel is compiled with `-std=c23 -Wpedantic` (no GNU extensions). This means:

**Use `__asm__` instead of `asm`:**
```c
/* Correct */
__asm__ volatile("wfi");

/* Incorrect - will not compile */
asm volatile("wfi");
```

**Use `__asm__` for register constraints:**
```c
/* Correct */
register uint64_t x0 __asm__("x0") = value;

/* Incorrect */
register uint64_t x0 asm("x0") = value;
```

**C23: `alignas` is now a keyword (no header needed):**
```c
/* C23 - alignas works directly */
alignas(16) uint8_t buffer[64];

/* _Alignas also still works */
_Alignas(16) uint8_t buffer[64];
```

**C23: Use `__VA_OPT__` for variadic macros:**
```c
/* Correct - C23 standard */
#define INFO(fmt, ...) uart_printf("[INFO] " fmt "\n" __VA_OPT__(,) __VA_ARGS__)

/* Incorrect - GNU extension, triggers -Wpedantic warning */
#define INFO(fmt, ...) uart_printf("[INFO] " fmt "\n", ##__VA_ARGS__)
```

---

## Cross-CPU Coherency (Pi 5 + Jetson)

Cortex-A76 (Pi 5) and Cortex-A78AE (Jetson) keep their L1 and L2 caches coherent in hardware for Normal Write-Back Inner Shareable memory, with no software enable; neither core has an SMPEN bit. CPU-to-CPU shared state (run queues, task table, `current_task`, steal deques, `sched_diag[]`, boot and init flags, preemption state) lives in ordinary cacheable memory and is protected by ordinary spinlocks. The decision and its evidence are in `docs/adr/0007-cross-cpu-coherency.md` (#1193). The earlier design assumed incoherent per-core L2 caches and moved that state into Non-Cacheable memory; it is described in `docs/archive/coherency-gauntlet/`.

**`cache.h` helpers** (`cache_clean`, `cache_invalidate`, `cache_clean_range`, `cache_invalidate_range`, `cache_discard_range`) issue DC CVAC / CIVAC / IVAC by VA plus DSB SY on Pi 5 and Jetson, and barriers only on QEMU and x86-64. They are required for device DMA (devices that do not snoop the CPU caches), page tables, and data read or written with caches off during boot (`secondary_mmu_*`). CPU-to-CPU shared state in WB Inner Shareable memory needs none: scheduler, task, SMP and IPC code do not call them, and new sharing code uses locks, `__atomic_*` acquire/release or `smp_*mb()` for ordering instead.

**DMA rule: DC CIVAC writes back dirty data before invalidating.** If the CPU holds a dirty line for a buffer a device has just written, `cache_invalidate()` first writes the stale CPU data to the PoC, over the device's data. Clean a DMA buffer before handing it to the device, and do not write it from the CPU while the device owns it.

---

## Non-Cacheable DMA Memory (Pi 5 + Jetson)

**NC region:** Platform-specific 2MB block mapped as MAIR index 2 (Normal Non-Cacheable, Inner Shareable) via L2 table entry in `vmm.c`. Reserved from PMM in `pmm.c`. `PLATFORM_HAS_NC_REGION` (`ncmem.h`, Pi 5 and Jetson) marks the platforms that have it. Its users are device DMA buffers (xHCI rings, MACB, CDC-ECM and USB bounce buffers, camera RCE) and the fixed-address `PI5_IRQ_DIAG` slots (`diag_pi5.h`). Do not put CPU-shared state in it: `kernel/tests/test_nc_axis.c` checks that run queues, the task table, `current_task`, `sched_diag[]` and the preemption state are cacheable WB Inner Shareable and outside the block, and that `ncmem_alloc` still returns NC memory.
- Pi 5: `0xFFE00000` (last 2MB of 4GB RAM)
- Jetson: `0xBDE00000` (last 2MB of region 1, before OP-TEE carveout)

**Allocator:** `ncmem_alloc(size, align)` in `kernel/include/ncmem.h` / `kernel/mm/ncmem.c`. Simple bump allocator, no free, starting after `NC_MEM_RESERVED_BYTES`. Used for permanent kernel-lifetime DMA buffers.

**Lock placement:** `rq_lock[MAX_CPUS]` and `steal_deque_lock[MAX_CPUS]` in `kernel/sched/sched.c` are separate cacheable arrays, not embedded in the structs they guard; take them through `rq_lock_irqsave(cpu)` / `rq_unlock_irqrestore(cpu, flags)` and `SPINLOCK_AT(steal_deque_lock, cpu)`. Pre-S4 the steal lock was embedded in `steal_deque_t`, which caused Pi 5's WORK_STEALING=ON boot to hang (#158) because concurrent pushes corrupted the deque. Acquire `steal_deque_lock[cpu]` before every `steal_deque_*` call; the deque's own API is lockless. See `docs/scheduler.md` §Work stealing for the full model.

**One cache line per per-CPU element (#1263):** an array of per-CPU locks or words on the scheduler, steal, wake or tick path must give every element its own 64-byte line, not just align the array: eight packed `rq_lock` words shared one line (one exclusives reservation granule), and in the R3 wake test kernel (`SWO_DIAG`) Jetson CPUs 4 and 5 waited up to 6.7 ms for their own free lock; with one line per element the waits were gone (figures and limits in `docs/scheduler.md` "Per-CPU data layout"). Declare lock arrays with `SPINLOCK_ARRAY` and reach elements with `SPINLOCK_AT(name, i)`; use the `percpu_*_t` cell types of `kernel/include/cacheline.h` (value in `.v`, e.g. `preempt_disabled[cpu].v`) or a `CACHE_LINE_ALIGNED` per-CPU struct (`sched_diag[cpu].tick`); declare each array in one header, never with a local `extern`; index from assembly with `CACHE_LINE_SHIFT` (`resched_trampoline` does). `CACHE_LINE_SIZE` lives only in `cacheline.h`. A new array goes into `kernel/tests/test_percpu_layout.c` (the test checks only the arrays listed there; nothing catches a new packed array that is not listed) and the audit table in `docs/scheduler.md` "Per-CPU data layout".

**Spinlock hardware mode (Pi 5 + Jetson):** Both platforms now share the same `spinlock_hw_enabled` runtime-flag model (set by `vmm_init` after MMU enable). Pre-MMU the flag is 0 and every `spin_lock_irqsave` falls through to a barrier-only path. Post-MMU it is 1, so LDAXR/STXR run for real and provide proper cross-CPU mutual exclusion on cacheable memory. Jetson previously defined `SPINLOCK_SKIP_LOCKING` unconditionally in `platform.h`, which silently turned every cacheable spinlock (PMM, task-table, rq_lock, steal_deque_lock) into a no-op. That surfaced as issue #166 — a `pmm_free_pages` free-list page fault during `bench stealing` with WORK_STEALING=ON, because multiple CPUs mutated the buddy free list without serialization. A cross-CPU critical section on Jetson uses a plain cacheable `spinlock_t` + `spin_lock_irqsave` (not barrier-only, not NC-embedded). The Pi 5 DC CIVAC lock-word flush (`SPINLOCK_DRAM_FLUSH`) is gone (#1193): Pi 5 runs the same LDAXR/STXR/STLR sequence as every other ARM64 platform.

**Cross-CPU dispatch status:** FULL. On April 16, 2026, `bench smp`, `bench stealing`, and all 15 integration tests then in `kernel/tests/test_integration.c` (16 today) passed on Pi 5 hardware when secondary CPUs woke as expected; #216, the boot-to-boot dormancy pattern that occasionally kept one or more secondaries from entering `schedule()` and knocked out unrelated multi-CPU tests, was closed on 2026-05-06. Timer-based preemption on secondary CPUs is hardware-driven on Jetson under default `JETSON_HW_TICK=ON` (PR #746/#755) and on Pi 5 under `SECONDARY_PREEMPT=ON COOP_PREEMPT=OFF` (PR #742), which has been the Pi 5 default since #777. Tasks are switched in with `DAIF.I=1`, and `task_entry_trampoline` unmasks IRQs before the entry function runs (#1047). Before #1047 nothing unmasked them (`spin_unlock_irqrestore` restores the saved, still-masked flags), so timer IRQs landed only in idle. Under HW-preempt builds the timer ISR now preempts running tasks via the ELR trampoline.

**`test_work_stealing_distributes_load` success criterion (December 22, 2026, #1747):** Five tasks are queued on CPU 1, each holding its CPU for one tick period. An attempt succeeds when any task ran on another CPU at any point of its run, and 5 of 8 attempts must succeed. The tick-long hold matters because queuing on CPU 1 wakes only CPU 1, and an idle CPU looks for work at its next tick. The threshold depends on the default rebalance interval (100 ticks), so the test clears any active rebalance blob first. It detects stealing that moves nothing, not stealing that works on only some CPUs. The number of distinct stealer CPUs is not checked: a single awake stealer can take all the tasks (#216).

**`sched_migrate_task` double-queue race (fixed April 16, 2026):** Between `task->assigned_cpu` read at the top and `rq_lock` acquire, a work-stealing thief on another CPU can pull the task from `old_cpu`'s queue onto its own. The original code then called `remove_from_cpu_queue_locked(task, old_cpu)` — which returned 0 silently because the task was no longer there — and followed it with `add_to_cpu_queue_locked(task, target_cpu)` unconditionally, linking the task into `target_cpu`'s queue while it was still on the thief's queue. Two CPUs then picked the same task and ran its entry wrapper on shared stack state. Fix in `sched.c`: check the `remove_from_cpu_queue_locked` return value; if zero, do not queue. (Until #1241 it then wrote `task->assigned_cpu = target_cpu`; that made `assigned_cpu` name a queue that did not hold the task whenever the thief had already queued it on a third CPU, so a later remove/terminate missed it. Since #1241 the function leaves `assigned_cpu` alone for a task it did not move and returns 1 ("not moved", `sched_set_task_affinity` retries); it re-checks the snapshot under the locks so that it follows a task already queued elsewhere, and holds `task->wait_lock` so a BLOCKED task's placement hint cannot race its wake; see the comment at the function.) Also added `smp_notify_cpu(target_cpu)` after the unlock so the target CPU reliably wakes from WFE even when the post-unlock broadcast SEV is missed. Once stealing succeeded reliably the race surfaced on every test run; before that it was hidden.

**Leaky tests that block CPU 1 (fixed April 16, 2026):** `task_destroy` silently refuses to reclaim tasks that are not in state `TASK_TERMINATED` (it warns and returns). Test loops that time out waiting for a task to run and then call `task_destroy` therefore LEAK the unterminated task into its target CPU's run queue. On Pi 5, `test_isolated_core_latency` was the worst offender — 10+ `lat_iso` tasks at `TASK_PRIORITY_HIGH` pinned to CPU 1 could accumulate and block every subsequent multi-CPU integration test. When writing or modifying a test that creates a task it expects to run to completion, ALWAYS `scheduler_terminate_task(t)` on the timeout branch before `task_destroy(t)`. The same pattern applies to any code that drops a task reference it expected to finish.

**Task slot reclaim: `on_cpu` and the zombie generation (#1213):** `TASK_TERMINATED` is published before the exiting CPU switches out, so an owner that sees it and calls `task_destroy` can be inside that CPU's `schedule()`/`switch_to()`. `task_destroy` therefore waits (load-acquire, 2 s bound) for `task->on_cpu == 0`, which the CPU that ran the task stores with release semantics after `switch_to` returns on the next task's stack (`sched_finish_switch`; `switch_to` returns the task it switched away from, and `task_entry_wrapper` passes it to `task_entry_trampoline`). The run-queue zombie reaper reclaims only through `task_destroy_gen(zombie, rq->zombie_gen)`, so a slot its owner already destroyed (and `task_create` may have reused) is left alone; `task_create` sets `TASK_READY` in the same `task_lock` section that claims a slot. Without these, the reaper's second destroy cleared a brand-new task's stack pointers mid-`task_create` and CPU 1 switched in with SP 0, and an owner that rebuilt the slot before the exiting CPU reached `switch_to` had its new context overwritten by that CPU's save (`task_exit: schedule returned!`). After `switch_to`, `schedule()` clears `preempt_disabled` for the CPU it is now on, re-read with `cpu_id()`, not the pre-switch id (#1229). Only CPU `c` writes `preempt_disabled[c]`; every C store outside `kernel/tests/` goes through `PD_STORE(cpu, val, site)` (`kernel/include/pd_witness.h`), and test kernels check the protocol with `PD_WITNESS` (on by default there, off in production; an unexpected report fails the suite, `docs/testing.md`). New code that reclaims, recycles or moves tasks must keep these rules. Never spin on another CPU's `on_cpu` while holding an `rq_lock`: the outgoing CPU's switch window is IRQ-open, and its tick handler takes other CPUs' rq_locks.

**Switch-in after release, pinned CPU id (#1234, #1242, ADR 0008):** `schedule()` never switches in a task (other than `current` or its own idle task) whose `on_cpu` it reads as 1 under its `rq_lock` (load-acquire, paired with `sched_finish_switch`'s store-release); it runs the next ready queued task or idle instead, and idle polls the waiting task's `on_cpu` lock-free and skips only its wait instruction (masked check-then-WFI on every idle branch that unmasks before waiting; a new idle branch must follow that rule). `schedule()` masks the tick's interrupt class before reading `cpu_id()` and keeps it masked until the unlock before the switch window; any per-CPU field it uses must come from that id, and code added to the prelude must not unmask or call `schedule()`. A path that makes a task runnable on another CPU needs no `on_cpu` check of its own; it must not wait on `on_cpu` while holding any lock. Details: `docs/scheduler.md` "Task Slot Reclaim"; debug trace: `SLOT_TRACE=ON` (`kernel/include/slot_trace.h`). `SWO_DIAG=ON` (#1262) dumps every CPU's scheduler state when an R3 iteration does not finish.

**Context-switch cost ledger:** a change to `kernel/sched/`, the context switch or the task lifecycle adds a row to `docs/perf/context-switch.md` (`bench context` before and after on Jetson (UEFI-direct) and Pi 5, the delta, who accepted it and why; rows before ADR 0018 were measured on Jetson kexec boots).

**Blocking waits and kill (#1147):** a task blocks only through `task_block_begin(self, kind, obj)` (under its wait's own lock; records `wait_kind`/`wait_obj`, then a compare-and-swap of `state` to BLOCKED that fails on TERMINATED) and is woken only through `task_wake_locked(t)` (under the wait's lock; sets `in_transit`, stores READY, then `task_wait_quiesce`: a full barrier and a wait until `t->wait_lock` is free) or the pi_mutex hand-off, which uses it. Neither path takes `t->wait_lock` (four lock pairs per `bench ipc same` round trip cost +145 ns on pi-5-1, sched-1 S3 r3). The operations on another task (`task_kill`, `scheduler_terminate_task`, `sched_migrate_task`) take `t->wait_lock` through `task_wait_lock_inspect()` (lock, then a full barrier); with the waker's barrier this is a store-buffering pair, so an inspector that reads BLOCKED keeps the task linked, `wait_obj` live and its hint ordered before the waker's enqueue until it unlocks (comment at struct task's `wait_lock`). `task_kill` (the shell's `kill` and Lua's `slm.task_kill`): a BLOCKED target is unlinked from its pi_mutex wait queue, the sleep queue or a message-queue wait list under that structure's lock (taken with a trylock, retried) and marked TERMINATED; a READY one is dequeued and a RUNNING one marked (compare-and-swap from RUNNING) under its rq_lock (`scheduler_kill_task`); a task that holds a pi_mutex is refused (the fast path adds to `pi_mutexes_held`, quiesces and re-checks TERMINATED, so this is exact). A task that finds itself TERMINATED where it would block or take a pi_mutex calls `task_die_killed()`. Lock order: wait lock → `task->wait_lock` → `rq_lock`. `scheduler_terminate_task` makes the same decision and detaches a BLOCKED task the same way (`task_detach_wait_locked`), so `scheduler_terminate_task` + `task_destroy` of an unfinished task (bench_kernel.c `reap_unfinished`, workloads.c) is safe; it does not refuse a pi_mutex holder, so prefer `task_kill` for a task that may hold one. Neither marks a READY task with `in_transit` set (a steal, rebalance or wake between dequeue and enqueue) TERMINATED: they retry until it is queued, backing off between attempts (`task_inspect_backoff`, so a waker in `task_wait_quiesce` sees `wait_lock` free; that wait is bounded only by the inspectors' own limits); a task they cannot settle in 1 s (or a BLOCKED task not linked where `wait_kind` says) is left as it is, so `task_destroy` refuses the slot. The detach functions never print (IRQs are masked under `wait_lock`): they return `TASK_DETACH_INCONSISTENT` and the caller prints once after unlocking. A new wait that sets `TASK_BLOCKED` must use these two helpers and add a case to `task_detach_wait_locked`, or a kill of its waiter leaves the dead slot linked (the next wake makes it READY again). A new mover that takes a READY task off one run queue and queues it on another later must set `in_transit` under the source rq_lock. Plain `state = TASK_TERMINATED; scheduler_remove_task; task_destroy` on another task is the #1147 bug; use `task_kill`. Kill references the task holds outside a wait (a pointer kept by a subsystem, a non-pi lock) are #1500. A shell session's task gives its session, connection, transfer file and Lua state back through the watch and the release task of `kernel/include/session_reap.h` (#1802; a cleanup callback alone is lost when the task that runs it is killed); a new resource that a session holds across a wait must be recorded where `shell_session_close_resources()` or the session's release finds it. Code that takes things a kill cannot give back (Rust guards, which never drop in a killed task) can run in a kill-deferred section (`kernel/include/kill_defer.h`, #1636; SLM prompts do, and so does an SSH session before login, `sshd_session_preauth()` in `kernel/net/ssh/sshd.c`, #1838: on a kill request it leaves the password queue, wipes its copy of the password, resets its connection, releases its slot and then ends; one that is stopped by force all the same leaves the slot, with the password copy in it, to the release task above): `task_kill_deferring()`, behind the shell's `kill` and Lua's `slm.task_kill`, turns a kill of a task inside one into a request the section polls, and the task ends at `kill_defer_exit()`, after its normal release. The wait is bounded (#1641): a task still inside after `KILL_DEFER_WAIT_MS` (5 s), or the bound the section set with `kill_defer_set_bound_ms()`, is killed with `task_kill()` after all, and `rust_slm_recover_killed()` gives back what it held; a new resource taken inside a section needs an owner that this function can check. A user-facing kill must go through `task_kill_deferring()`; raw `task_kill()` and `scheduler_terminate_task()` still stop a task inside a section at once.

**Snapshot/lock/recheck pattern for `task->assigned_cpu` reads (April 2026):** Anywhere a function reads `task->assigned_cpu` outside `rq_lock` to choose which CPU's queue lock to take, follow the pattern below. A concurrent work-stealing thief or `sched_migrate_task` on another CPU can change `assigned_cpu` between the read and the lock acquire, causing the wrong CPU's lock to be taken silently. `sched_migrate_task`, `scheduler_remove_task`, `scheduler_terminate_task` and `scheduler_kill_task` use this pattern; new code that touches `assigned_cpu` outside the lock must too. **Never write `assigned_cpu` of a READY task except while linking it into that CPU's queue under that CPU's rq_lock** (`add_to_cpu_queue_locked`): every remover trusts it under the lock (#1241, `kernel/tests/test_sched_lifecycle.c`). A matching `assigned_cpu` under the lock does not prove the task is on that queue: `sched_try_steal` and `sched_rebalance` dequeue under the old CPU's lock and enqueue later under the new one, so in between `assigned_cpu` still names the old CPU while no queue holds the task. Only the `remove_from_cpu_queue_locked` result proves it; act on that. A RUNNING task's `assigned_cpu` names the CPU it runs on (`scheduler_kill_task` relies on it); `task_set_affinity` on the caller itself therefore writes only `cpu_affinity`.

```c
for (int attempts = 0; attempts < 8; attempts++) {
    uint32_t cpu = task->assigned_cpu;
    if (cpu >= cpu_count) return;       /* defensive */
    irq_flags_t flags = rq_lock_irqsave(cpu);
    if (task->assigned_cpu != cpu) {
        rq_unlock_irqrestore(cpu, flags);
        continue;                        /* moved between read and lock */
    }
    /* ... do the work under cpu's rq_lock ... */
    rq_unlock_irqrestore(cpu, flags);
    return;
}
WARN("retry budget exhausted");          /* should be unreachable */
```

The 8-attempt bound is generous: each successful steal/migrate moves a task at most once per scheduling cycle, so retries succeed in 1-2 attempts in practice. `WARN` on exhaustion makes any pathological wedge visible. Regression coverage: `test_buffer_destroy_busy_keeps_slot` in `kernel/tests/test_ipc.c` exercises a related lock-ordering invariant.

**Locks of a CPU that may be dead (#1733, #1883):** `rq_lock` and `steal_deque_lock` of another CPU are taken through `rq_lock_remote()` / `remote_lock()` (`sched.c`), never with a plain `spin_lock`: a CPU that stopped with its own lock held never gives it back. They return false once the CPU has been offline with the lock held for `RQ_DEAD_LOCK_MS`; the queue is then closed for the rest of the boot, and the caller must have an answer for that. A CPU's own lock needs no such check. When PSCI says that a CPU is off, `cpu_died()` (`cpu_supervisor.c`) calls `sched_settle_dead_cpu()` once, which decides about every task that was on it. Code that waits for a task asks `task_is_over(t)` and does not work out from the CPU's state whether the task is lost. The slot of a task the scheduler ended stays until its owner destroys it, a `kill`, or a `task_create()` that finds no other (`enum task_slot_fate`), so an owner's pointer stays valid. The state of a CPU is `cpu_state(cpu)`; only `smp_set_cpu_state()` writes it.

**lwIP core lock (kernel/net):** lwIP runs `NO_SYS` and its raw API is not reentrant. Every lwIP raw-API call from task context (`tcp_*`, `udp_*`, `raw_*`, `dns_*`, `netif_*`, `httpc_*` — sshd's `wolf_io_send`, the listener start/stop paths, `net_ping`, `net_http_get_file`) and `net_poll`'s core-processing sections must be bracketed with `lwip_core_lock()` / `lwip_core_unlock()` (declared in `kernel/include/arch/sys_arch.h`). The lock is `irq_save`-based: nestable, callback-recursion-safe, and correct only because every lwIP caller is pinned to CPU 0 (invariant documented in `kernel/net/sys_arch.c`) — it serialises nothing across CPUs. Code already inside `spin_lock_irqsave` holds it implicitly. Never hold it across wolfSSH/scrypt crypto, `sleep_ms`, or `yield` — wrap only the lwIP calls themselves. Once `net_pump` is running, `LWIP_ASSERT_CORE_LOCKED()` WARNs on any unlocked call (`lwIP raw API called without lwip_core_lock`), so a new call site that forgets the lock shows up on the console and in `test_lwip_core_lock_held_by_task_context_paths`. Became necessary in #1065 once #1047 made running tasks preemptible.

---

## Task Stack Sizing — `STACK_SIZE` (May 2026)

`STACK_SIZE` in `kernel/include/config.h` is **256 KB** per task. Do
not reduce it without auditing the SLM forward path's call depth on
the workload that triggered the bump (Qwen2.5-1.5B-Instruct Q4_K_M
GGUF). A 64 KB stack — the previous default — was insufficient for
the full forward chain through 30 layers of attention + SwiGLU +
matmul kernels: a single large intra-frame allocation could decrement
SP past the bottom-of-stack canary in one go, landing the SP inside
the adjacent task's stack region. Symptom is a wild fault on the next
cooperative yield, far from the original cause. See PR #643.

The `MAX_TASKS * STACK_SIZE` worst-case PMM budget is now 16 MB
(64 tasks × 256 KB). Comfortable on every shipping platform; bump
the assertion in `config.h` if `MAX_TASKS` ever grows past 64.

**ARM64 IRQ trap-frame budget (PR #753):** Every IRQ entry on
ARM64 allocates `TRAP_FRAME_ALLOC` = **800 bytes** on the
interrupted task's kernel stack — 264 bytes for x0-x30 + ELR +
SPSR plus 528 bytes for the full FP/SIMD register file
(q0-q31 + FPCR + FPSR). The FP slots exist so AAPCS64 caller-save
clobbers inside `el1_irq_handler` /
`maybe_arm_resched_trampoline` can't corrupt the interrupted
task's q-regs (see save_regs in `kernel/arch/arm64/vectors.S`
for the rationale). Combined with the trampoline's own
~192-byte frame and any nested exception, expect a peak of
~1.5 KB consumed for IRQ machinery alone. Negligible against
the 256 KB per-task budget; flagged here so future stack-size
audits factor it in.

---

## Stack-Overflow Guard — save-side SP-range assertion (May 2026)

`schedule()` in `kernel/sched/sched.c` validates the **live SP
register** against `current->stack_base..current->stack_top` immediately
before every `switch_to`. On mismatch, the kernel panics with the
offending task's id, name, the live SP, and the expected range —
catches the class of stack overflows that the bottom-of-stack canary
(`TASK_STACK_CANARY_BYTES = 64`) misses (a frame large enough to
skip past the canary in one SP decrement leaves the canary intact
while corrupting the neighbor task).

The SP read is platform-gated:

```c
#if defined(PLATFORM_X86_64)
    __asm__ volatile("mov %%rsp, %0" : "=r"(live_sp));
#else
    __asm__ volatile("mov %0, sp"   : "=r"(live_sp));
#endif
```

Mirror this pattern (or call into a shared helper) for any new code
that needs to read SP cross-platform — the existing site is in
`schedule()`, plus `panic.c::dump_registers`.

The page-fault handler in `kernel/arch/arm64/exceptions.c` also
prints a per-task canary inventory (`task_canary_check_all_unlocked`)
inline with the GPR dump, covering the case where an overflow does
write through the canary region.

---

## Idle Task DAIF

The idle task's `msr daifclr, #2` (IRQ unmask) must be **inside** the `while(1)` loop, not before it. When idle is preempted by the timer ISR, ARM hardware masks IRQ on exception entry. `context.S` saves this masked DAIF into idle's context. On resume, the restored DAIF keeps IRQ masked. If the unmask is only at function entry, idle would loop forever in `wfi` with IRQ disabled.

**Pi 5 platform split.** Under the default `SECONDARY_PREEMPT=ON COOP_PREEMPT=OFF` build (PR #742, default since #777; EL2/VHE PPI 26 / CNTHP), all CPUs `daifclr` + `wfi` in idle and the timer ISR drives preemption per-CPU via the ELR trampoline. Running tasks are unmasked at task entry (#1047), so ticks also land while they run. Under the non-default cooperative build (`SECONDARY_PREEMPT=OFF`), CPU 0's idle task does `daifclr` + `wfi`, secondary CPUs use `wfe` only and rely on cooperative SEV wakes, and only CPU 0 unmasks at task entry.

**Jetson platform split (build-flag dependent).** Under the default
`JETSON_HW_TICK=ON` build (PR #746 + #755), CPU 0 idle does the standard
`daifclr; wfi` because PPI 26 (CNTHP) wakes it — same as QEMU.
Under `JETSON_HW_TICK=OFF` (cooperative fallback for stock-BL31 /
production-fused boards), CPU 0 idle falls through directly to
`yield()` without WFI: cooperative-only Jetson has no timer IRQ, so
a CPU 0 in WFI would never wake. The bug this guards against
surfaces under cooperative-only when the only ready task on CPU 0
(e.g. the serial-console shell, pinned to CPU 0 in `shell_start`)
calls `task_sleep_ms`: shell blocks, idle takes over, idle WFIs,
deadlock. Reproducer (cooperative-only): `lua-admin -e slm.sleep(500)`
on serial right after a boot. Telnet "fixes" it because
lwIP/`net_pump` activity yields on a secondary CPU and that yield
runs `coop_preempt_maybe_tick → scheduler_tick → task_wake_sleepers`,
which finds CPU 0's sleeper and wakes it. PR #739's spin-yield
remains the cooperative-fallback fix. Secondary CPUs WFE (woken by
cross-CPU dispatch SEVs) only under `JETSON_HW_TICK=OFF`; under the
default `JETSON_HW_TICK=ON` build they sleep in `wfi` like CPU 0
(`daifset #2; wfi; daifclr #2`) and wake on their own PPI 26 tick or on
the SGI_RESCHED that `smp_notify_cpu()` sends (#1396). See
`idle_task_func` in `kernel/sched/sched.c`.

---

## ARM64 Hardware Timer IRQs — patched BL31 + cooperative fallback

**Original blocker (still true on the stock Jetson BL31; on Pi 5 only
at EL1).** The GIC on Pi 5 and Jetson runs with two security states;
the Group register that routes a PPI to IRQ vs FIQ is owned by EL3
firmware and Non-secure writes are silently ignored.
- **Pi 5, kernel at NS-EL1:** the firmware's built-in BL31 delivered
  no hardware timer IRQs. Evidence:
  `docs/archive/investigations/pi5-preemption-resolution.md`.
- **Jetson, kernel at NS-EL2 with VHE (after a kexec), stock tegra234
  BL31:** no timer IRQs. Evidence:
  `docs/archive/investigations/jetson-preemption-investigation.md` —
  8-path empirical investigation confirmed every NS-accessible route
  was blocked (PPIs/SGIs/SPIs all Group 0, ICC_IGRPEN0 reads trap to
  EL3, SCR_EL3.FIQ=1 routes FIQ to EL3). This is why
  `JETSON_HW_TICK=OFF` exists for stock-BL31 boards.

On Pi 5 the blocker does not hold at EL2: with the kernel at EL2
(#683) the PPI 26 tick also arrives on the firmware's built-in BL31
(pi-5-2 ran the default build on it until its armstub was installed
on 2026-12-08; `bench irq` took 200 ticks on CPU 0 on 2026-12-07,
`docs/evidence/bench-1394/pi5-2-final-72581507.txt`; `docs/smp.md`
"Secondary-CPU Preemption").

**Resolution — patched BL31 + EL2/VHE per platform.**

- **Pi 5 (`tools/tfa-patches/0001-SLM-OS-Pi-5-IRQ-routing-patches.patch`,
  PRs #640/#641/#649, May 2026):** clears `SCR_EL3.IRQ/FIQ` for the
  NS context at BL33 entry and writes `GICD_IGROUPR[0]=0xFFFFFFFF`,
  restoring NS access to GIC group routing. Combined with the
  EL2/VHE pivot (#683) and the `cnthp_*_el2`-direct path in
  `timer.c` (PR #742), PPI 26 (CNTHP, the Hyp Physical Timer) now
  delivers per-CPU at EL2 via `VBAR_EL2`. At EL2 the patch is not
  needed for the tick (see above); `deploy/pi5/config.txt` still
  loads it as the armstub. **Default Pi 5 build ships
  `SECONDARY_PREEMPT=ON / COOP_PREEMPT=OFF`** (#777): the Makefile
  sets `SECONDARY_PREEMPT ?= ON` for `PLATFORM=RASPI5` and CMake
  defaults `COOP_PREEMPT` to OFF there. Running tasks are preemptible
  since #1047 (IRQs unmasked at task entry). The cooperative build
  needs both CMake spellings, because the deprecated alias also
  defaults to OFF and forces `COOP_PREEMPT` OFF:
  `make kernel PLATFORM=RASPI5 SECONDARY_PREEMPT=OFF
   EXTRA_KERNEL_CMAKE_ARGS="-DCOOP_PREEMPT=ON -DPI5_COOP_PREEMPT=ON"`.
- **Jetson (`tools/tfa-patches/0004-SLM-OS-Jetson-IRQ-routing-patches.patch`,
  PR #746, May 2026):** a narrower change against NVIDIA's tegra234
  BL31. It clears `SCR_EL3.IRQ` only, in `setup_ns_context`;
  `SCR_EL3.FIQ` stays set, because SDEI's RAS error reports need
  Group 0 FIQs routed to EL3. It puts the PPIs, not the SGIs, in
  Group 1 (`GICR_IGROUPR0 |= 0xFFFF0000`) from `tegra_gic_init`
  (primary CPU), `tegra_gic_pcpu_init` (secondary CPUs on warmboot)
  and `tegra_gic_restore` (resume). PPI 26 (CNTHP) delivers per-CPU to
  NS-EL2 via `VBAR_EL2`. **Default Jetson build now
  ships `JETSON_HW_TICK=ON / SECONDARY_PREEMPT=ON / COOP_PREEMPT=OFF`**
  (PR #755). Override with `make kernel PLATFORM=JETSON_ORIN_NANO
  JETSON_HW_TICK=OFF` for stock-BL31 / production-fused boards.
  Hardware verification on UEFI-direct: the default image reached
  `slmos>` on 20/20 cold `boot_test` boots on jetson-nano-2
  (2026-12-03, `docs/archive/structural/parity-2.md` C2; the earlier
  10/10 of 2026-05-09 was on the former kexec boot). Both lab
  Jetsons have the patched BL31; jetson-nano-1 was confirmed on
  2026-12-15 (`timer_handler_count` advancing at 100 Hz on a
  `COOP_PREEMPT=OFF` build).
- **QEMU virt (GICv2 without Security Extensions, #1051):** there is
  one CPU-interface view, and `gic_cpu_init` sets only `GICC_CTLR`
  bit 0 (EnableGrp0), so interrupts must stay in **Group 0** (with
  FIQEn=0 they signal as IRQ). `gic_dist_init` therefore writes
  Group 1 to `GICD_IGROUPR` only when `GICD_TYPER.SecurityExtn` is
  set. `GICD_IGROUPR0` (SGIs + PPIs) is banked per CPU and
  `gic_dist_init` runs only on CPU 0, so the old unconditional
  Group 1 write left CPU 0's timer PPI and every SPI undeliverable
  while CPUs 1-3 kept the reset Group 0: CPU 0 never took a timer
  IRQ under QEMU until this was fixed. `test_hw_tick_refreshes_last_tick`
  checks the test's own CPU 0 as well as CPU 1. With SPIs now really
  delivered on QEMU, the GICv2 `gic_include_cpu_in_spis()` (used by
  `sched_unisolate_core`) was made a true save/restore pair like the
  GICv3 one: it used to set the CPU's ITARGETSR bit on *every* SPI, so
  an isolate/unisolate cycle spread all SPIs onto that CPU (also on
  Pi 5). Pinned by `test_gic_include_does_not_add_unrelated_spis`.

**Cooperative fallback (`COOP_PREEMPT=ON`; Jetson under
`JETSON_HW_TICK=OFF`, opt-in on Pi 5).** `schedule()` checks
`CNTPCT_EL0` on every entry and synthesizes a `scheduler_tick()` call
whenever ≥10 ms has elapsed on that CPU since the last tick. See
`coop_preempt_maybe_tick()` in `kernel/sched/sched.c`. This drives
the AI scheduler, deadline boosts, migration, and `pit_ticks` /
`timer_handler_count` observability at yield points rather than
preemptively. The `PI5_COOP_PREEMPT` spelling is retained as a
deprecated Makefile/CMake alias for backward compatibility; source
code uses `COOP_PREEMPT` everywhere.

When a hardware tick runs alongside the cooperative one (Jetson with
`JETSON_HW_TICK=ON SECONDARY_PREEMPT=OFF`, which was the default until
#1050),
`timer_handler()` calls `sched_note_hw_tick(cpu)`, which resets that
CPU's cooperative deadline. The synthetic tick then fires only if the
hardware tick has been missing for a full period. Without it, once
#1047 unmasked IRQs at task entry, Jetson CPU 0 on that build counted
every period twice (twice the ticks of CPUs 1-5, so half-length
quanta). Regression test: `test_hw_tick_refreshes_last_tick` in
`kernel/tests/test_coop_preempt.c`.

**Diagnostics:** The `timdiag` shell command (`kernel/src/shell_sys.c`)
dumps live GIC and timer state on any ARM64 platform. Run after boot
to see the current group configuration. The command deliberately
skips `ICC_IGRPEN0_EL1` reads because stock TF-A traps them (causes
EC=0x18 exception on Jetson). Optional `timdiag fiq` argument runs
an additional FIQ delivery test — DO NOT use on Jetson, it writes
ICC_IGRPEN0 which crashes the EL3 handler.

**Consequences when `COOP_PREEMPT=ON` is the active path:**
- `pit_ticks` and `timer_handler_count` advance on all CPUs when those CPUs yield.
- A pure CPU-bound loop that never yields still monopolizes its CPU. The **`slm_preempt_point()`** macro in `kernel/include/preempt_point.h` is the policy fix: any in-tree loop that may iterate >1 000 times without a yielding primitive must call it on the back-edge. Cheap when the quantum hasn't expired (~5 instructions); falls into `schedule()` when ≥10 ms has elapsed. Compile-time no-op on non-`COOP_PREEMPT` platforms. See `docs/scheduler.md` §"Preemption Model" for the full policy. Retained as defense-in-depth even under hardware preemption — cheap when the quantum hasn't expired.
- `timer_get_count()` (CNTPCT_EL0) remains the authoritative wall-clock source for timeouts; see `hw_timeout_start()` / `hw_timeout_expired()` in `component_runtime.c`. Works regardless of IRQ delivery state.

**`sched_set_policy()` must hold IRQs disabled.** The function wraps
init/swap/shutdown in `irq_save`/`irq_restore`. Required for the
ELR-trampoline path (PR #98), which is now live on Pi 5 (default since
#777) and
Jetson (default with `JETSON_HW_TICK=ON`).

---

## Secondary-CPU preemption — `SECONDARY_PREEMPT`

The ELR-trampoline infrastructure (`kernel/sched/preempt.c`,
`resched_trampoline` in `kernel/arch/arm64/vectors.S`) is gated behind
the CMake option `SECONDARY_PREEMPT`. Default OFF for QEMU / x86-64;
default ON for Pi 5 (the Makefile sets `SECONDARY_PREEMPT ?= ON` for
`PLATFORM=RASPI5`, #777) and for Jetson under `JETSON_HW_TICK=ON` (the Makefile
sets `JETSON_HW_TICK ?= ON` for `PLATFORM=JETSON_ORIN_NANO`, which in
turn implies `SECONDARY_PREEMPT=ON COOP_PREEMPT=OFF`). When ON, timer
IRQs on secondary CPUs are deferred to task context via the trampoline
rather than calling `schedule()` from the ISR (which corrupts the
abandoned exception frame on real ARM64 hardware).

**EL0 code (#1673)** does not go through the trampoline. When the tick
interrupts EL0, `el0_irq` / `el0_fiq` call `preempt_el0_irq_exit()`
(`preempt.c`) after the handler has returned and before
`restore_regs`; it calls `schedule()` on the task's own kernel stack, as
`SYS_YIELD` does. The differences from `schedule()` inside the ISR: the
handler's C frames are gone, `lockdep_irq_exit()` has run, and DAIF is the
task's. (Not the EOI: every tick path sends it before `timer_handler()`.)
The evidence that it works is the runs on jetson-nano-1 and pi-5-1 in
`docs/evidence/el0-preempt-1673/`. The
task may return on another CPU, so nothing after that call may use a
per-CPU value read before it. Pi 5 and Jetson
builds without `SECONDARY_PREEMPT` (`JETSON_HW_TICK=OFF`, the
cooperative Pi 5 build) are not covered: an EL0 loop without system
calls can keep its CPU there. Tests:
`kernel/tests/test_el0_preempt.c`. The default QEMU kernel passes them
without the call; `make test SECONDARY_PREEMPT=ON` (CI job
`qemu-test-el0-preempt`) runs it, and
`scripts/check-el0-preempt-hook.py` checks each Pi 5 and Jetson kernel
that CI builds.

**Invocation:**

- `make kernel SECONDARY_PREEMPT=ON` — enable on any ARM64 platform.
- `make kernel PI5_SECONDARY_PREEMPT=ON` — deprecated alias; still maps
  to `SECONDARY_PREEMPT=ON`. Pi 5 Makefiles that use the old name keep
  working.

**Platform status:**

- **Pi 5:** **live on hardware as of May 2026.** TF-A (#134) and the
  EL2/VHE migration (#683) together restored hardware timer IRQ
  delivery on PPI 26 (CNTHP, the Hyp Physical Timer). Two fixes were
  needed to make the trampoline path itself work at EL2/VHE: (1)
  `timer.c` writes the timer via `cnthp_*_el2` directly under
  `PLATFORM_RASPI5` because `CNTP_*_EL0` accesses from EL2 with
  `HCR_EL2.{E2H,TGE}=1` are RES0 (only the `_EL1` register names get
  redirected to `CNTHP_*_EL2`); (2) `maybe_arm_resched_trampoline`
  accepts both EL1h (0x5) and EL2h (0x9) as kernel-mode SPSR values,
  since at EL2/VHE the interrupted context is always EL2h. The
  default build has shipped `SECONDARY_PREEMPT=ON` /
  `COOP_PREEMPT=OFF` since #777. A third fix, #1047, unmasks IRQs at
  task entry; before it, running tasks stayed masked and timer IRQs
  landed only in idle.
- **Jetson:** **live on hardware as of May 2026** (PR #746 + #752 +
  #753 + #755, default-on under `JETSON_HW_TICK=ON`). The trampoline's
  MPIDR fold was the second blocker after the BL31 GIC group fix-up:
  the legacy `(mpidr & 0xFF) | ((mpidr >> 8) & 0xFF)` collided on
  dual-cluster CPUs 4/5 (`MPIDR=0x10200, 0x10300`); the asm sites
  (in `vectors.S` `DIAG_BUMP_VEC` and `resched_trampoline`) and the
  matching C-side fold sites (`preempt.c`, `task.c`, `exceptions.c`,
  `sched.c`) now go through `cpu_logical_map[]` — the asm via the
  shared `ARM64_GET_LOGICAL_CPU` macro in `kernel/include/cpu_id_asm.h`,
  C via `cpu_logical_id()` in `<smp.h>`. `preempt_check_cpu_mpidr`
  remains as a boot-time invariant check (#137 / #647).
  **GIC affinity routing was missed in that pass and was fixed
  separately in #909** — `gic_set_affinity`,
  `gic_exclude_cpu_from_spis`, and `gic_include_cpu_in_spis` in
  `kernel/drivers/gic.c`'s GICv3 path were hardcoding `affinity = cpu`
  into `GICD_IROUTER`, which targets MPIDR{Aff0=cpu} — every Jetson CPU
  has Aff0=0, so the writes targeted nothing real and the `include`
  path corrupted SPI routing enough to crash the kernel during
  `test_suite_scheduler`'s isolation block. The fix resolves through
  `cpu_logical_map[]` and applies TF-A's `MPIDR_AFFINITY_MASK | IRM_PE`
  formula (`~/slmos-ref/tf-a/drivers/arm/gic/v3/gicv3_private.h:172`).
  The new GICv3 exclude path also records re-routed SPIs in
  `spi_excluded_by[cpu][]` so `include` can restore *exactly* the
  SPIs that were on `cpu` rather than the prior `count % (cpu+1) == cpu`
  formula that just stomped a fraction of IROUTERs. Any new GICv3-
  IROUTER write site must use `gic_irouter_val_from_cpu()` and call
  the existing `gic_wait_rwp()` helper after writes so callers
  observing the post-write effect (e.g. immediate `get_affinity`,
  back-to-back IRQ trigger) see the new value rather than a stale
  one held by `GICD_CTLR.RWP` (#942 hardening). Tests in
  `kernel/tests/test_gic.c` pin the round-trip and the post-write
  observability contract. Two follow-on
  fixes were needed before the trampoline path was hardware-stable:
  PR #752 added a NULL-safe entry guard to `maybe_arm_resched_trampoline`
  (Linux's xudc IRQ 198 was firing the moment `mmu_enable` unmasked
  IRQs, which since #1198 happens in `kernel_main` after `timer_init`
  instead, and dereferencing `reschedule_pending` before `preempt_init`
  allocated it — #750 root cause, manifested as a BL31 power-off
  via DFSC=0x17 / RAS), and PR #753 expanded the IRQ trap-frame to
  save the full FP/SIMD register file (q0-q31 + FPCR + FPSR, frame
  grew 272 → 800 bytes) so AAPCS64 caller-save clobbers in
  `el1_irq_handler` couldn't corrupt interrupted-task FP state.
  Hardware-IRQ delivery on Jetson under stock NVIDIA BL31 remains
  blocked; `JETSON_HW_TICK=OFF` retains the cooperative path for
  production-fused boards.
- **QEMU:** works today but rarely needed — QEMU's timer IRQ from an
  ISR doesn't crash the kernel, so the default direct
  schedule-from-ISR path is fine (`COOP_PREEMPT` is never compiled
  for QEMU).

The option was originally `PI5_SECONDARY_PREEMPT`; it was renamed
during the Jetson capstone Prereq #2 (commit `b820bee`) so Jetson
builds could compile the trampoline, which had been gated behind
`PLATFORM STREQUAL "RASPI5"`. See `docs/smp.md` §"Secondary-CPU
Preemption" for the full history.

---

## Cross-CPU notification — `smp_notify_cpu()`

Scheduler code calls `smp_notify_cpu(cpu)` to wake a specific CPU that
may have just gained work on its run queue. API in
`kernel/include/smp.h`, platform implementations split:

- **ARM64** (`kernel/sched/smp.c`, #1396): on builds whose idle loop
  WFIs on every CPU (`SMP_NOTIFY_SGI` in `smp.h`: QEMU virt, default
  Pi 5, default Jetson) `gic_send_sgi(SGI_RESCHED, cpu)`: SEV does not
  end WFI, so a SEV-only notify left the task waiting for the target's
  next tick (up to 10 ms). The SGI handler counts and sets
  `smp_wake_sgi_seen[cpu]`; the idle loop skips its WFI while that is
  set (read in the masked pre-WFI check, cleared before `yield()`), so an
  SGI taken while idle runs outside WFI is not lost; `yield()` schedules.
  A new idle branch that waits must use `idle_may_wait()` (`sched.c`) as
  its masked check: it tests that record, `switch_in_waiting` and the
  CPU's own run queue (a task a handler queued on its own CPU sends no
  SGI, #1558). Because an idle target now
  runs a task as soon as it is added, `scheduler_add_task()` hands the task
  over: read anything needed (its id) before the add, and release a task a
  test queued with `scheduler_terminate_task()` + `task_destroy()`, never
  `t->id = 0` (a running task's slot and stack get reused, and the target
  stops on the `switch_to` SP check). WFE-idle builds (stock-BL31 Jetson, non-preempt
  Pi 5) keep `sev`; never send an SGI on stock-BL31 Jetson (NS IRQs go
  to EL3). `gic_send_sgi` addresses GICv3 targets by
  `cpu_logical_map[]` affinity (dual cluster), and a GICv2 SGI's EOI
  must carry the IAR's source-CPU bits: pass `gic_acknowledge()`'s
  return value to `gic_end_interrupt()` unchanged. Why not idle in WFE:
  every `spin_unlock` SEVs, so WFE idle polls (#1226). Details:
  `docs/smp.md` "IPI / Cross-CPU Notification".
- **x86-64** (`kernel/arch/x86_64/platform_x86.c`): LAPIC IPI on
  `RESCHED_VECTOR` (49). The handler calls `schedule()` directly —
  not `scheduler_tick()` — so quantum accounting stays owned by the
  local timer. Inside the switch window (`preempt_disabled`, #1236) it
  must not call `schedule()`: it records the dropped kick in
  `smp_resched_ipi_dropped[cpu]`, and the idle loop tests that record
  (in `idle_may_wait()`) between `cli` and `sti; hlt` and skips the
  halt (#1396). A new x86 idle branch that halts must make the same test.
  Runs on the interrupted task's stack (IST=0), as does
  the LAPIC timer: a vector that can `schedule()` from the ISR must
  never use an IST stack, or the outgoing task's saved RSP points into
  the shared IST stack that the next interrupt overwrites (#237).
  IST1 is used only by #DF (vector 8), which halts and never schedules.

Both backends short-circuit self-notifications and out-of-range
`cpu` ids. Replaces the previous
`#if !defined(PLATFORM_X86_64) __asm__ volatile("sev") #endif` pattern
in `scheduler_add_task_to_cpu()`. Platform-specific wake logic no
longer leaks into `kernel/sched/sched.c`. See `docs/smp.md` §"IPI /
Cross-CPU Notification".

---

## x86-64 LAPIC post-kexec gotcha (April 2026)

`kernel/arch/x86_64/lapic.c`'s `lapic_force_xapic_mode()` runs at
the top of `lapic_init` and `lapic_percpu_init` to make the LAPIC
is in xAPIC (MMIO at `0xFEE00000`) mode no matter what the prior
boot environment left behind. Two relevant cases:

- **Fresh UEFI/GRUB boot:** APIC_BASE already has `EN=1`, `EXTD=0`.
  `lapic_force_xapic_mode` is a no-op (it early-returns).
- **Kexec from Linux with x2APIC enabled:** Linux's
  `lapic_shutdown()` disables the APIC via SVR but leaves
  `IA32_APIC_BASE.EXTD=1`. MMIO at `0xFEE00000` then returns
  `0xFFFFFFFF` (the window is inactive in x2APIC mode) and every
  downstream LAPIC read is garbage (typical symptom:
  `[LAPIC] Initialized ... ID=255, version=0xff` followed by a
  hang when `lapic_timer_setup` writes to dead MMIO).

The transition `x2APIC → xAPIC` has to go through the DISABLED
state per Intel SDM Vol 3A §10.12.5 Table 10-6. **Do NOT do the
`EN=0 → EN=1` toggle unconditionally** — some implementations
(verified on QEMU TCG) silently reject the re-enable, locking the
APIC out until RESET. The helper checks `EXTD` first and only
takes the toggle path when it's actually set; a healthy xAPIC
APIC is left alone.

Similar rule for timer calibration: `lapic.c` and `timer_x86.c`
prefer **CPUID leaf 0x15** (core crystal Hz) with **leaf 0x16**
fallback (base MHz) before touching PIT channel 2, because the
PCH on recent Intel boards disables PIT channel 2 post-kexec and
the busy-wait in the PIT path would otherwise hang forever. The
PIT fallback still exists but has a TSC-based ~200 ms timeout so
it can never hang. On any Skylake-or-newer host, CPUID 0x15
returns the numbers directly and PIT is never touched.

---

## x86-64 GA10x Falcon — Per-page IMEMT in PIO IMEM upload (April 2026)

`kernel/gpu/nvidia/falcon.c:falcon_pio_upload_imem` writes the
page-tag register `IMEMT` once at the start of the upload **and**
re-arms it whenever the byte index crosses a 256-byte boundary.

**Why both writes are needed.** The `IMEMC` AINCW bit auto-
increments the write *address* within a 256-byte page, but the
page tag is a separate register. Without per-page IMEMT updates:

- Non-secure ucode happens to keep working — the running firmware
  never re-validates the tag.
- HS-secure code (Booter Load on SEC2 is the immediate consumer;
  any future >256 byte secure FWSEC path too) silently fails: the
  HS-bootrom recomputes a signature over `(tag, code)` per page
  with the on-disk signature pinned to monotonic tags 0,1,2,...
  When every page reads back as page 0, the signature mismatches
  and the bootrom STOPs at the first instruction. CPUCTL ends up
  at `0x20` (STOPPED), MAILBOX0 still carries the input WPR meta
  (no booter-side response), and `falcon_wait_halted` times out.

Reference: nvgpu's `gk20a_falcon_copy_to_imem` mirrors this in
three sites in
`~/slmos-ref/nvidia/nvgpu-hal-falcon-falcon_gk20a_fusa.c`. SLM-OS
matches the pattern. Regression coverage in
`host-tools/gsp-harness/test_falcon.c`:
`test_pio_imem_multi_page_writes_tag_per_page` (4-page upload,
asserts 4 tag writes), `test_pio_imem_sub_page_writes_one_tag`
(252-byte upload, asserts 1), `test_pio_imem_exact_page_writes_one_tag`
(256-byte upload, asserts 1 — the boundary check fires AT the
crossing, not at the final word of the page being filled).

`falcon_pio_upload_dmem` does NOT need this — DMEM has no page
tag.

---

## x86-64 GA10x — SEC2 BROM aperture state (corrected April 2026)

**Retraction notice:** A prior version of this section claimed the
SEC2 BROM aperture stays priv-locked even under nouveau, citing
`peek BAR0+0x842200..220` returning `0xbadf5040` from both Linux
and SLM-OS post-kexec. That conclusion was based on **reading the
wrong offsets**.

`NV_PSEC2_BROM_BASE = 0x00841000` (`falcon.h:39`). The real Falcon-v4
BROM registers per `falcon.h:168-171` are:

- `FALCON_BROM_PARAADDR0 = 0x210` → absolute `0x841210`
- `FALCON_BROM_UCODE_ID  = 0x198` → absolute `0x841198`
- `FALCON_BROM_ENGIDMASK = 0x19C` → absolute `0x84119C`
- `FALCON_BROM_MOD_SEL   = 0x180` → absolute `0x841180`

`peek 0x53842200/210/220` (BAR0=0x53000000) hit BAR0+0x842200..220 =
`NV_PSEC2_BROM_BASE + 0x1200..1220` — **0x1000 above the real BROM
register window**, in unmapped space that always returns PRI poison.
The post-fail diagnostic in `nvidia_gpu.c` originally peeked
`BROM_BASE + 0x010 / 0x004` (also unmapped) and labelled the result
"SEC2 BROM MOD_SEL = 0xbadf5720" — same bug, same wrong conclusion.

**Source-read of nouveau confirms the real story.** `ga102_flcn_fw_boot`
(`~/slmos-ref/nouveau/nouveau-falcon-ga102.c:113-123`) writes the BROM
selectors via plain BAR0 MMIO at exactly the same `0x841180/198/19c/210`
addresses SLM-OS uses in `kernel/gpu/nvidia/bringup.c:710-716`. There
is no DMEMMAPPER fixup; the booter HS blob carries only the
`(fuse_ver, engine_id, ucode_id)` triple in its meta_data block
(`~/slmos-ref/nouveau/nouveau-gsp-ga102.c:41-92` `ga102_gsp_booter_ctor`).

**Phase 2 STOPPED root cause located + fixed (PR #289, 2026-04-18).**
The diagnostic added in PR #288 surfaced the actual bug on the next
hardware iteration: BOOTVEC was set to `os_code_offset` (= 0 = the
non-secure preamble at IMEM[0]) when it should be `apps[0].offset`
(= 0x100 = the secure entry point the HS-bootrom jumps to after
signature verify). With BOOTVEC=0, the bootrom verified the
signature successfully but jumped to the non-secure preamble and
immediately STOPPED (CPUCTL=0x20). All three pre-iteration
candidates (Falcon2 select PLM, engine_id mismatch, reset
sequencing) turned out to be false trails — the wrong one-line
field assignment is what only the runtime diagnostic could catch.

After the fix (`b->booter_boot_addr = img.apps[0].offset` in
`gsp_bringup_set_booter_layout`), Falcon executes booter code on
the next post-kexec attempt — CPUCTL drops from 0x20 to 0x00. The
booter then hangs waiting for valid `GspFwWprMeta` data, which
SLM-OS intentionally zeros (per `bringup.c:638-641`); populating
WprMeta correctly is the documented E4 boundary.

**Lessons for future GA10x bringup work:**

- The Falcon-select PLM dance only applies to engines with
  RISC-V cores (GSP). SEC2 has no RISC-V core so the no-op skip
  in `falcon_select_falcon_mode` is correct.
- BROM register reads/writes go to `BROM_BASE + 0x180/198/19C/210`,
  not the `+0x010/004` or `+0x1200..1220` offsets the original
  diagnostic was peeking. PR #288 has the corrected offsets.
- For HS booter blobs (R535 booter_load), BOOTVEC must be
  `apps[0].offset`, not `os_code_offset` — see OGKM
  `~/slmos-ref/nvidia/ogkm-kernel_gsp_falcon_ga102.c:278` and nouveau
  v2 `~/slmos-ref/nouveau/nouveau-falcon-fw.c:351`. Pinned in
  `host-tools/gsp-harness/test_bringup.c:test_booter_layout_*`.
- When source-reading converging-but-wrong candidates from
  multiple references (Jetson code, nouveau, OGKM), add a runtime
  diagnostic that exposes the parsed values FIRST. Three independent
  reference investigations agreed on a wrong answer here; the
  printed values were what made the actual bug obvious.

---

## x86-64 GA10x — GspFwWprMeta Stage A (April 2026)

After PR #289 unblocked Phase 2 (Falcon executes booter, CPUCTL=0x00),
the next observed failure mode was an infinite hang inside SEC2.
Booter validates `magic`/`revision`, then immediately walks
`sysmemAddrOfRadix3Elf` to find the GSP-RM ELF — and SLM-OS at that
point left the entire 256-byte WprMeta buffer zeroed, so the walk
NULL-deref'd silently (no MAILBOX0 update, no halt, just frozen
Falcon). Stage A populates the bare-minimum fields needed for
booter to walk the chain without faulting, then advance to a
*different* failure that reports a discrete MAILBOX0 status code.

**Layout pinning is load-bearing.** `kernel/gpu/nvidia/gsp_wpr_meta.h`
copies the struct definition verbatim from
`~/slmos-ref/nouveau/nouveau-r535-nvrm-gsp.h:417-555` and adds 11
`_Static_assert`s pinning sizeof + every field offset booter or
SEC2 reads directly. If a future maintainer reorders fields or
forgets a `uint64_t` somewhere, the build breaks instead of SEC2
quietly trashing GSP-RM state. Field offsets to remember:
`magic=0x00`, `revision=0x08`, `sysmemAddrOfRadix3Elf=0x10`,
`gspFwWprStart=0x70`, `gspFwWprEnd=0xa8`, `fbSize=0xb0`,
`verified=0xf8`. Total size **must** be exactly 256 bytes.

**Radix3 chain shape** (`gsp_radix3_fill_dummy_chain`): three 4 KB
DMA pages plus one dummy ELF page. L0[0] = L1 IOVA, L1[0] = L2
IOVA, L2[0] = ELF IOVA, every other entry zeroed. Single-entry
shape is the Stage A simplification — production GSP-RM ELF spans
many L2 pages and `sizeOfRadix3Elf` would be the actual ELF byte
length, not 4096. Reference: nouveau `nvkm_gsp_radix3_sg`
(`~/slmos-ref/nouveau/nouveau-gsp-r535.c:1656-1713`).

**What Stage A deliberately leaves zero.** Bootloader address +
size + offsets, signature address + size, heap fields, partition
RPC, ELF code/data sections. Booter is *expected* to halt with a
MAILBOX0 status code when it tries to use one of these — that's
the signal Stage A produces. If the post-iteration MAILBOX value
indicates "magic invalid" or "WPR2 mismatch" instead, the bug is
in Stage A's struct/constant values (FB size, WPR2 boundaries are
GA107-specific in `bringup.c`).

---

## Jetson GA10B — Ampere compute dispatch uses PCAS2_B (April 2026)

`kernel/gpu/nvidia/ga10b_bringup.c:ga10b_build_launch_kernel_pushbuffer`
emits `SEND_SIGNALING_PCAS2_B` (method `0x02C0`) with `PCAS_ACTION
= INVALIDATE_COPY_SCHEDULE` (`0xA`) as the dispatch-kick method.
**Do not "unify" this with the Turing-era `SEND_SIGNALING_PCAS_B`
(`0x02BC`) with `{INVALIDATE, SCHEDULE}` bits.** Using PCAS_B on
GA10B is the quietest failure mode in the GPU stack: PBDMA
consumes the pushbuffer, `GP_GET` advances, no dmesg error, no
fault notifier — but the dispatch never reaches the SMs. The
kernel silently does not run.

Source: `~/slmos-ref/mesa/mesa-nvk_cmd_dispatch.c:322-340` — NVK
branches on `cls_compute <= TURING_COMPUTE_A`:

```c
if (cls_compute <= TURING_COMPUTE_A)
    P_IMMD(p, NVA0C0, SEND_SIGNALING_PCAS_B,  {INVALIDATE, SCHEDULE});
else
    P_IMMD(p, NVC6C0, SEND_SIGNALING_PCAS2_B, INVALIDATE_COPY_SCHEDULE);
```

Ampere (`AMPERE_COMPUTE_B = 0xC7C0`) falls in the `else` branch.

Regression protection:
`host-tools/gsp-harness/test_ga10b_bringup.c:test_launch_kernel_pb_uses_ampere_pcas2_b`
pins both the method id (`0x02C0 / 4`) and the action value (`0xA`)
at build time. This test also decodes the opcode/subch/data fields
independently so a refactor that changes the HDR macros but keeps
the method/action combination still passes.

---

## Pi 5 SDHCI deferred bring-up + 50 ms settle delay (#414, April 2026)

`sdhci_create_bcm2712()` runs **post-scheduler-init only**, gated by
`boot_media_allow_creates()` (called from `kernel_main` right after
`scheduler_init`). It also busy-waits 50 ms before its first MMIO
touch (`BCM2712_EMMC2_SETTLE_US` in `kernel/drivers/sdhci.c`).

**Why both gates exist:**

- The VC firmware on `pieeprom-2024-09-23.bin` is still finishing the
  EMMC2 unlock at kernel handoff. AON GPIO (`0x107D517C00` —
  `sd_vcc_reg` pin 4, `sd_io_1v8_reg` pin 3), the property mailbox
  (`0x107C013880`), and `SDIO_CFG_*` are all reachable but produce an
  AXI fabric hang on the first read for ~50 ms. Empirically 50 ms
  works; 500 ms also works; 10 ms does not.
- The full bring-up (settle delay + AON regulator program + mailbox
  RPC + `sdhci_brcmstb_cfginit_2712` + CMD0/CMD8/ACMD41/CMD2/CMD3/CMD9)
  takes long enough that running it from the pre-scheduler VFS-init
  path made secondary CPUs miss `scheduler_is_initialized` and hang
  the boot. Deferring it past `scheduler_init` keeps the secondary
  bring-up window clean.

**Keep-alive ref.** `kernel/src/boot_media.c` initializes
`g_boot_media_refs = 2` after the first successful create — one ref
for the caller, one keep-alive ref pinning the device for the
kernel's lifetime. This stops the 50 ms / full-init cost from being
paid per acquire/release pair (e.g. `blob_autoload` walking several
FAT entries back to back). Without it, every release dropped refcount
to 0 and the device was destroyed and recreated.

**Diagnostic shell command.** `emmc-bringup` (RASPI5-only, in
`kernel/src/shell_sys.c`) calls `sdhci_pi5_bringup_now()` from the
shell. Useful for differentiating "boot-time firmware state is wrong"
from "hardware state is wrong" — if the shell-driven bring-up
succeeds while a future regression breaks the boot-time path, the
boot-time gate / delay needs adjusting; if both fail, suspect the
hardware path itself.

Regression coverage:
`kernel/tests/test_boot_media.c:test_suite_boot_media` exercises the
gate (`acquire` returns NULL pre-`allow_creates`), the keep-alive ref
(repeated acquire/release pairs invoke `boot_media_create` exactly
once), and the test-device override path that bypasses both gates so
existing fixtures keep working.

---

## UART Lock

The UART lock (`kernel/src/kprintf.c`) is a cacheable `spin_lock_irqsave` lock on every platform: a real cross-CPU lock once `vmm_init` sets `spinlock_hw_enabled` (barrier only before that, while only CPU 0 runs). Secondary CPUs may print through it; each call holds the lock for its whole line, so output from different CPUs interleaves by line, not by character. It used to be IRQ-disable-only on Pi 5 and Jetson, with a rule that secondaries do not print after boot; that rule went with the NC design (#1193, `docs/adr/0007-cross-cpu-coherency.md`). Fault dumps (`kernel/include/fault_dump.h`: `panic()`, the EL1 fault dump, the x86-64 exception dump, the SLOT_TRACE dumps) are serialized by a separate dump lock; the dumping CPU's own prints skip the UART lock and the dump holds the UART lock for its length when it can get it within 20 ms, so other CPUs' prints wait instead of splitting dump lines. An ordinary print waits only while the dump's holder keeps printing: once the holder has printed nothing for 50 ms (a hung or parked holder) prints go out without the lock. Every dump must call `fault_dump_end()` before it halts or parks, or the lock stays held. The lock is held with IRQs masked, so do not print from paths that must stay short under another IRQs-off lock (the GPU dispatch path, see the root `CLAUDE.md`). Under the GPU dispatch lock that rule is enforced: `scripts/check-gpu-lock-print.py` (in `make test`) and, with `LOCKDEP=ON` (test kernels), a run-time count of prints made by the lock's holder (`kernel/include/lockdep_gpu_uart.h`, docs/testing.md).

---

## Platform Abstraction

- Use compile-time `#ifdef` for driver selection (UART, timer)
- Platform-specific values go in `kernel/include/platform.h`
- See `docs/platform-abstraction.md` for full strategy

---

## Buddy Allocator (PMM)

The physical memory manager uses a buddy allocator (`kernel/mm/pmm.c`).

### Key Implementation Details

**Orders and Block Sizes:**
- Order 0: 1 page (4KB)
- Order 18: 262144 pages (1GB)
- Order 19: 524288 pages (2GB) - maximum (`MAX_ORDER` 19 in `kernel/mm/pmm.c`, `PMM_MAX_ORDER` in `kernel/include/pmm.h`)
- Total: 20 orders (0-19)

**Data Structures:**
```c
struct free_block {
    struct free_block *next;
    struct free_block *prev;  // Doubly-linked for O(1) removal
};

struct buddy_state {
    struct free_block *free_lists[MAX_ORDER + 1];  // One list per order
    size_t free_counts[MAX_ORDER + 1];             // Blocks free at each order
    // ... statistics
};
```

**Buddy Address Calculation:**
```c
// Two blocks are buddies if XOR gives the parent block address
uintptr_t buddy_addr = block_addr ^ (PAGE_SIZE << order);
```

**Allocation:**
1. Round request up to power of 2 (order = log2_ceil(count))
2. Search from target order up to MAX_ORDER for a free block
3. Split larger blocks recursively, adding smaller halves to free lists

**Freeing:**
1. Round count up to power of 2 to find block order
2. Reject the free unless every page of the range is allocated (first page free: double free, WARN; a free page further in, or a `BLOCK_RESERVED` page, one never given to the allocator such as a hole or a reserve: ERROR, #1574)
3. Check if the buddy is one free block of the same order: its first page's `block_state[]` byte is `BLOCK_FREE_HEAD | order`
4. If it is, remove it and merge into parent (order + 1)
5. Repeat until the buddy is not such a block or MAX_ORDER reached

**Free-list consistency (#1207):** "every page of the buddy range is free"
is not the merge test. Two smaller free blocks side by side satisfy it,
and merging with them unlinks a block from a list it is not on: the
count of that order goes down (underflows at zero), and a later
allocation finds a count without a list and splits from `PMM_ALLOC_FAIL`
(data abort, FAR = `&block_state[huge]`, x0 = -1). This sequence produces
#1207's signature in QEMU; it is not shown to occur on jetson-nano-2, and
the halt persisted with it fixed (3 of 20 Jetson kexec suite boots, before
ADR 0018). The head byte
is written only by `free_list_add` and cleared by `free_list_remove` /
`free_list_pop`; keep it that way in new list code. `pmm_add_region` adds
whole pages only (start up, end down). A count without a list now panics
by name. `PMM_CHECK=ON` (debug option, `docs/testing.md`) asserts all of
this per operation and walks the lists after every test suite.
`pmm_verify_free_lists()` (every build, no table) walks the lists and
prints a `[pmm-verify] FINDING` with the damaged block's bytes; test
kernels call it at each suite boundary and once a second from CPU 0's
tick. **#1207 on Jetson kexec (history, path removed in ADR 0018).** On
jetson-nano-2 kexec suite boots, listed free heads were zeroed 0x100000
to 0x120000 above the MNIST hand-off pushbuf at the first MNIST call,
where the inherited channel's first L2 flush ran. The inference (not
shown directly) was that the GA10B L2 still held dirty lines for buffers
Linux's nvgpu freed before the kexec; `ga10b_kexec_l2_flush_early()` ran
that flush before `pmm_init` until the kexec path was removed. A
UEFI-direct boot runs no nvgpu, so no Linux-owned L2 lines exist. The
rule that stays: any GPU-side cleanup of state a previous boot stage left
must happen before `pmm_init`.

**Statistics API:**
```c
void pmm_get_buddy_stats(struct pmm_buddy_stats *stats);
// Returns free_counts[], alloc_count, free_count, split_count, merge_count
```

### Firmware-supplied /memreserve/ ranges

`pmm_init` calls `pmm_add_region_split` (not the bare `pmm_add_region`)
for every memory region it adds to the buddy allocator. The wrapper
takes its reserve list from `pmm_collect_reserves()` (firmware
`dtb_get_memreserves()` entries, user reserves and the DTB blob) and
carves every reservation out of the region before adding the surviving
subranges. The carve is at byte bounds and is not page-rounded, so a
reserve that starts mid-page currently loses that page to the free
lists (#1276).

Two reserve encodings are honored — both produced by the same
`dtb_get_memreserves` call:

1. **FDT header reserve map** (`/memreserve/ <addr> <size>;` directive
   at DTS file scope). Standard format; `dtc` emits 16-byte entries
   (`uint64_t addr`, `uint64_t size`) at `off_mem_rsvmap`.
2. **Root-node `memreserve` property** (Pi 5 firmware convention).
   Property data is a sequence of `(uint32_t addr, uint32_t size)`
   cells — half the width. Pi 5 uses this for its VPU shared-memory
   carveout (typically 4 MB at `0x3fc00000`).

The pure carve helper `pmm_carve_reserves` lives in `kernel/mm/pmm.c`
and is exposed via `kernel/include/pmm_internal.h` for the regression
tests in `kernel/tests/test_pmm.c`. It handles unsorted reservation
lists, zero-size entries, reservations entirely outside the target
region, and reservations that fully swallow the region.

**The DTB blob is reserved too (#1244).** The blob's reserve map never
covers the blob itself. Pi 5 firmware puts it in low RAM, inside the
heap (kexec-tools placed it in the first free pages after the image on
the Jetson kexec path that ADR 0018 removed; UEFI leaves the Jetson DTB
above the RAM identity map). `pmm_collect_reserves`
appends the blob's page-aligned range (`dtb_get_blob_range()`: address
and `totalsize`, rejected above `DTB_MAX_BLOB_SIZE`, 2 MB) to the carve
list on every boot path that passes the blob to `dtb_parse` (Pi 5's
`x0`-NULL scan fallback does not, #1277). QEMU enters the ELF with x0 =
0; `dtb_qemu_find_boot_blob()` copies QEMU's blob from address 0 into the
kernel's BSS and that copy is what gets parsed (#1788), so its range is
inside the image and the carve is a no-op there. And
`pmm_init` ends with a free-list walk that prints `PMM: DTB at ... is
clear of every free block` or a `[WARN]` with the first overlapping
block (or, for a rejected header, `PMM: DTB at ... has no usable
totalsize`). `test_suite_dtb` re-parses the boot blob after its own test
blobs, so later suites see the real one. A new boot path that hands over
a DTB needs nothing more than `dtb_parse` before `pmm_init`. The arm64
header's `image_size` is `__kernel_end - _start` (`.bss` and boot stack
included); UEFI does not read it.

**Re-entry guard (PR #598):** `pmm_add_region_split` uses file-scope
scratch arrays (`pmm_split_*`) shared across calls. The "single-
threaded during boot" precondition is now enforced by an unconditional
`if (in_split) panic(...)` check at the top of the function — a
future caller that re-enters concurrently surfaces immediately rather
than silently corrupting whichever caller's split state is active.
The check is unconditional (not gated by NDEBUG via ASSERT) because
the function is called only a handful of times during boot.
Implicit regression coverage: `pmm_init` calls the function once per
platform region; a broken `in_split = false` reset would panic during
boot and every test in `test_pmm.c` would fail to even start.

### Testing

Tests in `kernel/tests/test_pmm.c` verify:
- Basic alloc/free
- Power-of-two rounding
- Block splitting creates correct buddies
- Coalescing enables larger allocations (run with the order-0 list drained; a Jetson kexec boot, removed in ADR 0018, had ~100 free single pages, which made the undrained proofs fail on every Jetson kexec suite boot, #1109)
- Free-list consistency: no merge with a split buddy range, no listing of a partial page, no free over a free page (#1207)
- Exhaustion and recovery
- Mixed workload stress
- `pmm_carve_reserves` (memreserve carve helper) — 11 cases including
  Pi 5's actual VPU carveout, multiple reservations, edge cases at
  region/reservation boundaries, zero-size and unsorted entries

`kernel/tests/test_dtb.c` covers the DTB-side parsers (FDT header
reserve map vs root-node `memreserve` property, `/chosen` entropy,
`/chosen/bootloader` metadata).

---

*Last updated: 17 December 2026*
