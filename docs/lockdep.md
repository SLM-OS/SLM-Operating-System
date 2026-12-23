# Kernel locks and their checkers

This page covers the C spinlock, the rules for using locks in the scheduler, wake and IPC
paths, and the two run-time checkers: lockdep-lite (how spinlocks are used) and PD_WITNESS
(who writes the per-CPU `preempt_disabled` flag). Rust locks are in `runtime/CLAUDE.md`,
"Locks reached from IRQs-off context", and
[ADR 0011](adr/0011-two-language-lock-model.md).

## The lock itself

`spinlock_t` (`kernel/include/spinlock.h`):

| | ARM64 | x86-64 |
|---|---|---|
| Acquire | LDAXR/STXR loop, waiting in WFE | `__atomic_exchange_n` with `pause` |
| Release | STLR, then SEV | store-release |
| Before the MMU is on | Barriers only, no exclusion: exclusives fault on non-cacheable memory. `vmm_init()` sets `spinlock_hw_enabled` and the real path runs from then on, before any secondary CPU starts | not applicable |

`spin_lock()` does not mask interrupts and does not disable preemption.
`spin_lock_irqsave()` masks interrupts on the calling CPU, which also keeps the tick from
preempting the holder. `irq_save()` masks IRQ, and FIQ as well on a `PI5_FIQ_TIMER` build.

## Rules for scheduler, wake and IPC code

1. **Use `spin_lock_irqsave()` for any lock an interrupt handler can take.** The tick takes
   `sleep_queue_lock`, `rq_lock[]` and `steal_deque_lock[]` (`scheduler_tick()` calls
   `task_wake_sleepers()`, which calls `scheduler_wake_task()`). The same holds for a lock an
   interrupt handler only waits for: the tick's sleeper wake waits for `task->wait_lock`.
   Every wait's own lock and `wait_lock` are therefore held with interrupts masked.
2. **Take locks in this order**, and never in reverse:

   | Order | Lock | Notes |
   |---|---|---|
   | 1 | The wait's own lock: `queue->lock`, `mutex->guard` or `sleep_queue_lock` | Held across `task_wake_locked()`. The enqueue and the wake interrupt may come before its release (message queues) or after it (sleep queue, `pi_mutex`), but interrupts stay masked from `task_wake_locked()` until the task is queued ([#1772](scheduler.md#adding-a-blocking-wait)) |
   | 2 | `task->wait_lock` | Only operations on another task take it (kill, terminate, migrate), through `task_wait_lock_inspect()`, which also masks interrupts. A wake, and the `pi_mutex` fast path, only wait for it to be free (`task_wait_quiesce()`). Entering a wait does not look at it |
   | 3 | `rq_lock[cpu]` | Two at once only in `sched_migrate_task()`, lower CPU first, the second with `spin_lock_nested()` |
   | 4 | `steal_deque_lock[cpu]` | Never held together with an `rq_lock`: every path, stealing included, drops one before taking the other |

   `task_lock` (the task table) comes before `sleep_queue_lock`
   (`task_destroy_impl()`), so call `task_destroy*()` with no lock held. `pi_floor.lock` in
   `pi_mutex.c` is taken inside a mutex guard and nothing is taken inside it.
   `lua_state_slots_lock` in `lua_slm.c` comes before `rq_lock[cpu]`
   (`sched_call_while_stopped()`).
   In `ipc.c`, `ipc_state.lock` comes before a shared buffer's
   lock (`shared_buffer_destroy()`). Memory code has its own order, in
   [`mmu.md`](mmu.md#changing-kernel-mappings).
3. **Going against the order needs a trylock.** A kill already holds `wait_lock` when it needs
   the wait's lock, so the `*_kill_detach()` functions use `spin_trylock()` and the caller
   drops everything and retries.
4. **Never wait for another CPU's `on_cpu` while holding a lock.** That CPU's tick may need the
   lock ([ADR 0008](adr/0008-switch-in-window.md)).
5. **Never yield, sleep or block under a spinlock.** Lockdep reports it.
6. **Do not print under `wait_lock`, `rq_lock` or the GPU dispatch lock.** Return a status and print
   after unlocking.
7. **Only CPU c writes `preempt_disabled[c]`**, through `PD_STORE()`. PD_WITNESS checks it.

A per-CPU lock array is declared with `SPINLOCK_ARRAY` and indexed with `SPINLOCK_AT`, so that each
lock has its own cache line (#1263).

# Lockdep-lite

Lockdep-lite checks how the kernel uses C `spinlock_t` locks at run time and
prints one line for each problem it finds. It is a debug option (epic #1365,
component L2):

| Build | Default | Override |
|-------|---------|----------|
| Production image (`make kernel`, every platform) | OFF | `make kernel LOCKDEP=ON` |
| Boot-test kernel (`make test`, `make kernel-test`, both arches) | ON | `make test LOCKDEP=OFF` |

A production image with `LOCKDEP=ON` boots to the shell as usual and prints
reports on the console; it has no seeded violations and no end-of-run summary,
which belong to the boot-test kernel. CI builds one for every platform
(`debug-checks` cells, #1701).

Names used everywhere: Make variable `LOCKDEP=ON|OFF`, CMake option `LOCKDEP`,
C macro `CONFIG_LOCKDEP` (defined to 1 when on, undefined when off), Rust cargo
feature `lockdep` (passed to the runtime build when the kernel being built has
lockdep on; the C checks do not need it).

With `LOCKDEP=OFF` every hook is an empty macro and `spinlock.h` produces the
same code as before: production objects are byte-identical to a build without
lockdep (checked with a `__LINE__`-neutral object hash compare).

Code: `kernel/include/spinlock.h` (classes, wrappers), `kernel/include/lockdep.h`
(API), `kernel/src/lockdep.c`, tests in `kernel/tests/test_lockdep.c`.

## Checks

Each report is one console line:

```
LOCKDEP: <check>: <details naming the classes, CPU, task and call sites>
```

| Check | Fires when |
|-------|------------|
| `order-inversion` | a class edge A -> B (B taken while A is held) is new and B -> ... -> A was already seen: ABBA, or a longer cycle (the chain is printed) |
| `irq-unsafe` | one class is taken in IRQ context and also taken with IRQs enabled |
| `sleep-under-lock` | `yield()`, `task_sleep_ms()`, `pi_mutex_lock()` blocking or a cooperative preempt point runs while the caller holds a spinlock |
| `cross-cpu-unlock` | a lock is released on a CPU other than the one that took it, by a context that does not hold it (a task that migrated while holding the lock is its holder; its own unlock is not reported) |
| `held-at-exit` | a task calls `task_exit()` (or is destroyed) while holding a spinlock |
| `recursion` | a class is taken while the same context already holds that class with the same subclass |
| `internal` | a lockdep table or held-lock stack overflowed, or a task's saved entries did not fit the CPU's stack at switch-in (reported once) |

Every distinct class pair (order), class (IRQ, recursion), class and site
(sleep, unlock, exit) is reported once. No check halts the kernel. A same-lock
recursion is reported before the lock spins, then the CPU deadlocks as it
would without lockdep.

Counters for tests: `lockdep_report_count()`, `lockdep_report_count_of(check)`,
`lockdep_unlisted_count()` (reports that name no seeded test class) and
`lockdep_last_class(check, 0|1)`. The boot-test kernel prints
`[LOCKDEP] summary: ...` after the last suite and fails
`test_lockdep_no_unlisted_reports` if any report outside the seeded tests was
made.

## Classes

A class is a `struct lockdep_key`, a static object created at one source site
(a C23 `static` compound literal), so its address is unique per site:

- `DEFINE_SPINLOCK(x)`, `SPINLOCK_INIT_NAMED("x")`, `spin_init_named(l, "x")`:
  class `x`. Static locks use `DEFINE_SPINLOCK`.
- `SPINLOCK_INIT`, `spin_init(l)`: class keyed by the init site,
  `file.c:123`. Every lock initialised at that line (for example the lock of
  every IPC queue) shares the class, as in Linux.
- `lockdep_set_class(l, "name", flags)`: names a class at run time, one class
  per call site (`flags` is 0 outside the seeded tests). `rq_lock[]` and `steal_deque_lock[]` are named this way in
  `scheduler_init()`.
- A lock that was never initialised through any of these (zero-filled memory)
  takes the site of its first acquisition as its class, `anon@file.c:123`.

Nested instances of one class are allowed when the inner one is taken with
`spin_lock_nested(l, subclass)` or `spin_lock_irqsave_nested(l, subclass)`
(subclass non-zero); the recursion check compares class and subclass. With
`LOCKDEP=OFF` these are plain `spin_lock` / `spin_lock_irqsave`.

## Held-lock stack

Each CPU has a held-lock stack. An entry is pushed after the raw lock is taken
and popped before the raw unlock. Each acquisition gets a token (CPU and a
per-CPU sequence) stored both in the lock (`ld_owner`) and in the entry; an
entry whose lock no longer carries its token is stale and dropped (the lock
was released on another CPU, or orphaned by a `held-at-exit` report).

`spin_lock` does not disable preemption in SLM-OS, so a task can be switched
out while it holds a spinlock (tasks run with IRQs enabled since #1047, except on the secondary CPUs of Pi 5 and Jetson builds without `SECONDARY_PREEMPT`).
`schedule()` therefore moves the CPU's entries and its IRQ-context depth into a
per-task save slot just before `switch_to` and back when the task resumes, so
the stack always describes the context running on the CPU. A task that resumes
on another CPU brings its entries with it, so its own unlock there finds the
entry on the CPU's stack and is not a `cross-cpu-unlock`; only a context that
does not hold the lock, on another CPU, is reported. Test:
`test_lockdep_held_stack_follows_migrated_task` (a task takes a lock on CPU 1,
sleeps holding it with its affinity moved to CPU 2, resumes there, finds the
entry on CPU 2's stack and unlocks without a cross-CPU report).

IRQ context is counted per CPU by `lockdep_irq_enter()` / `lockdep_irq_exit()`
around the C IRQ/FIQ handlers (`vectors.S` on ARM64, `exception_handler()` on
x86-64). A timer IRQ that switches tasks from inside the handler (QEMU ARM64,
x86-64) saves the depth with the outgoing task.

## Scheduler locks and the sleep check

The sleep check runs at the voluntary entry points (`yield()`,
`task_sleep_ms()`, `pi_mutex_lock()` before it blocks, the cooperative preempt
point), not inside `schedule()`. Involuntary preemption from the timer is not
a sleep.

The scheduler's own locks are exempt by that placement, not by class: the
check runs before `schedule()` takes `rq_lock[]` or `steal_deque_lock[]`, and
`schedule()` releases the run-queue lock before `switch_to`, so the
scheduler's own acquisitions are never on the stack when a check runs. No
class is skipped: a caller that reaches a sleep point while holding any
spinlock, a scheduler lock included, is reported (an earlier version flagged
the scheduler classes and skipped them, which would have hidden a real
`yield()` under `steal_deque_lock`). Test:
`test_lockdep_scheduler_locks_exempt_by_placement_only`.

## Trylock and IRQ usage

`spin_trylock` cannot deadlock by waiting, so a successful trylock is pushed
on the held stack (later locks taken under it get edges from it) but adds no
order edge to itself. It does mark IRQ usage, as in Linux: a lock trylocked
with IRQs enabled is held, and an IRQ on the same CPU that spins on it
deadlocks just the same (test `test_lockdep_irq_unsafe_via_trylock_reported`).

A loop that spins on `spin_trylock` until it succeeds is a blocking
acquisition; `lockdep_spin_wait(l)` before the loop gives it the order and
IRQ checks of `spin_lock` (used by `uart_lock_ordinary()` in `kprintf.c` and by
`schedule()`'s `SWO_DIAG` lock-wait probe; test
`test_lockdep_spin_wait_gives_trylock_loop_order_edge`).
With `LOCKDEP=OFF` it is empty.

`spin_trylock`'s contract is strong (#1367): it returns 0 only when the lock
was seen held; on ARM64 it retries the LDAXR/STXR pair after a spurious STXR
failure. See the comment at `spin_trylock` in `spinlock.h`. Production and
boot-test kernels build one instruction sequence (`SPIN_TRYLOCK_ASM`); the
boot-test build only inserts the CLREX hook that
`test_spin_trylock_strong_under_stxr_failure` uses to force STXR failures, and
`make check-trylock-strong` (part of `make test`) disassembles the production
build for each ARM64 platform and checks that the STXR's failure branch goes
back to the LDAXR.

## Cost

QEMU suite time (from `Running kernel tests...` to the end of `make test`)
on a shared host with load average 5 to 17 (December 2026, #1365 L2,
second measurement after the review fixes):

| Arch | LOCKDEP=ON (s) | LOCKDEP=OFF (s) | Mean ON - OFF |
|------|----------------|-----------------|---------------|
| ARM64 | 115.3, 117.7, 114.7, 109.9, 110.0, 113.4 | 108.1, 107.9, 106.2 | +6.1 s |
| x86-64 | 64.5, 56.5, 58.6 | 64.0, 65.1, 54.2, 60.3, 59.2 | no measurable difference (-0.7 s) |

`TEST_TIMEOUT` is a hang guard, not a time budget: at the time of these
measurements the ARM64 suite ran within a few seconds of 120 s on a loaded
host, and one LOCKDEP=ON run was killed at 120 s while still making progress.
ARM64 therefore got 180 s, and 240 s since the suite grew (#1446); x86-64
kept 120 s until #1628 gave it 240 s too. Since 2026-12-23 both have 600 s, CI's
value.

Memory with lockdep on: about 370 KiB of BSS in `lockdep.c` (class table,
edge matrix and edge records, reported list, per-CPU and per-task stacks),
and `spinlock_t` grows from 4 to 24 bytes (owner token and two key
pointers). None of it exists with `LOCKDEP=OFF`.

# PD_WITNESS: who writes `preempt_disabled`

`preempt_disabled[c]` is 1 while CPU c is inside a context switch and 0 while a task runs there. While it is
1, c's tick does not schedule, so a wrong write from another CPU either blocks preemption on c or opens its switch
window. PD_WITNESS (#1287, `kernel/include/pd_witness.h`, `kernel/sched/pd_witness.c`) checks that at run time. Like
lockdep it is on in test kernels and off in production images, where its hooks are empty.

| Check | Holds when |
|---|---|
| W1 `resume`, W1F `first-run` | A task that has just been switched in, or runs for the first time, finds its CPU's flag at 1 |
| W2 `exit`, W2F `first-exit` | Right after it clears the flag, the flag is 0 |
| W3 `owner` | The CPU that stores to `preempt_disabled[idx]` is CPU `idx`. `PD_STORE()` makes the check for C code; `resched_trampoline` calls it from assembly |
| W4 `early-ret` | `schedule()` returning without a switch leaves the flag as it was when it took the run-queue lock |

Any violation outside the seeded self-test fails the test run. A violation prints the CPU, task, expected and
observed value and the store site (`PDW_SITE_*`).

**Shown to catch the defect on hardware (M4c).** The trampoline exists only on Pi 5 and Jetson, so its check needs a
deliberately broken kernel on a board. A build of `main` at fb9adae1 in which `resched_trampoline` sets another
CPU's flag (6fb54a8e) ran `test_preempt_flag_follows_migrated_task` 20 times on jetson-nano-2 on 2026-12-15: 935
unexpected reports, all from that store site (`PDW_SITE_TRAMP_SET`), and the run failed. The unbroken kernel gave 0
reports in all 10 suite boots on the same board. This proves the detector, not a fix. Evidence:
`docs/evidence/sched1-integration/hw/m4c-jetson-nano-2.txt` and `fix-proof/M4c-mutation.patch`.

**Blind spot.** The assembly check and the store both use `x0`; a bug that changed `x0` between the two would not
be seen.

Output format and the tests that force the windows: [`testing.md`](testing.md), "PD_WITNESS".

*Last updated: 23 December 2026*
