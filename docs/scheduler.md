# SLM-OS Scheduler

This document describes the deadline-aware scheduler implementation in SLM-OS, designed for AI inference workloads on heterogeneous ARM systems.

## Overview

The scheduler uses a **hybrid priority/deadline** approach:
- Fixed priority base (8 levels)
- Deadline boost for time-critical tasks
- Core affinity hints for big.LITTLE systems

```
┌─────────────────────────────────────────────────────────────────────┐
│                        Scheduling Architecture                       │
├─────────────────────────────────────────────────────────────────────┤
│                                                                      │
│   Rust helper (runtime/src/sched/deadline.rs; no kernel caller)     │
│   ┌─────────────────────────────────────────────────────────────┐   │
│   │  schedule_slm_task()  →  SchedulingHint                     │   │
│   │  - Deadline analysis                                         │   │
│   │  - Working set heuristics                                    │   │
│   │  - Core affinity suggestions                                 │   │
│   └─────────────────────────────────────────────────────────────┘   │
│                              │                                       │
│                              ▼ FFI                                   │
│   C Kernel Layer (kernel/sched/)                                     │
│   ┌─────────────────────────────────────────────────────────────┐   │
│   │  Pluggable Policy Interface (sched_policy.h)                │   │
│   │  ┌──────────────┐ ┌──────────────┐ ┌──────────────┐       │   │
│   │  │  heuristic   │ │   ai_mlp     │ │   ai_ppo     │       │   │
│   │  │ (default)    │ │ (AI_SCHED)   │ │ (AI_SCHED)   │       │   │
│   │  └──────────────┘ └──────────────┘ └──────────────┘       │   │
│   │  ┌──────────────┐ ┌──────────────┐                        │   │
│   │  │   ai_xgb     │ │   ai_hailo   │                        │   │
│   │  │ (cascade)    │ │ (NPU offload)│                        │   │
│   │  └──────────────┘ └──────────────┘                        │   │
│   ├─────────────────────────────────────────────────────────────┤   │
│   │  Scheduler Core (sched.c) — unchanged                       │   │
│   │  - Per-CPU Run Queues (priority-ordered)                    │   │
│   │  - Priority boost based on deadline proximity               │   │
│   │  - Context switch on timer tick                             │   │
│   │  - Task migration between CPUs                              │   │
│   └─────────────────────────────────────────────────────────────┘   │
│                                                                      │
└─────────────────────────────────────────────────────────────────────┘
```

## Preemption Model

SLM-OS supports two preemption mechanisms, selected at compile time per
platform. New code does not need to think about which one is active —
both converge on "the scheduler gets a chance to run on the per-CPU
quantum boundary" — but library and inference code that runs CPU-bound
loops needs to be aware of one rule (the **preemption-point policy**
below).

### Hardware timer IRQ — preferred

When the GIC delivers a per-CPU timer PPI to the kernel — PPI 30
on QEMU, PPI 26 (CNTHP, the Hyp Physical Timer) at EL2/VHE on
Pi 5 and Jetson — or the LAPIC timer vector on x86-64, every task
is preempted asynchronously at the quantum boundary regardless of
what it is doing. This is the model on **QEMU virt**, **x86-64**,
**Jetson Orin Nano** (default under `JETSON_HW_TICK=ON` with
the patched tegra234 BL31 from
`tools/tfa-patches/0004-SLM-OS-Jetson-IRQ-routing-patches.patch`),
and **Raspberry Pi 5** (default since #777:
`SECONDARY_PREEMPT=ON COOP_PREEMPT=OFF`; the patched BCM2712 BL31
from `tools/tfa-patches/0001-*` is installed as the armstub, but at
EL2 the tick also arrives on the firmware's built-in BL31, see below).

On Pi 5 and Jetson this only holds since #1047. Tasks are switched in
with IRQs masked (`DAIF.I=1`) so a tick can't land mid-restore, and
before #1047 nothing on the task path unmasked them, so ticks landed
only while idle ran. `task_entry_trampoline` now unmasks IRQs before
the task's entry function runs (on every CPU under `SECONDARY_PREEMPT`,
CPU 0 only otherwise); see `docs/smp.md` §"Task Initial DAIF".

With `SECONDARY_PREEMPT` the tick only marks a reschedule as pending, and
`schedule()` runs once the interrupt handler has returned: through
`resched_trampoline` if the tick interrupted kernel code, from
`preempt_el0_irq_exit()` if it interrupted EL0 code (#1673; see
`docs/smp.md` "Secondary-CPU Preemption"). Before #1673 nothing did that for
EL0 code on Pi 5 and Jetson, so an EL0 loop without system calls kept its CPU.

### Cooperative preemption (`COOP_PREEMPT`) — fallback

Selectable on **Jetson** (via `JETSON_HW_TICK=OFF`) for boards that
do not have the patched BL31, and on **Raspberry Pi 5** as a non-default
build (`SECONDARY_PREEMPT=OFF` with
`EXTRA_KERNEL_CMAKE_ARGS="-DCOOP_PREEMPT=ON -DPI5_COOP_PREEMPT=ON"`;
both spellings are needed because the deprecated alias also defaults
to OFF on Pi 5). The stock tegra234 BL31 leaves the GIC PPI Group
register in EL3-only state with `SCR_EL3.IRQ/FIQ` routed to EL3,
so hardware timer IRQs never reach NS-EL1/EL2 on Jetson — see
`docs/archive/investigations/jetson-preemption-investigation.md`.
On Pi 5 the stock firmware blocked them only while the kernel ran at
NS-EL1
([`pi5-stage25-irqtest-findings.md`](archive/investigations/pi5-stage25-irqtest-findings.md));
at EL2 the tick also arrives on the firmware's built-in BL31 (pi-5-2,
2026-12-07, `bench irq` 200 ticks,
[capture](evidence/bench-1394/pi5-2-final-72581507.txt); see
[`smp.md`](smp.md) "Secondary-CPU Preemption"), so the cooperative
build is not needed for a stock Pi 5.

`schedule()` calls `coop_preempt_maybe_tick()` on every entry: it
reads `CNTPCT_EL0`, compares against the per-CPU 10 ms deadline, and
synthesizes a `scheduler_tick()` call when the quantum has expired.
This drives the AI policy, deadline boosts, migration decisions, and
the `pit_ticks` / `timer_handler_count` observability counters.

The deadline is shared with the hardware tick: on builds that have
both (Jetson with `JETSON_HW_TICK=ON SECONDARY_PREEMPT=OFF`, the default
until #1050), the timer ISR resets it through
`sched_note_hw_tick()`, so each 10 ms period produces one tick rather
than two (#1047).

**Consequence:** the scheduler intervenes **only when the running task
calls `schedule()`** — voluntarily via `yield()` / `sleep()`, or
implicitly via a primitive that blocks or polls with `yield()` (a
contended `pi_mutex`, a message-queue wait, console input). A task that runs a tight CPU-bound loop with no
yielding call monopolizes its CPU until exit. The
**`slm_preempt_point()`** macro is the policy-level fix.

### `slm_preempt_point()` — voluntary preemption points

Defined in `kernel/include/preempt_point.h`. On `COOP_PREEMPT`
platforms the macro expands to a small helper that does:

1. Bump `slm_preempt_point_calls` (diagnostic counter).
2. Bail out if the current CPU has `preempt_disabled` set.
3. Read `CNTPCT_EL0`. Compare against the per-CPU coop deadline.
4. Return immediately if the quantum has not elapsed (~5–8
   instructions on the not-due path, branch not taken).
5. Otherwise call `schedule()` — which itself runs
   `coop_preempt_maybe_tick()` and may switch to a different
   runnable task. Bumps `slm_preempt_point_schedule_calls`.

On non-`COOP_PREEMPT` platforms the macro expands to `((void)0)`.
Call sites can therefore be unconditional.

#### Preemption-point policy (mandatory for in-tree code)

Any in-tree loop that may iterate **more than ~1 000 times** without
calling a yielding primitive (`yield()`, `sleep_*`, a blocking message
receive, `task_exit`; spinlocks and UART output do not yield) **must** call `slm_preempt_point()` on its back-edge. The macro
is cheap enough that "when in doubt, add it" is the right call —
adding one preempt point per back-edge has no measurable cost on the
hot path.

**Hard restriction — DO NOT call `slm_preempt_point()` from inside a
spinlock-held region.** SLM-OS's `spin_lock` and `spin_lock_irqsave`
do not bump `preempt_disabled[]`, so the macro would fall into
`schedule()` with the lock still held. A second task on the same CPU
that contends the lock would spin forever (spin loops do not call
`slm_preempt_point()`), single-CPU-deadlocking the kernel. Lock-held
poll loops that need the scheduler to make progress are a separate
problem — convert them to a sleep-based wait instead.

Examples already following the policy:

- `kernel/tests/test_integration.c:delay()` — lock-free `nop` loop;
  one preempt point per iteration.

Reviewers looking at long loops should ask three questions:
1. *What's the worst-case iteration count?*
2. *Is there at least one yielding call (or preempt-point) inside the
   loop body?* If neither, request the macro be added.
3. *Is this loop running under a spinlock?* If yes, the macro is
   **not** the fix — file an issue to convert the wait to a
   sleep-based primitive.

#### Diagnostic counters

Both counters are read via `extern volatile uint64_t` declared in
`preempt_point.h`. They are best-effort (no atomics on the fast
path), suitable for asserting in tests and for surfacing in the
`cpu` shell command. Regression tests:

- `test_slm_preempt_point_callable` (all platforms) — asserts the
  macro can be invoked 1 024 times without faulting.
- `test_slm_preempt_point_drives_schedule` (`COOP_PREEMPT` only) —
  asserts a `PREEMPT_POINT_TEST_WINDOW_MS` (50 ms) tight loop of
  macro calls produces at least `PREEMPT_POINT_TEST_MIN_SCHED`
  schedule() entries (one less than the integer quantum count over
  the window, allowing one missed boundary).

Both live in `kernel/tests/test_coop_preempt.c`.

## Priority System

### Priority Levels

SLM-OS uses 8 priority levels (0-7), where higher values indicate higher priority:

| Level | Name       | Value | Use Case                              |
|-------|------------|-------|---------------------------------------|
| 0     | IDLE       | 0     | Background tasks, idle loops          |
| 1     | -          | 1     | (reserved)                            |
| 2     | LOW        | 2     | Batch processing, non-urgent work     |
| 3     | -          | 3     | (reserved)                            |
| 4     | NORMAL     | 4     | Default priority for regular tasks    |
| 5     | -          | 5     | (reserved)                            |
| 6     | HIGH       | 6     | Important tasks, approaching deadline |
| 7     | CRITICAL   | 7     | Urgent tasks, deadline imminent       |

### Priority Fields in Task Structure

Each task has two priority fields:

```c
struct task {
    uint8_t priority;            /* Base priority (set by user) */
    uint8_t effective_priority;  /* Actual priority (may be boosted) */
    uint64_t deadline_ns;        /* Absolute deadline (0 = none) */
    ...
};
```

- `priority`: The base priority assigned when the task is created
- `effective_priority`: The actual priority used for scheduling (≥ base priority)
- `deadline_ns`: Absolute deadline in nanoseconds since boot (0 = no deadline)

## Deadline Boost

Tasks with deadlines automatically receive priority boosts as their deadline approaches:

```
Time remaining        Boost applied
─────────────────────────────────────
> 100ms               No boost (base priority)
50-100ms              +1 level
10-50ms               Boost to HIGH (6)
< 10ms or missed      Boost to CRITICAL (7)
```

### Implementation (C Kernel)

The deadline boost is calculated in `update_deadline_boost()` in `kernel/sched/sched.c`, at every run-queue insertion. In outline:

```c
static void update_deadline_boost(struct task *task)
{
    uint8_t base = effective_base_priority(task); /* priority, or the AI's level */
    uint8_t boosted = base;

    if (task->deadline_ns != 0) {
        uint64_t now = slm_get_time_ns();
        uint64_t remaining = task->deadline_ns - now;

        if (now >= task->deadline_ns || remaining < critical_ns) {  /* 10ms */
            boosted = TASK_PRIORITY_CRITICAL;
        } else if (remaining < high_ns) {                           /* 50ms */
            boosted = max(base, TASK_PRIORITY_HIGH);
        } else if (remaining < boost_ns) {                          /* 100ms */
            boosted = min(base + 1, TASK_PRIORITY_MAX);
        }
    }

    /* Never below a priority inherited through a pi_mutex (#1103). */
    task->effective_priority = max(boosted, task->pi_priority);
}
```

Boost is recalculated:
- When a task is added to the run queue
- During `schedule()` before selecting the next task

## Pluggable Policy Interface

The scheduler uses a **vtable-based pluggable policy** for CPU assignment decisions. The scheduler core (run queues, locking, context switch, `pick_next_task()`) is unchanged — policies only control which CPU a new task is placed on.

### Policy Vtable

```c
struct sched_policy_ops {
    const char *name;                          /* Human-readable name */
    int      (*init)(void);                    /* Called on activation (may be NULL) */
    void     (*shutdown)(void);                /* Called on deactivation (may be NULL) */
    uint32_t (*assign_cpu)(struct task *task);  /* CPU selection for new tasks */
    void     (*tick)(uint32_t cpu);            /* Per-tick callback (may be NULL) */
    bool      has_gpu_backend;                 /* Policy can run its model on the GPU */
};
```

### Built-in Policy: Heuristic

The default "heuristic" policy (`kernel/sched/sched_heuristic.c`) implements:
- Round-robin load balancing with deadline pressure awareness
- Deadline-constrained tasks routed to "performance" cores (CPU 1+)
- Combined `ready_count + deadline_pressure` scoring per CPU
- CPU 0 kept available for system tasks

### Runtime Policy Switching

Policies are registered at boot and can be switched at runtime via the shell:

```
sched                    # Show current policy
sched policy             # List all registered policies
sched policy <name>      # Switch to named policy
```

Programmatic API:

```c
sched_register_policy(&my_policy);            /* Register a policy */
sched_set_policy(&my_policy);                 /* Activate (calls init/shutdown) */
const char *name = sched_get_policy();        /* Get active policy name */
const struct sched_policy_ops *p =
    sched_find_policy("heuristic");           /* Look up by name */
```

Policy switching is IRQ-safe: interrupts are masked during the pointer swap. If a new policy's `init()` fails, the previous policy remains active.

### Policy Bypass

Tasks with explicit CPU affinity (`cpu_affinity != CPU_AFFINITY_ANY`) bypass the policy entirely and are placed directly on the specified CPU. If that CPU is not running, the call fails and the task is not queued (#1692; [`smp.md`](smp.md), "Which CPUs get tasks").

### Adding a New Policy

1. Create a `struct sched_policy_ops` with at minimum `name` and `assign_cpu`
2. Call `sched_register_policy()` during kernel init
3. The policy can inspect run queue state via `sched_cpu_rq(cpu)->ready_count` etc.
4. Use `sched_get_isolated_cores()` to avoid isolated CPUs
5. A policy may ignore which CPUs run (`cpu_is_online()`): if it names one that does not, or an ID out of range, the scheduler asks the heuristic instead

## Run Queue Structure

Each CPU has its own run queue, ordered by effective priority (highest first):

```
CPU 0 Run Queue:
┌─────────────────────────────────────────────────────────────────────┐
│ HEAD → [Task A, eff_pri=7] → [Task B, eff_pri=6] → [Task C, eff_pri=4] → NULL │
└─────────────────────────────────────────────────────────────────────┘

Tasks with equal priority are ordered FIFO (first-in, first-out).
```

### Per-Queue Locking

Each CPU run queue has its own spinlock to reduce contention:

```c
struct cpu_runqueue {
    struct task *head;
    struct task *tail;
    struct task *idle_task;
    struct task *zombie;
    uint32_t zombie_gen;      /* zombie->generation when recorded (#1213) */
    uint32_t ready_count;
#ifdef CONFIG_AI_SCHEDULER
    uint64_t running_ticks;
    uint64_t total_ticks;
#endif
} CACHE_LINE_ALIGNED;
```

The locks are a separate array, `static SPINLOCK_ARRAY(rq_lock, MAX_CPUS)`
in `kernel/sched/sched.c`, one cache line per lock (see "Per-CPU data
layout").

### Task Slot Reclaim (#1213)

Task creation and `task_destroy` reset every per-task field a new owner of
the slot must not inherit, `task->flags` included (#1104): before that, a
task that exited with `TASK_FLAG_WAKEUP_PENDING` set made the next task in
its slot return at once from its first `task_sleep_ms`
(`test_rtlock_reused_slot_has_no_stale_flags`).

A terminated task can be reclaimed by two parties: its owner (code that
waited for `TASK_TERMINATED` and calls `task_destroy`) and the run queue's
zombie reaper (the next `schedule()` on the CPU it exited on). Three rules
keep a slot from being freed or reused under a CPU that still uses it:

- **`task->on_cpu`.** The CPU that switches a task in sets it to its own id + 1
  (under its `rq_lock`, before it takes the task off the queue, so that the
  tasks of a CPU that dies are known, #1883). The same CPU clears it with a store-release right after
  `switch_to` returns on the next task's stack (`sched_finish_switch`, also
  called first thing in `task_entry_trampoline` for a new task), that is,
  after the outgoing task's context has been saved and its stack left.
  `task_destroy` reads it with a load-acquire and waits for 0 (2 s bound,
  then it warns and leaks the slot) before it frees the stack or clears
  the slot. `TASK_TERMINATED` is published before the switch-out, so an
  owner that sees it can be inside that window.
- **Zombie generation.** `schedule()` records `zombie_gen =
  current->generation` when it parks an exiting task as `rq->zombie`
  (`on_cpu` is still 1, so no destroy can have run yet), and the reaper
  calls `task_destroy_gen(zombie, zombie_gen)`, which reclaims only if the
  slot still has that generation. If the owner destroyed the task first,
  the generation has moved on and the slot, possibly already a new task,
  is left alone.
- **Switch-in only after the release (#1234, #1242, ADR 0008).** A task can
  become runnable on another CPU while the CPU that last ran it has not yet
  saved it: requeued READY and then migrated, stolen or rebalanced, or woken
  onto another CPU after it published `TASK_BLOCKED` but before it switched
  out. `schedule()` therefore never switches in a `next` (other than
  `current` and its own idle task) whose `on_cpu` it reads as 1 with a
  load-acquire under its `rq_lock`: it runs the highest-priority queued task
  that is ready, or idle, and records the waiting task in
  `switch_in_waiting[cpu]`; idle then polls that task's `on_cpu` lock-free
  (at most 50 us per pass) and skips only its wait instruction while a task
  is waiting (on every branch that unmasks before waiting, the check is done
  with the tick masked so a WFI or `hlt` cannot sleep through it). The
  store-release in `sched_finish_switch` publishes the context save; the
  load-acquire orders it before `switch_to`'s loads. Nothing waits on an
  `on_cpu` while holding a lock (the run-4 spin under `rq_lock` deadlocked
  against a tick in the outgoing window). This rests on a pinned CPU id:
  `schedule()` masks the tick's interrupt class before it reads `cpu_id()`
  and keeps it masked until the unlock before the switch window (the zombie
  path re-reads the id after its destroy), so a task cannot be preempted,
  moved and continue with another CPU's run queue, idle task and preempt
  flag. A task whose previous CPU never releases it (that CPU powered off
  or wedged) is never switched in; the deferring CPU keeps running its
  other tasks. Counter: `sched_diag[cpu].switch_defer`. Tests:
  `test_migrate_ready_during_switch_out`, `test_wake_during_switch_out`
  (both also check the `SWITCH_CHECK=ON` instrument), and with
  `SWITCH_WINDOW_TEST=ON` `test_switch_window_held` and
  `test_switch_window_tick_forced`. Design and arguments:
  `docs/adr/0008-switch-in-window.md`.
- **`preempt_disabled` follows the task (#1229).** After `switch_to`
  returns, `schedule()` re-reads the CPU id before clearing
  `preempt_disabled`, `reschedule_pending` and the #1216 trace's window mark: a stolen
  or migrated task resumes on a different CPU from the one it yielded on.
- **Claim publishes state.** `task_create` sets
  `state = TASK_READY` (and `on_cpu = 0`) in the same `task_lock` section
  that claims the slot, so a stale destroyer can no longer see the previous
  occupant's `TASK_TERMINATED` on a slot that already has a new id.

Before these rules two sequences were traced (first-fault traces in
`docs/archive/lifecycle-gauntlet/run4-hw/c1/` on `gauntlet-4-hw-pi5`):

- **A (SP 0 fault).** The reaper's second `task_destroy` raced the owner's
  next `task_create` on the same slot: it passed the TERMINATED check,
  cleared the new task's id and stack pointers mid-construction, and the
  new task ran with a saved SP of 0.
- **B (`task_exit: schedule returned!`).** The owner destroyed the slot
  and built the next task in it while the exiting CPU was still in
  `schedule()`; that CPU's `switch_to` then saved the old task's registers
  over the new task's fresh context, and the new task resumed inside the
  old task's `task_exit`. The
debug build option `SLOT_TRACE=ON` (`kernel/include/slot_trace.h`) records
these lifecycle events per CPU and dumps them on the first EL1 fault or
panic. The debug build option `SWO_DIAG=ON` (#1262) serves the case where
nothing faults and a READY task is simply not run: when an R3 iteration
(`test_wake_during_switch_out`, `test_migrate_ready_during_switch_out`)
does not finish within its bound, or is still unfinished 10 ms after the
stop, it prints each unfinished task (state, `on_cpu`, assigned CPU, the
run queue it is on, the CPU whose `switch_in_waiting` names it, the CPU it
is current on) and, per CPU, the current task, `switch_in_waiting`, the
queue, the last point passed in `task_exit()`/`schedule()` with its age,
the longest zombie reap, and the tick/schedule/idle counters; it polls 1 s
more and prints the counter deltas. It also logs each "Cannot migrate
running task" with the task id and CPUs (at most 4 lines per 100 ms). With
the option off the kernel's `.text` is unchanged.

**#1262: the #1505 misread, then a reused slot still on the sleep queue
(#1512).** In QEMU the R3 wake NOT-FINISHED of #1262 (READY `swo_w` with
`on_cpu=0` on no queue, one CPU idle and ticking with `ready` above its
queue length) is reproduced by a two-step chain, each step forced and
recorded by `test_sleep_queue_slot_reuse_after_misread` on old code (the
#1505 fix reverted, S4 gauntlet round 3):
1. `sleep_ms_common()` misreads (#1505) a task M running on the CPU the
   sleeper was moved off: it marks M `TASK_BLOCKED` and links it on the
   sleep queue with the sleeper's deadline while M runs. M returns and
   exits still linked (in R3, a mover returns when the movers stop).
2. No exit path took a task off the sleep queue, so after
   `task_destroy()` the slot stayed linked. The next `task_create()` of
   that slot (the lowest free one, so the next iteration's first) cleared
   `sleep_next` and `wake_time_ns` without unlinking: the new task N was
   on the sleep queue with deadline 0 and nobody behind it. The next tick's
   `task_wake_sleepers()` set N READY and queued it a second time; the
   append walks to the tail and sets `N->next = NULL`, cutting every task
   queued behind N off the run queue while `ready_count` still counted
   them.
The forced test records `[S4-slot] task_exit: slot 9 ... on the sleep
queue` and `[S4-slot] task_create (reuse): slot 9 ...`, then two tasks
READY with `on_cpu=0` and `on_rq_of=255`, CPU 2 idle with `ready=3
qlen=0`. #1505 is fixed by S2 (`sched/S2-steal-races` 4887b616: IRQs, and
FIQs under `PI5_FIQ_TIMER`, masked around both loads); #1512 is fixed by
`task_exit()` calling `task_sleep_unlink()` under `sleep_queue_lock`. With
`SWO_DIAG=ON`, `task_exit()` and slot reuse in
`task_create*()` record any task still on the sleep queue (the
`[S4-slot]` lines; `task_slot_diag_*` in `kernel/include/task.h`). In the
default suite (no `RACE_INJECT`), `test_task_exit_leaves_sleep_queue`
links a running task on the sleep queue through a test-only helper
(`task_sleep_link_running_for_test()`, boot-test and `RACE_INJECT` kernels
only), lets it exit, and fails if it is still linked: it fails every run
with the `task_exit()` unlink removed.

Two other ways a slot could leave the sleep queue linked or a dead task be
woken are closed too (#1512, S4 round 4):
- A task ended by another CPU and freed by `task_destroy()` never runs
  `task_exit()`. `scheduler_terminate_task()` and `task_kill()` take a
  sleeper off the queue themselves (`task_sleep_kill_detach()`, #1147), but
  a task linked while it ran is RUNNING to them and stays linked, so
  `task_destroy_impl()` unlinks it under `task_lock`, after the TERMINATED
  and generation checks (`test_destroyed_linked_task_leaves_sleep_queue`;
  `test_destroyed_sleeper_leaves_sleep_queue` covers the sleeper, which
  either mechanism alone handles).
- `task_wake_sleepers()` takes expired tasks off the queue under
  `sleep_queue_lock` and queues them after dropping it, so a task in that
  private list is invisible to `task_exit()`'s unlink. Both
  `task_wake_sleepers()` and `task_sleep_wake()` therefore wake only a task
  that is BLOCKED in the sleep wait (`sleep_leave_wait_locked()`, checked
  under `sleep_queue_lock`, which every path out of that wait holds). Any
  other task found linked is only unlinked. Before this, a task linked
  while running that exited in the window was made READY and run again
  ("task_exit: schedule returned!").
  `test_wake_in_flight_skips_exited_task` forces the window with
  RACE_INJECT point 501 (`RI_S4_WAKE_IN_FLIGHT`, armed on CPU 0 only): the
  running task checks that the waker left it RUNNING, and only iterations
  in which the held waker saw the task TERMINATED count as having reached
  the window; the test fails after 20 runs with none counted, and is
  ignored on one CPU. `test_sleep_wake_skips_terminated_linked_task`
  (default suite) checks `task_sleep_wake()` on a task terminated while
  linked, `test_sleep_wake_skips_terminated_sleeper` on a terminated
  sleeper.

A terminate between the wake and the enqueue is closed by #1241's
`in_transit`: `task_wake_locked()` sets it before READY is visible, and
`scheduler_terminate_task()` and `task_kill()` then wait for the enqueue
instead of marking the task TERMINATED. So a task on the private wake list
cannot be queued TERMINATED, nor destroyed and its slot reused while the
loop still reads its `sleep_next`.

With `SWO_DIAG=ON`, every R3 phase (`swo_phase()`: migrate, wake and the
`tc` variants) prints the `[S4-slot]` records added during the phase and
fails if there are any, so a natural NOT-FINISHED shows whether a slot was
left linked.

What is still inferred: the Jetson capture of #1262 recorded no witness, so
which misread fed it is unknown. In QEMU without forcing (old code, R3 wake
with only the witness compiled in: hooked, no delay) one NOT-FINISHED of
exactly the Jetson form came one iteration after the only misread in the
57 before it (worker 686's `sleep_ms_common()` read CPU 2's mover 689;
then three READY `swo_w` assigned to CPU 2 on no queue, CPU 2 `ready=4
qlen=0`). That run predates the `[S4-slot]` records, so this step-2 link
for it is matched by form, not recorded.

Other results of forcing the misread (round 2), none of them the #1262
form:
- a misread pinned mover or the test runner sleeps the worker's 60 s;
- a misread worker W is woken by a waker while it still runs; one record
  then showed CPU 3's run queue linked to itself through W
  (`q=[178,178,...]`) with CPU 3 holding its run-queue lock in the pick:
  READY tasks on several CPUs unrun for over 3 s, a multi-CPU wedge;
- `task_exit()` misreads another task and terminates it (`task_exit:
  schedule returned!`, round 1).
The round-1 hook, which ran the filter
between the two reads, widened the window: 7 failure onsets in 996
iterations there against 1 in 2517 here. With `RACE_INJECT=ON`: point 500
(`RI_S4_TASK_CURRENT_GAP`, `kernel/include/task.h`) is a filtered delay
that, with the fix, sits ahead of the masked loads; a witness after the
loads compares every return with a masked reread of `current_task[]` and
records each misread (caller, returned task, CPUs, return address) in a
64-entry ring with a sequence word per record; tests print the records as
`[S4-witness]`. `test_task_current_after_tick_and_migration` and
`test_wake_during_switch_out_tc_forced` force the window,
`test_wake_during_switch_out_tc_witness` is R3 wake hooked with no delay,
and `test_sleep_queue_slot_reuse_after_misread` forces the chain above;
`make test-task-current-ri` runs the four with `RACE_INJECT=ON
WORK_STEALING=ON SWO_DIAG=ON`. It is a manual target: neither `make test`
nor the CI skill runs it, and in the default suite the tcm test is a smoke
test (no window is held open), so it does not exercise the race.

**Lock strategy:**
- Single-queue operations (add, remove, schedule) use only that CPU's lock
- `sched_migrate_task()` is the one operation that locks two queues; it takes both queue locks in CPU ID order to prevent deadlock (steal and rebalance take one at a time)
- Global statistics (task count, context switches) are racy but acceptable for diagnostics

```c
/* sched_migrate_task(): the lower CPU ID first; the second lock is the
 * same lockdep class, so it is taken as a nested instance. */
uint32_t first  = old_cpu < target_cpu ? old_cpu : target_cpu;
uint32_t second = old_cpu < target_cpu ? target_cpu : old_cpu;
rq_lock_masked(first);
spin_lock_nested(SPINLOCK_AT(rq_lock, second), 1);
```

### Core Isolation

Cores can be isolated from general scheduling for real-time or latency-sensitive workloads:

```c
int sched_isolate_core(uint32_t cpu);      /* Mark core as isolated */
int sched_unisolate_core(uint32_t cpu);    /* Return to general pool */
int sched_is_core_isolated(uint32_t cpu);  /* Check isolation status */
uint32_t sched_get_isolated_cores(void);   /* Get bitmask */
```

**Behavior:**
- CPU 0 cannot be isolated (boot CPU)
- Tasks with `CPU_AFFINITY_ANY` skip isolated cores
- Pinned tasks (explicit `cpu_affinity`) still run on isolated cores
- The active policy's `assign_cpu()` selects from non-isolated CPUs
- SPIs (Shared Peripheral Interrupts) are routed away from isolated cores
- Timer IRQs (PPIs) are unaffected — each CPU keeps its timer for preemption

### Deadline-Aware Load Balancing

When placing tasks, the scheduler considers both queue depth and deadline pressure:

```c
/*
 * Deadline pressure scoring:
 *   - No deadline: 0 points
 *   - Deadline > 100ms: 1 point
 *   - Deadline 50-100ms: 2 points
 *   - Deadline 10-50ms: 4 points
 *   - Deadline < 10ms or missed: 8 points
 */
static uint32_t calculate_deadline_pressure(uint32_t cpu);
```

**Task placement policy (heuristic):**
- Tasks with `deadline_ns > 0` prefer "performance cores" (CPU 1+)
- This keeps CPU 0 available for system tasks
- On big.LITTLE hardware, this maps to big cores
- `find_performance_cpu()` (in `sched_heuristic.c`) returns least-loaded non-isolated performance CPU

### GIC Affinity for Isolated Cores

The GIC driver provides functions to control interrupt routing:

```c
int gic_set_affinity(uint32_t irq, uint32_t cpu_mask);  /* Set SPI targets */
uint32_t gic_get_affinity(uint32_t irq);                /* Get current targets */
void gic_exclude_cpu_from_spis(uint32_t cpu);           /* Route SPIs away */
void gic_include_cpu_in_spis(uint32_t cpu);             /* Restore SPI routing */
```

When a core is isolated via `sched_isolate_core()`:
1. SPIs are automatically routed away from the core
2. Timer IRQs (PPIs) remain active for scheduler preemption
3. When un-isolated, SPI routing is restored

### Insertion Algorithm

When adding a task to a run queue, it is inserted at the correct position to maintain priority order:

```c
/* Find insertion point: insert before first task with LOWER priority */
struct task *prev = NULL;
struct task *curr = rq->head;

while (curr && curr->effective_priority >= task->effective_priority) {
    prev = curr;
    curr = curr->next;
}

/* Insert between prev and curr */
task->next = curr;
if (prev) {
    prev->next = task;
} else {
    rq->head = task;
}
```

## Priority Inversion Prevention

Priority inversion occurs when a high-priority task waits on a lock held by a low-priority task, effectively running at the lower priority. SLM-OS provides a **priority-inheriting mutex** to prevent this.

### PI Mutex API

```c
#include "pi_mutex.h"

typedef struct {
    spinlock_t guard;           /* Protects mutex state */
    struct task *owner;         /* Current owner (NULL if unlocked) */
    struct task *wait_head;     /* Head of blocked-waiter FIFO (#93) */
    struct task *wait_tail;     /* Tail of blocked-waiter FIFO */
    volatile uint8_t locked;    /* 1 if locked, 0 if unlocked */
} pi_mutex_t;

void pi_mutex_init(pi_mutex_t *mutex);
void pi_mutex_lock(pi_mutex_t *mutex);      /* Blocking acquire */
int pi_mutex_trylock(pi_mutex_t *mutex);    /* Non-blocking: 1=success, 0=fail */
void pi_mutex_unlock(pi_mutex_t *mutex);

/* Statistics */
uint32_t pi_mutex_inversion_count(void);    /* Total inversions detected */
```

### Priority Inheritance Behavior

When a high-priority task attempts to lock a mutex held by a lower-priority task:

1. The waiter's priority is stored in the holder's `task->pi_priority`, even if the holder is already at or above it (that level may only be temporary), and the holder's `effective_priority` is raised if it is below
2. If the holder is waiting in a run queue and the queue order no longer holds, it is moved to the position its new priority calls for (`sched_reposition_task`); the queue is ordered at insertion, so it would otherwise stay behind everything queued ahead of its old position
3. `pi_priority` is a floor on every recompute of `effective_priority` (`update_deadline_boost`), so the boost survives the holder being preempted, yielding or being re-queued. A deadline boost above it still wins
4. When the holder releases the last PI mutex it holds (`task->pi_mutexes_held`), `pi_priority` is cleared and `effective_priority` recomputed. A new owner by hand-off takes its `pi_priority` from the waiters still queued
5. A build with debug output logs each boost (`"PI: Boosting task 'X' (pri N->M) for waiter 'Y'"`). Normal builds do not: the mutex guard is held with interrupts off, and a console line takes about 7 ms

```
Before PI:
  Task A (LOW, pri=2) holds mutex
  Task B (HIGH, pri=6) waiting on mutex
  Task C (NORMAL, pri=4) ready

  Schedule order: C, A, B  ← A blocks B despite lower priority!

With PI:
  Task A boosted to pri=6 while holding mutex
  B is blocked on the mutex (off the run queue)
  Schedule order: A (boosted), C  ← A runs to release the lock; B gets it next
```

Before #1103 the boost was stored only in `effective_priority`, which every
run-queue insertion recomputes, so it was lost the first time the holder was
re-queued and a medium-priority task could run ahead of it. Pinned by
`test_pi_boost_survives_requeue` and `test_pi_boosted_holder_runs_before_medium`.

### When to Use PI Mutex

Use `pi_mutex_t` instead of `spinlock_t` when:
- The critical section may be held for non-trivial time
- High-priority tasks may contend with low-priority tasks
- Predictable latency is important

Continue using spinlocks for:
- Very short critical sections
- Interrupt handlers (IRQ context)
- Single-CPU scenarios

### Wait Queue (#93)

A contended `pi_mutex_lock` boosts the owner, appends the caller to the
mutex's FIFO wait queue, marks it `TASK_BLOCKED` and calls `schedule()`,
which takes it off the run queue. `pi_mutex_unlock` drops the owner's
inherited priority if this was the last PI mutex it held, picks the
highest-priority waiter, hands it ownership directly and wakes it, so a woken waiter never has to re-acquire.

**Lock order:** `mutex->guard`, then `rq_lock`, because a boost repositions a
queued holder under the guard. Nothing may take a `pi_mutex` while holding an
`rq_lock`. `pi_floor.lock` is a leaf taken under a guard.

This replaced a spin-and-yield wait loop (SCHED-H1, 2026-04-12) four days
after it landed (#93, 2026-04-16). The spin loop could livelock on a single
CPU: the HIGH waiter kept being picked ahead of the boosted holder. A
blocked waiter is off the run queue, so that livelock is gone.

### Known Limitations

- **Multiple mutexes:** a task holding several PI mutexes keeps the highest
  priority it inherited until it releases the last one. It can stay boosted
  longer than strictly needed, but never less (the same rule FreeRTOS uses).
- **One level of inheritance:** a boosted holder that blocks on a second
  mutex does not pass the boost on to that mutex's owner (#1121).
- **Polling with `yield()`:** a boosted holder that polls with `yield()` goes
  straight back ahead of lower-priority tasks on its CPU, so it must not wait
  that way for work one of them does. Shell sessions and `net_pump` run at
  IDLE and `uart_getc` polls this way (on the Pi 5 and x86-64 hardware for the
  whole wait, elsewhere for its first 20 ms), so shell code releases `shell_mutex`
  with `shell_mutation_pause()` while it waits for input.
- **AI scheduler:** a decision taken while a task runs on a borrowed priority
  (a floor above its own base) sets no level (`sched_ai_apply_priority_action`), because stepping from the borrowed
  priority would leave it behind after the release. `scheduler_add_task` has
  usually cleared the previous level already, so the task has no AI level until
  its next placement after the release.

## FFI Task API

The Rust runtime interacts with the C scheduler through FFI functions:

### Task Creation

```c
// C API (kernel/include/slm_ffi.h)
uint32_t slm_task_create(const char *name, slm_task_entry_t entry, void *arg);
```

Returns a task ID (non-zero on success, 0 on failure). Task IDs are validated via `task_get(id)` before use.

```rust
// Rust wrapper (runtime/src/kernel_ffi.rs)
pub fn task_create(
    name: &[u8],  // Must be null-terminated
    entry: extern "C" fn(*mut c_void),
    arg: *mut c_void,
) -> KernelResult<TaskId>
```

### Priority and Deadline

```c
// C API
int slm_task_set_priority(uint32_t task_id, uint8_t priority);
int slm_task_set_deadline(uint32_t task_id, uint64_t deadline_ns);
```

```rust
// Rust wrappers
pub fn task_set_priority(task_id: TaskId, priority: u8) -> KernelResult<()>;
pub fn task_set_deadline(task_id: TaskId, deadline_ns: u64) -> KernelResult<()>;
```

## Rust Scheduler Policy Module

`runtime/src/sched/deadline.rs` turns a deadline and a working-set size into a priority and core-type hint and writes the priority and deadline to the task through the FFI above. Nothing outside `runtime/src/sched/` calls `schedule_slm_task()` at present; the live placement path is the C policy interface above.

### Types

```rust
/// Priority levels matching C kernel
pub enum Priority {
    Idle = 0,
    Low = 2,
    Normal = 4,
    High = 6,
    Critical = 7,
}

/// Core type for heterogeneous scheduling
pub enum CoreType {
    Performance,  // Big core - compute intensive
    Efficiency,   // LITTLE core - background tasks
    Any,          // No preference
}

/// Deadline specification
pub struct TaskDeadline {
    pub deadline_ns: u64,  // 0 = no deadline
}

/// Task characteristics for scheduling
pub struct SlmTaskInfo {
    pub working_set_bytes: usize,
    pub deadline: TaskDeadline,
    pub base_priority: Priority,
}

/// Scheduling recommendation
pub struct SchedulingHint {
    pub priority: Priority,
    pub core_type: CoreType,
    pub pin_to_core: bool,
}
```

### Usage Example

```rust
use slm_runtime::sched::{schedule_slm_task, SlmTaskInfo, TaskDeadline, Priority};

// Create a task with a 50 ms deadline for a small model
let task_id = kernel_ffi::task_create(b"inference\0", inference_entry, arg)?;

let info = SlmTaskInfo {
    working_set_bytes: 4 * 1024 * 1024,  // 4MB model
    deadline: TaskDeadline::inference_latency_ms(50),
    base_priority: Priority::Normal,
};

let hint = schedule_slm_task(task_id, &info)?;
// remaining < 50 ms by the time it is read, so the HIGH_NS branch applies:
// hint.priority = High, hint.core_type = Performance
```

### Core Affinity Heuristics

The `suggest_core_affinity()` function recommends core type based on:

| Working Set | Deadline      | Recommendation      |
|-------------|---------------|---------------------|
| < 8 MB      | > 50ms        | Efficiency core     |
| < 8 MB      | < 50ms        | Performance core    |
| ≥ 8 MB      | any           | Performance core    |
| any         | < 10ms        | Performance + pinned|

## Waiting for Shell Input

A shell task polls for input. A poll loop on a bare `yield()` keeps the task
READY, so its CPU never reaches the idle loop's WFI. The findings on #1543
(jetson-nano-1, one short window, 2026-12-21) give 3.3 million `schedule()`
calls/s and no idle pass on CPU 0 with one quiet telnet session open.
`input_wait_pause()` (`kernel/src/input_wait.c`,
`kernel/include/input_wait.h`) replaces that `yield()` in the Jetson console
(`uart_getc()` in `uart_tegra.c`) and in the telnet reader (`tcp_read_buf()`,
every platform):

- For the first 20 ms (`INPUT_WAIT_GRACE_MS`) of a wait it yields, so the
  short waits inside an `xput-bin` upload (#597) or a pasted line do not
  sleep. The time runs from the start of the wait, not from the last byte, so
  a reader that was busy writing a block to flash gets the whole grace too.
- After that it sleeps 8 ms at a time (`INPUT_WAIT_SLEEP_MS`, just under a
  tick), and the CPU idles in between. Input is then seen when the current
  sleep ends: within 18 ms in the first sleep and within a tick (10 ms) in
  later ones, plus the time other ready tasks hold the CPU.
- A request/response exchange over telnet can therefore cost one extra sleep
  per round trip (the first sleep lasts 8 to 18 ms), if the next request
  arrives after the 20 ms grace.

Nothing wakes the reader early. A wake from the receive path would need the
reader's task pointer in the session, and `task_kill()` can free and reuse
that task slot while the pointer is still stored.

The telnet wait does not set `task::input_wait` (#1047); only the console's
callers of `uart_getc()` do. A reader killed in its wait would leave the mark
in its task slot (#1665 for the console). `task_counts_as_running()` looks at
the task that is current when the tick lands, and a sleeping reader is not
current, so its CPU counts as idle during the sleeps without a mark. Ticks
that land on the reader in the 20 ms grace count as running.

Before the scheduler runs, or before the timer is set up, the pause is a
plain `yield()`. With `JETSON_HW_TICK=OFF` CPU 0's idle loop does not wait
(`docs/smp.md` "Idle and wake, by build"), so the sleep works but saves no
power there.

The QEMU ARM64 console (`uart_pl011.c`) pauses the same way, and so does the
x86-64 console (`uart_x86.c`) in a virtual machine: an idle guest at the prompt
used to keep one host core busy. On x86-64 hardware the console still polls with
`yield()`, because a real 16550 holds only 16 bytes, 1.4 ms at 115200 baud, and
would lose input during a sleep. The Pi 5 console (`uart_rp1.c`) also still
polls with `yield()`.

Tests: `kernel/tests/test_input_wait.c`. The `cpu` command's `IdleLoops`
column counts idle passes from 43690, a debug marker (0xAAAA) that
`scheduler_start()` stores there (#1664): a CPU that shows 43690 has not idled
at all.

## Sleep and Early Wake

`task_sleep_ms(ms)` puts the calling task on the sleep queue until its
deadline; `scheduler_tick` wakes expired sleepers (`task_wake_sleepers`).
`task_sleep_wake(t)` ends a sleep early (#332). Both run under
`sleep_queue_lock` and use two transient bits in `task->flags`:

- `TASK_FLAG_WAKEUP_PENDING`: set by `task_sleep_wake` when `t` is not on
  the sleep queue yet. The next `task_sleep_ms` consumes it and returns at
  once, which closes the wake-before-sleep race.
- `TASK_FLAG_SLEEP_WOKEN`: set by `task_sleep_wake` when it takes `t` off
  the queue (an early wake, not a deadline expiry); cleared when a task
  enqueues itself.

`task_backoff_sleep_ms(ms)` is the variant for a lock back-off (Rust
`RtLock::lock_yielding`, #1104): it sleeps even with a wake pending, and
afterwards turns both a wake that was pending at entry and an early wake
during the sleep (`TASK_FLAG_SLEEP_WOKEN`) back into
`TASK_FLAG_WAKEUP_PENDING`, so a wake meant for the caller's own later
wait is not used up by a contended lock. `task_sleep_ms` and
`task_backoff_sleep_ms` share one body (`kernel/sched/task_sleep.c`).
Kernel tests: `test_rtlock_backoff_sleep_keeps_pending_wake`,
`test_rtlock_backoff_sleep_keeps_early_wake`.

## Task States

```
┌─────────┐    task_create()     ┌─────────┐
│         │ ──────────────────▶  │  READY  │
│  (new)  │                      │         │
└─────────┘                      └────┬────┘
                                      │
                    ┌─────────────────┼─────────────────┐
                    │                 │                 │
                    ▼ schedule()      │                 │
              ┌─────────┐             │                 │
              │ RUNNING │ ◀───────────┘                 │
              │         │                               │
              └────┬────┘                               │
                   │                                    │
      ┌────────────┼────────────┐                       │
      │            │            │                       │
      ▼ yield()    ▼ a wait     ▼ task_exit()          │
┌─────────┐  ┌─────────┐  ┌────────────┐               │
│  READY  │  │ BLOCKED │  │ TERMINATED │               │
│         │  │         │  │            │               │
└─────────┘  └────┬────┘  └────────────┘               │
      ▲           │                                    │
      │           │ a wake                             │
      └───────────┴────────────────────────────────────┘
```

### Blocking, waking and kill (#1147)

Three waits set `TASK_BLOCKED`: a pi_mutex wait queue (`task->next`, the
mutex guard), the sleep queue (`task->sleep_next`, `sleep_queue_lock`) and
a message queue's `send_waiters` / `recv_waiters` (`task->next`,
`queue->lock`). Timed message-queue operations poll with `yield()` and
never block. Each task has a `wait_lock` (`struct task`, initialised once
per slot by `task_table_init`), taken only by operations on another task;
the block and wake paths do not take it (the round-2 version took it once
per block and once per wake, which cost +145 ns per `bench ipc same`
round trip on pi-5-1 and +107.5 ns on jetson-nano-2):

- a task enters a wait only through `task_block_begin(self, kind, obj)`,
  holding the wait's lock: it records which wait it is linked into in
  `wait_kind` / `wait_obj`, then moves `state` to BLOCKED with a
  compare-and-swap that fails if the task was killed (TERMINATED). It does
  not look at `wait_lock`. On failure it returns false and the caller must
  not link itself: it releases the wait's lock and then calls
  `task_die_killed()`, which does not return;
- a waker leaves it only through `task_wake_locked(t)` (sleep queue,
  message queues, and the pi_mutex hand-off), holding the wait's lock: it
  sets `in_transit`, stores READY, then `task_wait_quiesce(t)` (a full
  barrier, then a wait until `t->wait_lock` is free), and only then clears
  `wait_kind` / `wait_obj` and returns. It does not release the wait's
  lock and does not queue the task; the caller does both, in either order
  ("Adding a blocking wait" below);
- an operation on another task (`task_kill`, `scheduler_terminate_task`,
  `sched_migrate_task`) takes `t->wait_lock` through
  `task_wait_lock_inspect(t)`, which masks interrupts, takes the lock,
  issues a full barrier and returns the saved flags for
  `task_wait_unlock(t, flags)`; only then does it read `state`. The mask is
  required: the tick wakes sleepers and waits for `wait_lock`, so it would
  spin forever on a lock held by the context it interrupted. The waker's (store READY, barrier, read the lock word) and the
  inspector's (store the lock word, barrier, read `state`) form a
  store-buffering pair, so at least one sees the other: either the
  inspector reads READY, or the waker waits, with the wait's lock still
  held, until the inspector unlocks. An inspector that read BLOCKED can
  therefore rely on the task staying linked, on `wait_obj` staying live
  (a trylock of the wait's lock through it is safe) and on a placement
  hint it writes being seen by the waker's later enqueue.

  What the state read under `wait_lock` allows:

  | State read | What holds while `wait_lock` is held | What the inspector may do |
  |---|---|---|
  | BLOCKED | Linked, `wait_kind` / `wait_obj` valid, no wake completes | Trylock the wait's lock, unlink, store TERMINATED |
  | RUNNING | Nothing: it can still go to BLOCKED, or READY | Under its `rq_lock`, compare-and-swap from RUNNING. If that fails, unlock and retry. Never a plain store |
  | READY | Nothing by itself: it can be picked, stolen or still on its way to a queue | Under its `rq_lock`, act only if `remove_from_cpu_queue_locked()` found it; otherwise see `in_transit` below |
  | TERMINATED | Final | Nothing to end |
- `task_kill(t, generation)` (the `kill` shell command and Lua's
  `slm.task_kill`) decides under `t->wait_lock`. A BLOCKED target is
  unlinked from its wait under the wait's lock, taken with a trylock and
  retried (the normal order is wait lock first), and marked TERMINATED
  there, so no later unlock, deadline or send can make the reclaimed slot
  READY. A READY target is dequeued and a RUNNING one marked TERMINATED
  (a compare-and-swap from RUNNING, which loses cleanly to a concurrent
  block) under its CPU's rq_lock (`scheduler_kill_task`,
  snapshot/lock/recheck on `assigned_cpu`). The slot is then reclaimed with
  `task_destroy_gen`.
- A target that holds a pi_mutex is refused (`TASK_KILL_HOLDS_LOCK`): the
  mutex would stay owned by a destroyed slot and every later locker would
  block forever. The pi_mutex fast path adds to `pi_mutexes_held`
  atomically, quiesces and re-checks TERMINATED; `task_kill` reads the
  count after its barrier, so either the kill sees the count or the locker
  sees the kill (it then takes the count back and does not take the
  mutex). The refusal is exact.
- A task that `task_kill` marked TERMINATED while it ran stops at its next
  `schedule()`; if it reaches `task_block_begin` or a pi_mutex acquire
  first, those refuse, and the caller releases the wait's lock and calls
  `task_die_killed()`.
- The shell's `kill` and Lua's `slm.task_kill` call
  `task_kill_deferring()` (`kernel/src/kill_defer.c`, #1636), which is
  `task_kill()` unless the target is inside a kill-deferred section
  (`kill_defer_enter()` / `kill_defer_exit()`; an SLM prompt runs in one).
  Then it only records the request; the prompt polls it, stops as for
  `slm stop`, releases what it holds on its normal return path, and
  `kill_defer_exit()` ends the task with `task_exit()`. A per-slot word
  (generation, in-section bit, request bit) changed only by
  compare-and-swap decides between "inside" and "kill now". The word also
  names the killer that made the request, so a request whose killer was
  itself killed before its `task_kill()` binds nobody (#1641). A task that
  held a `pi_mutex` before its section is refused at once. A task that is
  still inside after 5 s, or the longer bound its section declared, is
  stopped with `task_kill()` after all (`TASK_KILL_FORCED`, with a `[WARN]`
  line), and `rust_slm_recover_killed()` gives back what it held.
  A section opened with `kill_defer_enter_unforced()` is never stopped that way:
  the kill returns `TASK_KILL_PENDING` and the task ends when its section does.
  It is for what nobody can give back from outside (#1869, #1871). A mark such
  as "one is running" stores its task's token (`kill_defer_task_token()`) and
  counts as free once `kill_defer_task_gone()` says so.
  `task_kill()` itself and `scheduler_terminate_task()` still stop any task
  at once.
- A READY task on no run queue with `in_transit` set is between two
  queues: a steal or rebalance dequeued it (the flag is set under the
  source rq_lock) or a wake made it READY (set before READY is stored),
  and the enqueue (`add_to_cpu_queue_locked`, which clears it) has not run
  yet. Neither `task_kill` nor `scheduler_terminate_task` marks such a
  task TERMINATED, because the enqueue does not look at the state: they
  retry for up to 1 s until it is queued. The enqueue clears the flag with
  an unconditional release store. A conditional form (store only when
  set) was measured in sched-1 S3 round 5: on jetson-nano-2 it cost 7 ns
  per `bench ipc same` round trip and saved nothing measurable on
  `bench context`, so the store stays unconditional. Between attempts the
  inspectors back off (`task_inspect_backoff`: a spin that doubles from 16
  to 4096 relax instructions with no lock held), so a waker in
  `task_wait_quiesce`, which polls `t->wait_lock` with IRQs masked and the
  wait's lock held, finds the word free for a growing interval. That wait
  has no fairness of its own: it is bounded by the inspectors' limits
  (1 s for `task_kill` and `scheduler_terminate_task`,
  `SCHED_AFFINITY_TRANSIT_US` for `sched_set_task_affinity`).
  `test_terminate_vs_real_steal` and `test_terminate_vs_real_rebalance`
  terminate a task inside the real steal and rebalance windows
  (race points 406, 407 and 403); `test_migrate_stolen_mid_migration`
  runs `sched_migrate_task` inside the real steal window and requires
  "not moved" (1), with the task then on exactly one queue that its
  `assigned_cpu` names. A READY task on no queue with
  the flag clear was removed by `scheduler_remove_task` or never queued;
  `task_kill` leaves it to its creator (`TASK_KILL_BUSY` after 1 s),
  `scheduler_terminate_task` (whose caller holds it) marks it TERMINATED.
- If a BLOCKED target is not linked where `wait_kind` says (a bug
  elsewhere), the detach returns `TASK_DETACH_INCONSISTENT`; `task_kill`
  prints one warning after releasing `wait_lock` and returns
  `TASK_KILL_INCONSISTENT` without retrying.
- `scheduler_terminate_task` (task exit, and the force-terminate of an
  unfinished task in `bench_kernel.c` and `workloads.c`) makes the same
  decision and detaches a BLOCKED task from its wait with the same
  functions (`task_detach_wait_locked`) before reclaiming, so those
  callers no longer leave the slot linked. It does not refuse a pi_mutex
  holder. A task it cannot settle within 1 s (the wait's lock busy, a
  mover that never queues it) or a BLOCKED task not linked in its wait is
  left exactly as it is, with a warning: not TERMINATED, so the caller's
  `task_destroy` refuses the slot and the leak is visible instead of a
  reclaimed slot staying linked.

The kill entry points are `cmd_kill` and `slm.task_kill`; references a
killed task holds outside the waits above (a subsystem's saved pointer, a
lock other than a pi_mutex) are tracked in #1500. A shell session's task is
watched for what the session owns (`session_reap_watch()`): when it is gone,
the Lua state is dropped at once and the rest (session slot, connection,
transfer file), whose release sleeps or calls lwIP, goes to a short-lived task
on CPU 0 (`kernel/src/session_reap.c`, #1802, #1578). The task's cleanup
callback (`task_set_cleanup`) reports the end. It is lost if the task that
runs it (the killer, or whichever task's `schedule()` reaps the dead one) is
itself killed on the way, so `net_poll()` and the end of each `kill` also
compare the watched slots' generation and state, and reclaim one that has been
over for a second.

Lock order: wait lock → `task->wait_lock` → `rq_lock`. `sched_migrate_task`
also takes `task->wait_lock` (through `task_wait_lock_inspect`, before its
rq_locks), so a BLOCKED task's placement hint cannot be left on a task a
waker queued elsewhere, and it writes `assigned_cpu` only for a task it
moves or one on no queue (#1241). For a READY task that is on no queue
(another mover's dequeue done, its enqueue not yet) it writes nothing and
returns 1, "not moved"; `sched_set_task_affinity` retries for up to
`SCHED_AFFINITY_TRANSIT_US` (100 ms) so a pinned task does not stay where
a thief put it, and returns 1 if the task was still in transit then. The
last attempt starts after the 100 ms, so a caller that was itself held up
does not give up on a task that has landed meanwhile (#1731). A READY task
on no queue with `in_transit` clear is held by its owner (created and not
queued yet, or removed by it): `sched_set_task_affinity` records the affinity
and returns 0 at once, since the owner's enqueue places the task by it
(`test_set_affinity_updates_field`).
When the snapshot already names the target CPU, the migration reads
`in_transit` (acquire) before it re-reads `assigned_cpu`: a mover landing the
task elsewhere writes `assigned_cpu` and then clears the flag with release,
so "not in transit" guarantees the re-read sees the new CPU
(`test_migrate_same_cpu_vs_landing`).
For a BLOCKED task the migration writes `assigned_cpu` as a hint and returns
0. Only the pi_mutex hand-off follows the hint: it queues the waiter on
`assigned_cpu` if that CPU runs. Sleepers and message-queue waiters go through
`scheduler_wake_task()`, which picks the CPU again, so for them only
`cpu_affinity` decides.
Regression tests: `kernel/tests/test_sched_lifecycle.c`.

#### Adding a blocking wait

A new kind of wait needs all of these:

1. **A `TASK_WAIT_*` value** in `kernel/include/task.h`, and a case for it in
   `task_detach_wait_locked()` (`kernel/sched/task.c`).
2. **A detach function** for that case, like `msg_queue_kill_detach()`. It runs
   with `wait_lock` held, so it takes the wait's lock with `spin_trylock()` and
   returns `TASK_DETACH_BUSY` if that fails. It unlinks the task, clears
   `wait_kind` / `wait_obj`, stores TERMINATED under the wait's lock and returns
   `TASK_DETACH_DONE`, or `TASK_DETACH_INCONSISTENT` if the task is not on the
   list. It never prints.
3. **A wait lock taken with `spin_lock_irqsave()`.** `task_block_begin()` and
   `task_wake_locked()` are called with interrupts masked; all three existing
   wait locks are taken this way.
4. **The blocker:** take the lock, check the condition, call `task_block_begin()`
   (on false: unlock, then `task_die_killed()`), link, unlock, call `schedule()`.
   `yield()` does the same thing: a BLOCKED task is not queued again. After
   it returns, take the lock and check the condition again, unless the waker
   hands the resource over as `pi_mutex_unlock()` does.
5. **The waker:** take the lock, unlink, call `task_wake_locked()`, then
   `scheduler_wake_task()` (not `scheduler_add_task()`, which may refuse). The
   call may come before the unlock (message queues) or after it (sleep queue,
   pi_mutex): `in_transit` protects the task in between. Unlocking first is the
   better default for new code, because the policy's CPU choice, the steal deque
   and the interrupt then run outside the lock. Keep interrupts masked until the
   add returns (`spin_unlock()`, the add, then `irq_restore()`), as every
   waker does. Otherwise a tick can preempt the waker while the task is READY on
   no queue. If the waker was killed meanwhile it never runs again and the task
   is lost: no CPU can run it, a kill of it gives up after 1 s, and a mutex
   handed to it stays locked (#1772, until then in `task_sleep_wake()` and
   `pi_mutex_unlock()`). The masked stretch is 271 to 895 instructions on
   average, depending on the kind of wake, and at most 912 to 1920. When the
   `ai_mlp` policy picks the CPU it is about 185,000 (at most 187,952);
   `ai_ppo` and `ai_xgb` were not measured
   ([figures from QEMU](evidence/lost-wakeup-1772/README.md)). Do not touch the
   task after the add.
6. **An object that outlives its waiters:** refuse to destroy it while the list
   is not empty, as `msg_queue_destroy()` does (`IPC_ERR_BUSY`).

A task is in one wait at a time (one `wait_kind`, one `next`). A wait with a
timeout therefore cannot also use the sleep queue; the timed message-queue calls
poll with `yield()` instead.

## Context Switch

Context switches occur:
1. **Timer interrupt** (100 Hz) - preemptive scheduling
2. **yield()** call - voluntary context switch
3. **A wait** - `task_block_begin()` followed by `schedule()` (sleep, `pi_mutex`) or `yield()`, which only calls `schedule()` (message queue)

### `schedule()`, step by step

`schedule()` (`kernel/sched/sched.c`) runs on one CPU and switches only that CPU:

1. Mask interrupts (`sched_irq_save()`) and then read the CPU id, so the caller
   cannot move until step 7. On `COOP_PREEMPT` builds, run a due tick.
2. If this CPU's queue is empty and work stealing is on, try to steal a task.
3. Take this CPU's `rq_lock`. If an ended task is waiting to be reclaimed, drop the
   lock, restore interrupts, reclaim it, mask again, read the CPU id again and take the
   lock again. The tick of step 1 and the steal of step 2 are not repeated.
4. If the current task is still RUNNING, make it READY and queue it again. A task
   that blocked is not RUNNING, so it is not queued here. That holds even when a
   waker has already made it READY: the waker's own enqueue is the only one.
5. Pick the first queued task whose `on_cpu` is 0 (`pick_ready_locked()`), or the
   current task, or idle. A task passed over this way is what idle polls for.
6. If that is the current task, release the lock and return. Otherwise mark the new
   task RUNNING, set its `on_cpu`, make it the current task and set
   `preempt_disabled[cpu]`.
7. Release the `rq_lock` and restore the caller's interrupt state. This opens the
   **switch window**: the CPU still runs on the old task's stack while
   `current_task` names the new one, and interrupts are usually open. A tick here
   wakes sleepers and counts, but neither calls `schedule()` nor arms the trampoline.
8. Check the stack pointer and call `switch_to()`.
9. On the new task's stack, store 0 to the old task's `on_cpu` with release
   (`sched_finish_switch()`). From here another CPU may run the old task.
10. Read the CPU id again, because a resumed task may be on another CPU, then clear
    `preempt_disabled` and `reschedule_pending` for that CPU. The window closes.

The context switch saves/restores:
- Callee-saved registers (x19-x30)
- Stack pointer (SP)
- Registers that EL0 code owns (SP_EL0, TPIDR_EL0), for every task (#1562)
- FPU/SIMD registers (v0-v31, fpcr, fpsr) - eager save
- Interrupt mask (DAIF), restored last

## Configuration

### Compile-Time Constants

```c
// kernel/include/config.h
#define STACK_SIZE          0x40000UL     // 256 KB per task (PR #643;
                                          // sized for the SLM forward path)
#define MAX_TASKS           64            // Maximum concurrent tasks
#define TASK_NAME_LEN       16            // Max task name length

// kernel/sched/sched.c
#define DEADLINE_CRITICAL_NS  (10 * 1000000ULL)   // 10ms
#define DEADLINE_HIGH_NS      (50 * 1000000ULL)   // 50ms
#define DEADLINE_BOOST_NS     (100 * 1000000ULL)  // 100ms
```

The 800-byte ARM64 IRQ trap-frame (PR #753 — saves x0-x30 + ELR +
SPSR + q0-q31 + FPCR + FPSR so AAPCS64 caller-save clobbers in
`el1_irq_handler` can't corrupt interrupted-task FP state) is
accounted for in the `MAX_TASKS * STACK_SIZE = 16 MB` worst-case
PMM budget; see `kernel/CLAUDE.md` §"Task Stack Sizing".

### AI Scheduler (Optional)

The AI scheduler is an optional feature that adds MLP/PPO model-based CPU assignment policies. The Makefile builds it by default for Pi 5 and Jetson (`AI_SCHED ?= ON`; the Jetson sched-MLP GPU pipeline runs its weights) and leaves it out for QEMU and x86-64; `AI_SCHED=OFF` / `AI_SCHED=ON` override either way.

```bash
# Build with AI scheduler (adds ai_mlp and ai_ppo policies)
cmake -B build/kernel \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-aarch64-none-elf.cmake \
  -DPLATFORM=QEMU_VIRT \
  -DENABLE_AI_SCHEDULER=ON

# Or for tests
cmake -B build/kernel-test \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-aarch64-none-elf.cmake \
  -DPLATFORM=QEMU_VIRT \
  -DENABLE_BOOT_TESTS=ON \
  -DENABLE_AI_SCHEDULER=ON
```

When enabled:
- Defines `CONFIG_AI_SCHEDULER=1` globally
- Builds `libai_sched.a` — a separate static library compiled **without** `-mgeneral-regs-only` (same pattern as Lua), enabling FP/NEON for inference math
- Registers `ai_mlp`, `ai_ppo`, `ai_xgb`, and (non-x86) `ai_hailo` policies at boot via `sched_ai_init()`
- Links the default (`AI_WEIGHTS=synthetic`) weight arrays `ai_weights_mlp.c` and `ai_weights_ppo.c`; `AI_WEIGHTS=real` links the imported `_real` files instead (`CMakeLists.txt`). The XGBoost cascade is **runtime-loaded only**, never linked into the kernel image.

**Files:** `kernel/sched/ai/` — `ai_types.h`, `ai_weights.h`, `ai_weights_mlp.c`, `ai_weights_ppo.c`, `ai_inference.{c,h}`, `ai_state.{c,h}`, `sched_ai.c`, `sched_xgb.c`, `runtime_model.{c,h}`, `inference_cpu.c`, `sched_trace_ai.c`, `workloads.c`, `ai_test_helpers.c`, `fp_context.S`

#### `ai_hailo` decision worker (#1448)

`assign_cpu` runs with IRQs masked (the tick's sleeper wake), and the
Hailo backend's `run()` takes a `pi_mutex` and sleeps until the device
completes, so `ai_hailo`'s `assign_cpu` never runs the device. It posts
its state vector to a one-slot request and returns the decision a
kernel task named `ai_hailo` last completed; until there is one, it
returns failure and the call falls back to the heuristic. The worker,
started by the policy's `init` and asked to exit by its `shutdown`,
polls the request every 2 ms, runs the device in task context with IRQs
on, and caches the action. A decision is therefore made from the state
of an earlier `assign_cpu` call, and the policy's recorded decision
latency no longer includes the device round trip.

Only other tasks' placements post requests: the worker's own wake from
its 2 ms sleep goes through `assign_cpu` like any unpinned task, and
`ai_hailo_assign_cpu` places it with the heuristic without posting, so
the device runs at most once per other task's placement and never on an
idle system (the worker still wakes every 2 ms to look). Each `init`
starts a new generation and clears the request and the cached decision;
a device run that was in flight across a `shutdown`/`init` (a re-select
through `sched_set_policy`) has its result dropped, so no decision from
an earlier activation is served. `sched_set_policy` runs `init` with
IRQs masked; `task_create` and `scheduler_add_task` there take only
IRQ-saving locks. `assign_cpu` recognises the worker by task id, not by
pointer (a freed task slot is reused, an id never is); the worker clears
its id as it exits, and a failed `task_create` leaves none.

A cached decision is served for at most
`AI_POLICY_HAILO_ACTION_MAX_AGE_MS` (20 ms, two ticks at 100 Hz) after
the device produced it. An older one is not used and the placement
falls back to the heuristic until the worker completes a newer run, so
a stalled or slow device, or a stretch with no requests, never leaves
an old decision in use.

The bound has a cost at low placement rates. A call can serve only the
decision the worker computed from the previous call's request, so if
unpinned placements are more than about 20 ms apart (plus the worker's
poll and device time), every cached decision has aged out by the next
call: the device still runs once per call, but its result is never
used and every placement takes the heuristic. The device result is used
only while placements arrive faster than the bound. To see which case a
workload is in, compare `fallbacks` with `decisions` in
`slm.ai_sched_stats()` while `ai_hailo` is active (or the `AI Hailo: N
decisions, M fallbacks` line printed when the policy is switched away);
the `aged_out` counter exists only in boot-test kernels. Read them after
a stretch of normal work, not after `bench sched-policy --workload`: a
workload run re-selects its policy at the start and again on the way
out, every select runs the policy's init, and init zeroes these
counters, so after a run on the already-active `ai_hailo` they read 0
(pi-5-1, 2026-12-13; #1514).

**Limit: never run on a real Hailo.** The worker has only run against
the kernel tests' fake device. A run on the real backend needs the
AI HAT+ (on pi-5-1) and a scheduling model compiled for it. The Hailo
work is shelved, and inference on the NPU does not complete
([`hailo.md`](hailo.md)). So the device round trip,
how the backend's `pi_mutex` sleep behaves under the worker, and the
decision rate on hardware are not measured. On a board without a working
Hailo, `ai_hailo` finds no device (or no model) and every placement
takes the heuristic, as before #1448. What hardware has checked is the worker's
lifecycle with no model armed: on pi-5-1 (production image `7f5768bf`,
2026-12-13) `sched policy ai_hailo` created the `ai_hailo` task, `bench
smp` completed with the policy active, and after `sched policy
heuristic` the task was gone, with no hang. That run checked the
worker's lifecycle only, not placement through the policy: `bench smp`
queues its tasks with `scheduler_add_task_to_cpu`, which does not call
the policy's `assign_cpu`, and with no model armed `ai_hailo`'s
`assign_cpu` returns before the request and the age check.

Kernel tests (`AI_SCHED=ON`), with a fake device that records the
context of every `run()`: `test_s5_ai_hailo_assign_cpu_never_runs_device`
(`assign_cpu` called with IRQs masked never runs the device) and
`test_s5_ai_hailo_set_policy_bounded_runs` (through `sched_set_policy`:
no device run in a window with no other task's request while the worker
keeps waking, runs on external placements, a cached decision older than
the age bound not served, the stale result dropped across a re-select,
the worker gone after switching away and its id no longer recognised).

#### `ai_xgb` cascade policy (#855)

`ai_xgb` runs a 3-classifier XGBoost cascade — `core` then `priority`
then `preempt` — emitted by the sibling `slm-os-scheduler-ai` repo's
`scripts/export_models.py` (#850). The cascade is shipped as a single
SEMB-wrapped binary blob (`xgb_sched.smb`, ~9 MB on the trained
model) and loaded at runtime via the existing scheduler-blob workflow:

```
slm.sched_model_stage("xgboost", "/sd/xgb_sched.smb")
slm.sched_model_activate("xgboost")
slm.sched_set_policy("ai_xgb")
```

Storage lives Rust-side in `runtime/src/sched/xgb.rs` because the
cascade is too large for the static MLP/PPO dense pool. The C policy
in `kernel/sched/ai/sched_xgb.c` is a thin FFI wrapper around the
Rust predictor — same FP-context save/restore + heuristic-fallback
shape as `sched_policy_ai_mlp`.

CPU-id clamping: the cascade was trained on a 6-core space; on Pi 5
(`cpu_count == 4`) the core classifier can emit 4 or 5. The policy
clamps via modulo and continues, with a one-shot WARN. Other than
that, the assign_cpu path mirrors `ai_mlp` exactly — same isolation
check, same priority-adjust handling (see "AI priority actions" below);
its labels use the same lower/keep/raise encoding.

##### Wire format: XGB1 vs XGBC

The shared XGBoost engine in `runtime/src/ml/xgb_tree.rs` parses two
on-disk formats with the same in-memory `Node` shape:

- **XGB1** — 16-byte node, `u16` children, `MAX_NODES_SINGLE = 65535`.
  Used by the eviction `xgboost` policy (one classifier, ≤ 65 K nodes).
- **XGBC** — 20-byte node, `u32` children, `MAX_NODES_CASCADE =
  2_000_000`. Used by the scheduler `ai_xgb` cascade because the
  shipping `core_clf` flattens to ~450 K nodes — well past the `u16`
  ceiling. Layout is N back-to-back classifier sections, each with
  its own root + node + label-class arrays.

Both share the SEMB outer wrapper. Full byte-level layout is in
[`docs/contracts/runtime-blob-formats.md`](contracts/runtime-blob-formats.md).
The Rust-side `XgbModel` and `XgbCascade` types (and the `predict_*`
helpers) are agnostic to which wire format produced them.

#### Inference Engine Architecture

The inference engine implements a 4-layer feedforward neural network:

```
Input: state[108] (per-core, per-task, and global features)
  ↓
Layer 0: Linear(108→256) + ReLU     ~27K params
Layer 1: Linear(256→256) + ReLU     ~66K params
Layer 2: Linear(256→128) + ReLU     ~33K params
Layer 3: Linear(128→42)             ~5K params
  ↓
Output: logits[42] → argmax → decode(core, priority_adj, preempt)
```

**Total:** ~131K parameters, ~262K FLOPs per inference.

**Performance:** SIMD-optimized on both architectures:
- **AArch64**: NEON intrinsics (`vfmaq_f32` fused multiply-add, `vmaxq_f32` ReLU). No measured per-inference time is recorded here.
- **x86-64**: SSE intrinsics (`_mm_mul_ps`/`_mm_add_ps` dot product, `_mm_max_ps` ReLU, shuffle-based horizontal sum).
- **Fallback**: Scalar C code on unsupported architectures.

**Thread safety:** All scratch memory is stack-allocated (two alternating 256-float buffers = 2 KB). No static globals, no locks needed. Multiple CPUs can run inference concurrently.

**Action decoding:** The argmax index encodes three decisions:
- `preempt = idx % 2` (0=no, 1=yes)
- `priority_adj = (idx / 2) % 3` (0=lower, 1=keep, 2=raise)
- `core_assignment = idx / 6` (0 to num_cores-1)

Invalid actions (core out of range, isolated core) fall back to the heuristic policy.

**AI priority actions (#1069).** The encoding is the training
simulator's (`slm-os-scheduler-ai` `slm_sim/actions.py`). Lower and
raise move the task one kernel priority level (0/2/4/6/7) from its
current effective priority, clamped at IDLE and CRITICAL;
`sched_ai_step_priority()` mirrors the simulator's `_adjust_priority`.
The result is stored in `task->ai_priority` and replaces `priority` as
the base of every effective-priority recompute until the task's next
decision (`scheduler_add_task` clears it first, `task_set_priority`
overrides it). Deadline boosts apply on top and never lower it. Before
#1069 the policies wrote `effective_priority` directly, which
`update_deadline_boost` overwrote on enqueue, and decoded 1 as boost
and 2 as reduce. Priority actions never took effect.

- `sched ai-prio off` switches to placement-only mode (the old
  behaviour, for reproducing earlier comparisons); `sched ai-prio on`
  is the default.
- The `preempt` bit is decoded but not acted on. In the simulator it
  displaces a lower-priority task already running on the target core;
  the kernel has no safe hook for that from `assign_cpu` (#1077).
- Tests: `test_ai_priority_step_levels`,
  `test_ai_priority_action_survives_enqueue` (forces actions through
  the real assign path via `sched_ai_test_assign_with_action`) and
  `test_ai_priority_deadline_boost_never_lowers`, under `make test
  AI_SCHED=ON`.

#### State Vector (108 dimensions)

The AI policy observes kernel state through a fixed 108-float vector matching the training simulator's observation space:

**Per-core features (36 floats = 6 cores × 6 features):**

| Feature | Source | Range |
|---------|--------|-------|
| utilization | running_ticks / total_ticks | [0, 1] |
| queue_depth | ready_count / 32 | [0, ~1] |
| cache_pressure | L1D miss rate EWMA via PMU (#872); 0.0 on x86-64 (#870) | [0, 1] |
| core_type | 1.0 (homogeneous) | {0, 1} |
| isolated | sched_get_isolated_cores() bit | {0, 1} |
| current_task_prio | effective_priority / 7 | [0, 1] |

Cores beyond `cpu_count` are zero-filled (e.g., Pi 5 has 4 cores, slots 4-5 are zeros).

**Per-task features (64 floats = 8 tasks × 8 features):**

Top 8 tasks by effective priority, cached and updated every 100ms.

| Feature | Source | Range |
|---------|--------|-------|
| priority | effective_priority / 7 | [0, 1] |
| deadline_urgency | 1 - (deadline - now) / 1s | [0, 1] |
| wait_time | (now - arrival_time) / 1s | [0, ∞) |
| working_set, model_size, inference_dur, can_use_gpu, component_type | 0.0 (future) | — |

**Global features (8 floats):**

| Feature | Source |
|---------|--------|
| ready_count | sum(ready_count) / 64 |
| deadline_miss_rate | rolling window of 100 completions |
| avg_latency | cumulative / count / 10ms |
| load_imbalance | std_dev(utils) / mean(utils), clamped [0,1] |
| weight/workspace_pool_pressure, gpu_queue_depth, episode_time | 0.0 (future) |

#### FP Register Safety

AI inference uses FP/NEON registers, but `scheduler_add_task()` can be called from timer IRQ context (e.g., waking a sleeping task). The AI policy wraps all inference calls with `FP_CONTEXT_SAVE()` / `FP_CONTEXT_RESTORE()` (`fp_context.h`) to save and restore all 32 SIMD registers (V0-V31) + FPCR/FPSR. This adds ~520 bytes of stack usage per inference call.

The save/restore is implemented in assembly (`fp_context.S`): `stp`/`ldp` pairs for ARM64, `FXSAVE`/`FXRSTOR` for x86-64.

#### Heuristic Fallback

The AI policy falls back to the heuristic policy when:
- Inference returns an error (e.g., NULL state)
- The decoded action targets an out-of-range CPU
- The target CPU is isolated and the task has `CPU_AFFINITY_ANY`

Fallback calls `sched_policy_heuristic.assign_cpu()` directly. Each fallback is counted in per-policy statistics.

#### Policy Statistics

Each AI policy tracks:
- **decisions**: total `assign_cpu` calls
- **fallbacks**: times heuristic was used instead
- **total_latency_ns**: cumulative inference time (state extraction + forward pass)

Statistics are logged when the policy is deactivated via `shutdown()`.

#### Scheduler Counters (CONFIG_AI_SCHEDULER)

When `CONFIG_AI_SCHEDULER` is defined, the scheduler tracks additional metrics:
- **Per-CPU**: `running_ticks` / `total_ticks` in `cpu_runqueue` (incremented in `scheduler_tick()`). `scheduler_init` zeroes each run queue whole with `sched_runqueue_clear()`. Before #1193 the queues on Pi 5 and Jetson lived in NC memory from `ncmem_alloc`, which does not zero. Before #1045 the init cleared the queue fields one by one and missed these two counters, so after a Jetson kexec they started from leftover Linux data: `sched stats` showed utilization such as 337%, and `ai_mlp` / `ai_ppo` read the same garbage as their per-CPU utilization feature.
  A tick counts as running when the current task is neither the idle task nor waiting for console input (`task_counts_as_running()`, #1047). The UART console waited for a keystroke by polling with `yield()` (today only for the first 20 ms of a wait on the Jetson, on QEMU ARM64 and on x86-64 in a virtual machine, see "Waiting for Shell Input"), so before #1047 the shell counted as running on every tick and CPU 0 read 100% at an idle prompt. `uart_read_char()` and `shell_getc()` bracket that wait with `task_input_wait_begin()` / `task_input_wait_end()`, which set `task::input_wait`. Measured when #1047 landed (2026-11-01; the Jetson boot was a kexec boot, a path removed since), CPU 0 accumulated about 1% running ticks on jetson-nano-2 and pi-5-2 while the shell sat idle at the prompt.
- **Per-task**: `arrival_time_ns` (set in `scheduler_add_task()`), `completion_time_ns` (set in `task_exit()`)
- **Global**: deadline miss rolling window (100 entries), cumulative latency, top-8 task cache (updated every 10 ticks)

### Runtime Configuration

The timer frequency is set in `kernel/include/config.h`:
```c
#define TIMER_HZ 100  // 100 Hz = 10ms tick
```

## Heterogeneous Scheduling (big.LITTLE)

The `runtime/src/sched/heterogeneous.rs` module provides CPU topology awareness for heterogeneous systems:

### CPU Topology

```rust
/// CPU topology detection
let topology = CpuTopology::detect();  // Auto-detect (defaults to 4 homogeneous cores)

/// Or explicitly configure
let topology = CpuTopology::big_little(2, 4);  // 2 big + 4 LITTLE cores

/// Query topology
println!("Cores: {}", topology.num_cores());
println!("Heterogeneous: {}", topology.is_heterogeneous());
```

### Core Selection

```rust
/// Task placement preferences
pub struct TaskPlacement {
    pub core_type: CoreType,        // Performance, Efficiency, or Any
    pub pinned_core: Option<u8>,    // Specific core (if any)
    pub preferred_cluster: Option<u8>,
    pub allow_migration: bool,
}

/// Built-in presets
TaskPlacement::DEFAULT          // Any core, allow migration
TaskPlacement::INFERENCE_HIGH   // Performance core, pinned
TaskPlacement::BACKGROUND       // Efficiency core

/// For inference tasks
let placement = TaskPlacement::for_inference(model_size, is_urgent);
```

### Load Balancer

```rust
/// Load-aware core selection
let balancer = LoadBalancer::detect();

// Update load info (from kernel)
balancer.update_load(cpu_id, load_percent, task_count);

// Select best core for task
let core = balancer.select_core(&placement);
```

## Inference Scheduler (skeleton)

The `runtime/src/sched/inference.rs` module provides a skeleton for AI inference task management:

### API (Skeleton)

```rust
/// Create scheduler
let mut scheduler = InferenceScheduler::new();
scheduler.start()?;

/// Submit inference request
let config = InferenceConfig {
    max_tokens: 128,
    temperature: 0.7,
    deadline: TaskDeadline::inference_latency_ms(100),
    ..Default::default()
};
let request = InferenceRequest::new(model_handle, config)
    .with_priority(Priority::High);
let request_id = scheduler.submit(request)?;  // Returns NotImplemented for now

/// Get results
let result = scheduler.get_result(request_id, timeout_ms)?;
```

### Request States

```
QUEUED → RUNNING → COMPLETED
           ↓         ↓
        FAILED   CANCELLED
```

`InferenceScheduler::submit()` returns `NotImplemented` (`runtime/src/sched/inference.rs`); language models run through the SLM runtime (`docs/design/slm-gpu-program.md`), not through this module.

---

## Known limits

Six issues stayed open after the scheduler correctness work (PR #1545, fb9adae1). What each still
lacks, as the run recorded it:

| Issue | Still missing |
|---|---|
| [#1262](https://github.com/SLM-OS/SLM-Operating-System/issues/1262) R3 wake hang | Both defects of the suspected chain (#1505, #1512) are fixed and shown by revert, but only forced, in QEMU. Nothing links that chain to the original Jetson failure, and the failure did not recur in later hardware runs without the fixes, so clean runs prove nothing about it |
| [#1260](https://github.com/SLM-OS/SLM-Operating-System/issues/1260) test timeout on Jetson | The cause of the original timeout is unknown; it did not recur in 117 suite runs. The test no longer stalls silently |
| [#1495](https://github.com/SLM-OS/SLM-Operating-System/issues/1495) task caught between two queues | Terminate and kill wait for it (`in_transit`). `scheduler_remove_task()` does not check the flag and can miss such a task, and no revert makes the affinity test (`test_set_affinity_in_transit`) fail |
| [#1441](https://github.com/SLM-OS/SLM-Operating-System/issues/1441) Rust locks held by a preempted task | The heap lock is fixed and proven. The other locks, moved to `RtLock` earlier, have no revert proof on the merged code |
| [#1440](https://github.com/SLM-OS/SLM-Operating-System/issues/1440) `PI5_FIQ_TIMER` masking | `irq_save()` and the trampoline mask I and F, but no test fails without it, and the option cannot deliver the tick as an FIQ on the shipped firmware (#1507). Whether to keep the option is undecided |
| [#1438](https://github.com/SLM-OS/SLM-Operating-System/issues/1438) component registry lock | By reading, every `REGISTRY_LOCK` site masks interrupts. There is no test that failed before the fix |

The work merged in PR #1545 made a same-CPU IPC round trip 10.2 % slower on jetson-nano-2 and 6.9 %
slower on pi-5-1. Most of that is the lifecycle protocol; the split was not measured again on the merged
code. The owner accepted that cost; [#1546](https://github.com/SLM-OS/SLM-Operating-System/issues/1546)
tracks reducing it. `bench context` did not get slower (-0.1 % and -2.7 %). Figures:
[`results.md`](results.md#cross-cpu-ipc-after-the-wake-interrupt) and `archive/structural/sched-1.md`.

## Future Work

- ☐ `InferenceScheduler` with a real request queue, batching and GPU/NPU coordination
- ☐ Core assignment from `CoreType` hints, frequency scaling and thermal-aware placement

The AI policies, their inference engine and state vector are built (see
"AI Scheduler" above); the original plan is
`docs/archive/todos/TODO - PHASE AI-Sched.md`.

---

## Cross-CPU wakeup: `smp_notify_cpu()`

`enqueue_task()` calls `smp_notify_cpu(logical_cpu)`
after enqueuing a task on another CPU's run queue so that the
target, if it is idle (WFI or WFE on ARM64, HLT on x86-64), wakes and
picks up the new task without waiting for its next local timer tick. The
exceptions are CPU 0 of the SEV builds and every CPU of a
`PI5_FIQ_TIMER` build: the idle path and the wake per platform and build
are in `docs/smp.md` "Idle and wake, by build". A call with `logical_cpu == cpu_id()` is a cheap
no-op.

| Platform | Backend |
|---|---|
| ARM64, WFI idle (QEMU_VIRT, default Pi 5 and Jetson; `SMP_NOTIFY_SGI`) | SGI_RESCHED (SGI 1) to the target only — `kernel/sched/smp.c`, #1396 |
| ARM64, WFE idle on secondaries (Jetson `JETSON_HW_TICK=OFF` or `SECONDARY_PREEMPT=OFF`, Pi 5 `SECONDARY_PREEMPT=OFF`), and `PI5_FIQ_TIMER` | `sev` — in `kernel/sched/smp.c` |
| x86-64 | Reschedule IPI on LAPIC vector 49 — handler in `kernel/arch/x86_64/platform_x86.c` |

The x86-64 handler calls `schedule()` directly (NOT `scheduler_tick()`) so
quantum accounting stays owned by the LAPIC timer. The reschedule IPI is
gated through IDT entry 49 with `ist=0`, like the timer: both may call
`schedule()` from the ISR, so they must run on the interrupted task's stack
rather than IST1 (#237; see `docs/smp.md` §"IPI / Cross-CPU Notification").
A kick that lands while the target is inside its switch window
(`preempt_disabled` set) must not call `schedule()`: `resched_ipi_handler()`
records it in `smp_resched_ipi_dropped[cpu]`, and `idle_task_func()` tests
that record between `cli` and `sti; hlt` and skips the halt (#1396).

A task that an interrupt handler queues on its own CPU sends no notification.
The idle loop covers it by testing its own run queue before it waits
(`idle_may_wait()`, #1558; `docs/smp.md` "Idle and wake, by build").

## Periodic load rebalance (`sched_rebalance_tick`)

Every `REBALANCE_INTERVAL_TICKS` (default 100 = 1 s at 100 Hz) on BSP,
`sched_rebalance_tick(cpu)` — invoked via the active policy's `tick`
callback, which only the heuristic policy has (`sched_heuristic.c`; the AI
policies set `.tick = NULL`, so no rebalance runs under them) — scans `cpu_rq(i)->ready_count` across CPUs. If the
`(max − min)` delta exceeds `REBALANCE_IMBALANCE_MIN` (2), one
migratable task moves from the busiest CPU to the idlest running one. Migration
is gated on:

- `cpu_affinity == CPU_AFFINITY_ANY` — tasks pinned via explicit
  affinity are never moved.
- `task != busy_rq->idle_task` — the per-CPU idle task never migrates.
- `state == TASK_READY` — runnable tasks only.

Migration sequence:
1. Acquire busy CPU's `rq_lock_irqsave` → walk list → dequeue → set
   `in_transit`, so a terminate waits for the enqueue (#1147).
2. Drop busy CPU's lock.
3. `scheduler_wake_task_on(task, idle_cpu)` — which takes the
   idle CPU's lock, enqueues, calls `smp_notify_cpu(idle_cpu)`.

`sched_rebalance_get_migrations()` exposes a diagnostic counter for
tests.

## Proactive load-balance override (plan §S5)

`scheduler_add_task()` runs an override after the active policy picks
a target CPU. If the target's `ready_count >= 2` and
`2 * target_ready * active > 3 * sum` (integer form of
`target > 1.5 × average` across the non-isolated CPUs), the task is
redirected to `least_loaded_cpu()` instead — the same CPU that
`sched_rebalance_tick` would migrate toward, but applied at task
creation rather than at the next tick. This closes the window where
a hot policy keeps piling tasks onto one CPU before the reactive
rebalancer notices.

Gating:

- Only for unpinned tasks (`task->cpu_affinity == CPU_AFFINITY_ANY`).
- `target_ready >= 2` — the policy stays authoritative under light
  load where warmth bonuses (cache affinity, deadline boost) matter.
- Isolated CPUs are excluded from both the candidate set and the
  average, so the override never violates `sched_isolate_core`. So are
  CPUs that are not running (#1692).
- No redirect if the least-loaded CPU is already at or above the
  target's load.

Test: `test_proactive_load_balance_redirect` in `test_scheduler.c`.

## Per-CPU data layout: one cache line per element (#1263)

A per-CPU array on the scheduler, steal, wake or tick path gives every
element its own cache line when its elements are written by more than one
CPU (each CPU writing its own element counts) or written by one CPU and
polled by others. Aligning the array as a whole is not enough: eight
4-byte lock words aligned to 64 bytes are still one line.

**Why.** `rq_lock[]` and `steal_deque_lock[]` were declared with a
`SPINLOCK_ARRAY` that aligned only the array, so every lock word of each
array sat in one cache line, which is also one exclusives reservation
granule. On jetson-nano-2, in the R3 wake test kernel
(`test_wake_during_switch_out` x1000 per boot, `SWO_DIAG=ON`), a CPU of the
second cluster (CPUs 4 and 5) then waited 1.03 to 6.70 ms for its own
`rq_lock`, tick masked, with `preempt_disabled` set so that thieves
skipped its queue (#1262, #1263). Measured on the unpadded kernel
(ae1399ba), three boots per boot path, 3000 iterations each: a report of
a prelude or lock wait over 1 ms in 1.3% of iterations on kexec and 4.5%
on UEFI-direct, and a finish still incomplete 10 ms after the stop in
0.8% and 2.8% (109 in 6000). With one line per element (c0612fa7), boots
alternating with the unpadded ones: none in 6000 on either path, and the
slowest iteration falls from about 830 ms to about 315 ms. Files:
`A-kexec-r3w-*` and `A-uefi-r3w-*`, `A-r3w-summary.txt` and
`A-r3w-detail.txt` in `docs/archive/switch-gauntlet/run5-hw/1263-1207/`
on `gauntlet-5-hw-jetson`.

How far that goes:

- The padded kernel differs from the unpadded one in every padded array
  of the audit below, so these rows do not say which array matters. That
  the two lock arrays alone are enough rests on two kexec boots of an
  earlier experiment (switch gauntlet run 5, Entry 41, 741497c7).
- The rows are from a diagnostic test kernel. In it `swo_rq_owner[]`
  (`SWO_DIAG`, stored at every rq-lock take and release) shared the 64-byte
  line with `rq_lock[]` on the unpadded side; in the unpadded production
  kernel `rq_lock[]` had its line to itself. The stalls are not made by
  that array (Entry 41's 1441f690 rows, taken before it existed, have
  them too), but the rates and maxima above belong to the instrumented
  layout. No R3 row exists on a kernel without `SWO_DIAG`.
- Not covered: the production kernel, the R3 migrate phase, a second
  board, and other placement differences between the two builds (for
  example `task_lock` no longer shares a line with `current_task[]`).
- The mechanism is inferred, not observed: the `STXR` of a waiting CPU
  losing its reservation to stores in the same granule. 265 of the 279
  reported lock waits fit it (lock word 0 when the wait began, 100 or
  more failed try-locks). 14 have under 100 failed try-locks in 1.06 to
  4.71 ms, one began with the lock word 1, and 4 of the 109 slow finishes
  have no prelude report at all, so something else also stalls those
  CPUs; all of it is absent on the padded kernel.

**The line is 64 bytes.** `CACHE_LINE_SIZE` (`kernel/include/cacheline.h`,
the only definition; `cache.h` and `spinlock.h` take it from there) is 64.
Cortex-A76 (Pi 5) and Cortex-A78AE (Jetson) both read `CTR_EL0 =
0x9444c004` on every core: DminLine = 4 (16 words), CWG = 4 and ERG = 4
(the exclusives reservation granule), all 64 bytes, and `CCSIDR_EL1`
reports 64-byte lines at each data cache level (shell: `coherency regs`).

**How.**

- `SPINLOCK_ARRAY(name, n)` declares `spinlock_padded_t name[n]`, a struct
  of one `spinlock_t` aligned and padded to a line. `SPINLOCK_AT(name, i)`
  yields the `spinlock_t *` the `spin_*` functions take; `&name[i]` passed
  to them no longer compiles.
- Single words use the cell types of `cacheline.h` (`percpu_int_t`,
  `percpu_u8_t`, `percpu_u32_t`, `percpu_u64_t`, or `PERCPU_CELL_TYPE` for
  another type); the value is the member `v`: `preempt_disabled[cpu].v`.
- Words that one CPU writes together share a per-CPU struct marked
  `CACHE_LINE_ALIGNED`: `sched_diag[cpu].tick` and the other nine counters
  (`struct sched_diag_cpu`, formerly ten `sched_diag_*[]` arrays), and
  `swo_pc[cpu]` in `SWO_DIAG` builds.
- `preempt_disabled[]` stays apart from the counters on purpose: idle CPUs
  read every victim's flag on each steal attempt, and a counter in the same
  line would make each of the owner's increments take the line back from
  them.
- Assembly that indexes a padded array shifts by `CACHE_LINE_SHIFT` and
  uses offset 0: `resched_trampoline` in `kernel/arch/arm64/vectors.S` for
  `preempt_disabled[]`, `orig_elr[]` and `orig_spsr[]`.
- Each padded array is declared in one header only (`preempt_disabled[]`
  in `sched.h`, `sched_diag[]` in `sched_diag.h`). A local `extern` with
  the old bare type would compile and index with the wrong stride; the
  struct element types make that a compile error wherever the header is
  visible, and the local externs are gone.

**Regression test.** `kernel/tests/test_percpu_layout.c` (every platform)
takes the addresses of elements 0 and 1 of each padded array in the
running kernel and fails unless both are line-aligned, the stride equals
the element size, the element size is a whole number of lines and the
array has `MAX_CPUS` elements (`layout_ok()`; a second test feeds the
checker four bad layouts and requires it to reject each); static arrays reach it through `sched_percpu_layout()`,
`pmu_percpu_layout()` and, in `SLOT_TRACE` builds,
`slot_trace_percpu_layout()` (test kernels only). Static asserts sit next
to each type. The test checks the arrays that are listed: a new per-CPU
array declared packed is caught only if someone adds it to a layout
table, so the audit below has to be extended by hand with every new
array. The trampoline's indexing runs only in a kernel with
`SECONDARY_PREEMPT` (the default on Pi 5 and Jetson, an opt-in on QEMU ARM64),
where every preemption of kernel code goes through it.

**Observed effect on where a woken task runs.** The padding changes no
scheduling code, but in this pair of kernels it changed a scheduling
outcome. In a test with two unpinned tasks that sleep 1 ms in a loop
(`test_preempt_flag_follows_migrated_task` as it stood at #1266, 200
repeats per boot, plus a test-only print of steals and wake-up CPUs),
the padded kernel woke both tasks on one CPU for long stretches in 4 of 7
boots (88 to 95% of all wake-ups on one CPU in those boots; 3 of 3 on
Jetson UEFI-direct, 1 of 3 on Pi 5, 0 of 1 on Jetson kexec), and the
unpadded kernel in 0 of 7 (at most 56%). Steals per wake-up rose by at
most about 2 times: on Pi 5, in the one padded boot in the regime, 0.64
against 0.32 to 0.36 unpadded (1.8 to 2.0 times; the other two padded
Pi 5 boots, outside the regime, stole less per wake-up than any unpadded
one, 0.19 and 0.16); on Jetson 1.0 to 1.3 times (UEFI-direct 0.79 to
0.85 against 0.64 to 0.76, kexec 0.77 against 0.65). The raw steal
totals per boot differ far more (3.3 to 5.9 times on Jetson UEFI-direct,
11 to 12 times in that Pi 5 boot), mainly because the boots in the
regime ran more wake-ups (counts from the `pdm:` and `pdm-diag:` lines
of the `A-*-pdmdiag-{U,P}-*-x200-boot*.txt` captures,
`docs/archive/switch-gauntlet/run5-hw/1263-1207/` on the branches
`gauntlet-5-hw-jetson` and `gauntlet-5-hw-pi5`). On healthy
unpadded kernels the regime has not been seen: 0 of these 1400 unpadded
iterations and 0 of 822 archived runs after the #1234 change. The same
failing line (`moved=0 runs=100/100 bad=0`) does occur in two archived
boots from before the #1234 change (`c2/hw-base/uefi-r2-boot1.txt`,
88d4d71b, and `c2-fix-critic/base-3b369aef-r2-boot02.txt`, 3b369aef,
under `docs/archive/switch-gauntlet/run5-hw/` on
`gauntlet-5-hw-jetson`), but in both only after CPUs 4 and 5 had
panicked and halted, and those lines carry no per-CPU histogram. So the
line has been seen before, under different conditions; those boots do
not show the regime on a healthy unpadded kernel. In this pair of
kernels the regime follows the padded layout. The
mechanism is inferred (with a line per lock, one CPU reliably wins each
freshly woken task, by placement or by stealing it); which CPU steals is
not recorded. `bench stealing --sustain 2500 --assert-shares` passes 20
of 20 on both kernels on both Jetson paths, but that check measures how
evenly thieves share tasks stolen from one supplying CPU, not where a
sleeping task wakes; no latency or throughput measurement compares a boot
in the one-CPU regime with one outside it. The regression test for #1229
was reworked for this reason (see the test's header comment for what it
can and cannot see).

**Audit** (every per-CPU array found on those paths, and the per-CPU
arrays next to them, at the commit that introduced the rule; the #1396
and #1170 arrays were added later):

| Array | Declared | Element, before → after | Written by | Read from other CPUs (poll?) | Decision |
|---|---|---|---|---|---|
| `rq_lock[]` | `kernel/sched/sched.c` | 4 B → 64 B | any CPU (own queue on every `schedule()`; another CPU's on add, wake, steal, migrate) | the lock word is the contended object; waiters spin on it | **Padded** (`SPINLOCK_ARRAY` element is `spinlock_padded_t`) |
| `steal_deque_lock[]` | `kernel/sched/sched.c` | 4 B → 64 B | any CPU (owner on push and remove, thieves on steal) | thieves read the word before taking it (`v_busy`), every probe | **Padded** (same macro) |
| `preempt_disabled[]` | `kernel/sched/sched.c` (declared `kernel/include/sched.h`) | 4 B → 64 B | owner only, twice per `schedule()`, and in `resched_trampoline` (`kernel/arch/arm64/vectors.S`) | yes, a poll: every idle CPU reads every victim's flag in `sched_try_steal` | **Padded** (`percpu_int_t`); the assembly indexes with `CACHE_LINE_SHIFT` |
| `sched_diag_*[]`, ten arrays (`tick`, `switch_defer`, `schedule`, `picked`, `idle_loops`, `steal_attempts`, `steal_successes`, `steal_stale`, `steal_empty_victim`, `steal_push_full`) | were in `kernel/sched/sched.c`; now `sched_diag[]` at `kernel/sched/sched.c`, type in `kernel/include/sched_diag.h` | 10 × 4 B in ten packed arrays (all CPUs in 4 lines) → one 64 B struct per CPU | owner only, on every tick, `schedule()`, idle pass and steal attempt; `steal_push_full` by the CPU that adds a task to the owner's queue | the CPU supervisor samples `tick`, `schedule` and `idle_loops` once a second (#1686); the clock governor reads `tick` and `idle_time` (8 B, added in #39) every 500 ms on the Jetson; the shell, telemetry and tests read on demand | **Padded** as one per-CPU struct (`struct sched_diag_cpu`), so a CPU's counters cost it one line instead of ten |
| `switch_in_waiting[]` | `kernel/sched/sched.c` | 8 B → 64 B | owner only, under its `rq_lock`, on every `schedule()` | no (owner's idle loop; the `SWO_DIAG` dump) | **Padded** (`percpu_task_hint_t`): written by every CPU on every `schedule()` |
| `current_task[]` | `kernel/sched/task.c` | 8 B → 64 B | owner only, on every context switch (`task_set_current`) | `task_current_on_cpu()` from dumps, `top`, the steal trace; the owner reads it on every `task_current()` | **Padded** (`percpu_task_slot_t`): a switch on one CPU invalidated the line every other CPU's `task_current()` reads |
| `coop_last_tick_cntpct[]` | `kernel/sched/sched.c` | 8 B, array aligned → 64 B | owner only, every tick | no (`sched_last_tick_cntpct()` in tests) | **Padded** (`percpu_u64_t`): written by every CPU at tick rate; the array-only alignment was the same mistake as the locks |
| `reschedule_pending_wb[]`, `orig_elr_wb[]`, `orig_spsr_wb[]` | `kernel/sched/preempt.c` | 4 / 8 / 8 B, array aligned → 64 B each | owner only: tick, IRQ exit, `schedule()` | no | **Padded** (`percpu_u32_t`, `percpu_u64_t`); `resched_trampoline` indexes `orig_elr` / `orig_spsr` with `CACHE_LINE_SHIFT` (`kernel/arch/arm64/vectors.S`) |
| `cpu_steal_deques[]` | `kernel/sched/sched.c`, type `kernel/include/steal_deque.h` | 392 B, 8-byte aligned → 448 B, 64-byte aligned | any CPU under `steal_deque_lock[v]` | thieves read `top` / `bottom` without the lock when they skip a victim whose flag is set (`steal_deque_is_empty`, diagnostic) | **Padded** (struct aligned): the tail of one deque shared a line with the head of the next |
| `sched.cpu_fallback[]` (run queues) | `kernel/sched/sched.c`, type `kernel/include/sched.h` | 64 B, aligned | any CPU under `rq_lock[c]` | policies read `ready_count` lock-free | Already one line per CPU; static assert added |
| `steal_trace[]`, `steal_trace_dq[]`, `steal_pdwin[]` | `kernel/sched/sched.c`, types `kernel/sched/steal_trace.h` | 384 / 64 / 1344 B, aligned | owner, or under `steal_deque_lock[v]` | thieves read the watched CPU's window block | Already whole lines per CPU; now checked by the layout test |
| `pmu_cache_pressure_q16_per_cpu[]`, `pmu_cp_state[]` | `kernel/arch/arm64/pmu.c` | 4 B / 24 B → 64 B each | owner only, every tick (`scheduler_tick` → `pmu_sample_cache_pressure`, AI scheduler builds) | the AI state extraction reads every CPU's pressure value | **Padded** (`percpu_u32_t`; struct aligned) |
| `swo_rq_owner[]` (`SWO_DIAG` only) | `kernel/sched/sched.c` | 4 B → 64 B | whichever CPU holds `rq_lock[c]`, at every lock and unlock | a waiter reads it once and again after 1 ms | **Padded** (`percpu_u32_t`) |
| `swo_diag_*[]`, sixteen arrays (`SWO_DIAG` only) | were in `kernel/sched/sched.c`; now `swo_pc[]` at `kernel/sched/sched.c`, type in `kernel/include/sched.h` | 16 packed arrays → one 128 B struct per CPU | owner only, at every phase change of `schedule()` | the dump and the prelude report | **Padded** as one per-CPU struct (`struct swo_diag_percpu`) |
| `slot_trace_idx[]`, `slot_trace_rq_holder[]`, `slot_trace_pd_ticks[]` (`SLOT_TRACE` only) | `kernel/sched/slot_trace.c` | 4 / 1 / 4 B → 64 B each | owner; `rq_holder[c]` by whichever CPU holds `rq_lock[c]` | every trace record reads all `rq_holder[]` | **Padded** (`percpu_u32_t`, `percpu_u8_t`) |
| `smp_resched_sgi_count[]`, `smp_wake_sgi_seen[]` (ARM64, #1396) | `kernel/sched/smp.c` (declared `kernel/include/smp.h`) | 8 B / 4 B → 64 B | owner only: its SGI_RESCHED handler; the flag also by its idle loop | the shell and tests read the count | **Padded** (`percpu_u64_t`, `percpu_u32_t`) |
| `smp_resched_sgi_sent[]`, `smp_wake_trace[]`, `smp_wake_in_tick[]` (ARM64, #1396) | `kernel/sched/smp.c` (declared `kernel/include/smp.h`) | 64 B / 192 B / 4 B → 64 B | owner only: the sending CPU in `smp_notify_cpu` / `smp_wake_trace_note` (IRQs masked); the in-tick mark by its own tick | `bench ipc` and `bench idle-wakes` sum or print them | **Padded** (row structs `CACHE_LINE_ALIGNED`, `percpu_u32_t`) |
| `smp_resched_ipi_count[]` (x86-64) | `kernel/arch/x86_64/platform_x86.c` | 8 B → 64 B | owner only, per reschedule IPI | tests | **Padded** (`percpu_u64_t`) |
| `smp_resched_ipi_dropped[]` (x86-64, #1396) | `kernel/arch/x86_64/platform_x86.c` (declared `kernel/include/smp.h`) | 4 B → 64 B | owner only: its reschedule IPI handler and its idle loop | tests | **Padded** (`percpu_u32_t`) |
| `smp_resched_ipi_drop_count[]` (x86-64, #1396) | `kernel/arch/x86_64/platform_x86.c` (declared `kernel/arch/x86_64/x86_smp.h`) | 8 B → 64 B | owner only: its reschedule IPI handler | tests | **Padded** (`percpu_u64_t`) |
| `slot_trace_ring[][]` (`SLOT_TRACE` only) | `kernel/sched/slot_trace.c` | rows of `SLOT_TRACE_LEN` × 48 B | owner only | the dump | Not padded: only the last line of one CPU's ring and the first of the next can be shared |
| `cpu_data[]`, `cpu_logical_map[]`, `cpu_current_el_fallback[]` | `kernel/sched/smp.c` (x86: `kernel/arch/x86_64/platform_x86.c`) | 40 B / 8 B / 8 B | written during boot only | read on every `cpu_id()` lookup (`ARM64_GET_LOGICAL_CPU` in assembly) | Not padded: read-only after boot, so the shared lines stay shared-clean; padding `cpu_logical_map[]` would spread a table every CPU scans over eight lines |
| `cpu_boot_flag[]` | `kernel/sched/smp.c` | 4 B, array aligned | each secondary once at boot; the Pi 5 supervisor on a resurrect | CPU 0 polls it during secondary boot only | Not padded: not on the scheduler, steal, wake or tick path |
| `cpu_stacks[][]` | `kernel/sched/smp.c` | `STACK_SIZE` each | owner | no | Not padded: each element is far larger than a line |
| `last_activity[]`, `frozen_samples[]`, `resurrect_attempts[]`, `resurrect_successes[]` | `kernel/sched/cpu_supervisor.c` | 4 / 4 / 8 / 8 B | the supervisor task, once a second; `resurrect_attempts[]` when a CPU is restarted, by the supervisor or by `cpu resurrect`, and `resurrect_successes[]` by that CPU | tests, through `cpu_supervisor_get_stats()` | Not padded: written at most once a second, not on the scheduler, steal, wake or tick path |
| `pmu_ready_per_cpu[]` | `kernel/arch/arm64/pmu.c` | 1 B | each CPU once at boot | the profile harness | Not padded: written once per boot |
| `gicr_cpu_base[]`, `spi_excluded_by[][]`, `spi_forced_cpu0_by[][]` | `kernel/drivers/gic.c` | 8 B / bitmap rows | boot; core isolation calls | no | Not padded: not written on the scheduler, steal, wake or tick path |
| `dump_line_start[]`, `dump_entry[]`, `dump_nested[]` | `kernel/src/fault_dump.c` | 1 B / small / 4 B | the dumping CPU | no | Not padded: fault path only |
| `smp_done_wb[]` | `kernel/src/shell_sys.c` | 4 B | each `bench smp` worker once per run | the shell polls it during `bench smp` | Not padded: bench harness, not a scheduler path. Its false sharing ends when the workers finish |
| `workers[]` (#1170) | `kernel/src/cpu_par.c` | `struct par_worker`, 128 B, aligned | first line (`state`, `asleep`, `lane`, `id`): the task that holds the pool, and the worker; second line (counters): the worker only | yes, a poll: the worker reads its `state` for the next loop, and the holder reads it until the worker is done | **Padded** (struct aligned, `CACHE_LINE_ASSERT_PADDED`): one worker's hand-over takes no line from another, and its counters none from the polled word |
| `tracer_percpu[]` (AI trace ring) | `kernel/sched/ai/sched_trace_ai.c` | 64 B header + ring | owner | readers on demand | Already padded by hand (`_hdrpad`) |
| `sc_restored[]`, `sc_saved[]`, `sc_owner[]` (`SWITCH_CHECK` only) | `kernel/sched/switch_check.c` | 4 B, indexed by task slot | the CPUs switching that task | no | Not per-CPU (per task); debug option; not padded |

Not per-CPU arrays, found by the audit and **not changed** (#1279). They
were found after the hardware rows of #1263 had been taken at c0612fa7,
so the kernel was left as measured:

| Word | Where | What shares its line | Kind |
|---|---|---|---|
| `sched.context_switches`, `sched.timer_ticks`, `sched.task_count` | `kernel/sched/sched.c` | each other | True sharing: one word every CPU increments on every switch or tick. Making them per-CPU changes what they count. |
| `sched.isolated_cores`, `sched.initialized` | `kernel/sched/sched.c` | the three counters above (same 64-byte line, after the run queues) | False sharing of read-mostly words: `isolated_cores` is read in every `sched_try_steal` and on placement, `initialized` in `scheduler_start()` and `scheduler_is_initialized()`, and every counter increment takes the line away. Moving them is placement. |
| `timer_handler_count`, `pit_ticks` | `kernel/drivers/timer.c` | `timer_interval` and `blkdev_lock` (`kernel/drivers/blkdev.c`) | True sharing of the counters; the lock word sits in the same reservation granule. |
| `task_lock` | `kernel/sched/task.c` | the first 48 bytes of `task_table_fallback[0]` (Jetson production image) | A standalone lock whose granule holds other written data. |
| `sleep_queue_lock` | `kernel/sched/task_sleep.c` | `sleep_queue_head` and whatever the linker puts before it | A standalone lock on the wake path, same concern. |

Standalone `spinlock_t` objects were not audited beyond these three; the
rule above covers per-CPU arrays only.

## Loops split over the CPUs (#1170)

`kernel/src/cpu_par.c` runs one loop on several CPUs. The SLM forward pass on
the CPU uses it for its matmul rows and attention heads
(`runtime/src/inference/par.rs`). A task claims the pool for one decode step
(`cpu_par_begin(K)`), runs any number of loops (`cpu_par_for`) and releases it
(`cpu_par_end`). It uses the scheduler's public calls only.

- **Lanes.** The caller is lane 0 and works too. Every other lane is a worker
  task pinned to one secondary CPU, priority NORMAL, default stack, IRQs as
  for any task (on, except on the secondaries of a cooperative build). CPU 0
  has no worker: the shells and `net_pump` live there. A step gets at most the
  online CPUs, without the caller's own, isolated ones
  (`sched_isolate_core`) and ones stopped by a fault. Workers are created by the
  first loop that is shared and stay, asleep, until a kill.
- **Split.** Every lane takes chunks from one atomic counter, so a slow or
  preempted lane takes fewer. An item is computed whole by one lane.
- **When a loop returns,** no worker can touch its memory any more. A worker
  that has not started is told not to; one that has is waited for.
- **Waiting.** Within a step a worker polls for the next loop for up to 500 µs,
  yielding every 50 µs, and then sleeps. Outside a step it sleeps. After 500 ms
  without its CPU reaching the idle loop it sleeps for a tick, so that a task of
  lower priority on that CPU runs too. (The Pi 5 CPU supervisor does not take a
  busy CPU for dead any more, #1686.) `slm threads
  wait wfe` makes it poll in WFE instead. With two threads on a Pi 5 the two
  showed no difference in speed or energy
  ([one boot](evidence/cpu-par-1170/merged-pi5/README.md); the energy is
  preliminary, on a 15 W charger), and with four on a
  Jetson none in speed ([one boot](evidence/cpu-par-1170/jetson/README.md)).
- **Other tasks on a worker's CPU.** One of priority NORMAL takes turns with
  the worker, a higher one runs first. A lower one gets little while a prompt
  runs: the tick of sleep above and any gap longer than 500 µs. The shells,
  `net_pump` and the CPU supervisor are lower, but run on CPU 0.
- **FP state** needs nothing special: the context switch and the trap frame save
  q0-q31, FPCR and FPSR, and every task has FPCR 0.
- **Work stealing** does not affect workers: a pinned task is never stolen. An
  unpinned caller can be. The worker of the CPU it moves to gets no more loops
  while the caller is there.
- **One pool.** A second task that asks for it meanwhile runs its loops alone.
  So does a caller with IRQs masked, which includes tasks on the secondaries of
  a cooperative build (`JETSON_HW_TICK=OFF`).

| Event | Result |
|---|---|
| Worker slow, preempted or descheduled | The caller waits, yielding and then sleeping between looks, for as long as it takes |
| `kill` or `slm.task_kill` of a worker | Waits for the chunk (`kill_defer.h`), then the task ends. After 5 s (#1641) it is ended in the chunk, as by raw `task_kill()`. The next step creates it again |
| Worker ended by raw `task_kill()` in a chunk | Seen from its slot (generation, or TERMINATED and on no CPU). The caller does the whole loop again |
| Worker's CPU takes a fatal exception (page fault, SError, any other) or calls `panic()` | Only that CPU stops, with IRQs masked, after its dump. `fault_dump_end()`, the last call of every such path, reports it (`cpu_par_cpu_lost()`). The caller does the loop again, and the CPU is out of the pool. On a Pi 5 it is back as soon as the supervisor has restarted it and it reports (`cpu_par_cpu_back()`, [smp.md](smp.md)), and the next step gives it a new worker; elsewhere it stays out until a reboot |
| Prompt stopped, disconnected or killed | Acts between two steps, with the pool free. A kill that has waited 5 s ends the prompt by force (#1641), as in the next row |
| Caller ended in a step, by a forced kill or raw `task_kill()` | The pool stays claimed and its workers finish that one loop, until the next caller finds it gone, stops the loop after the chunks in progress, waits for the workers and takes the pool. It waits 1 s at most, and once up to 1 s more to kill a worker left on the queue of a stopped CPU. If a worker is still in a chunk then, this step and later ones run on the caller's CPU alone until that worker is done, with one WARN |
| Caller killed while it wakes a sleeping worker | The kill takes effect after the wake: interrupts are masked from taking the worker's `asleep` flag to the end of the wake (#1772). Otherwise the worker would miss every loop until its own sleep of 60 s ends |
| `slm unload` after that | Stops the loop and waits in the same way before it frees the model's pages (`cpu_par_stop_dead_loop()`). If a worker is still in a chunk after 2 s, the pages are kept until a reboot, with a WARN |
| No memory or task slot for a worker | One WARN; the loops run on the CPUs that have one. Tried again after 2 s |
| Worker's CPU hangs without a fatal exception | No proof that the worker is dead: the caller waits, and the prompt hangs until it is killed, which takes 5 s. Later prompts run on one CPU |
| A CPU stops while it holds its own `rq_lock` | The first CPU that needs that run queue waits 500 ms, then the queue is closed and nobody waits for it again (`rq_lock_remote()`, `sched.c`). The CPU is not restarted. This does not depend on a running prompt |

A loop done again must give the same bytes, so a loop function stores its
outputs, never adds to them, and no output overlaps an input. What it reads and
writes is not on the caller's stack. The contract is in
`kernel/include/cpu_par.h`; tests: `kernel/tests/test_cpu_par.c`.

## Work stealing

`kernel/sched/steal_deque.c` implements a Chase–Lev-style deque per
CPU. When a CPU's own run queue goes empty inside `schedule()`, and
`CONFIG_WORK_STEALING` is on, it calls `sched_try_steal()` to pull
work from another CPU's deque.

**Default by platform** (`CMakeLists.txt`, `ENABLE_WORK_STEALING`):

| Platform | Default | Notes |
|---|---|---|
| x86-64 | ON | Since Phase B; cache-coherent SMP + LAPIC IPI |
| QEMU ARM64 | OFF | 1.7× speedup measured (S3), but several integration tests use timing-sensitive assumptions that fight the more aggressive cross-CPU migration; opt in via `WORK_STEALING=ON` for regression testing |
| Raspberry Pi 5 | ON | 3.12× speedup measured on hardware (`docs/work-stealing-bench.md`); closed #158 |
| Jetson Orin Nano | ON | 3 consecutive clean `bench stealing 16` runs after the #166 spinlock fix (April 2026, on the kexec boot removed since: 20.9 ms, 2/4/4/4/1/1 distribution) |

Override: `make kernel PLATFORM=<p> WORK_STEALING=ON` or `WORK_STEALING=OFF` maps to `-DENABLE_WORK_STEALING=ON/OFF`, bypassing the CMake per-platform default.

**Locking model:**

The deque's bookkeeping (`buf`, `gen_buf`, `bottom`, `top`) is
serialized by `steal_deque_lock[MAX_CPUS]` — a separate cacheable
`SPINLOCK_ARRAY` in `kernel/sched/sched.c`, same pattern as
`rq_lock[]`, one cache line per lock (see "Per-CPU data layout"). The
deque array itself is cacheable BSS on every
platform (#1193). The deque used to embed its
own spinlock; on Jetson the former blanket `SPINLOCK_SKIP_LOCKING`
reduced it to a barrier-only no-op, letting concurrent pushes/pops
corrupt the deque — see #158 and commit `a3b3a0e` for the move to
the external cacheable lock. Jetson has since moved to Pi 5's runtime
`spinlock_hw_enabled` model (commit `e180244`, #166), so the "lock is
a no-op" concern no longer applies there either.

Every `steal_deque_push` / `_pop` / `_steal` / `_remove` call in
`sched.c` is wrapped with `spin_lock_irqsave(SPINLOCK_AT(steal_deque_lock, cpu))` /
`spin_unlock_irqrestore`. The deque's own functions are lockless —
they trust the caller.

**Correctness invariants:**
- `sched_try_steal()` releases `steal_deque_lock[victim]` before
  acquiring `rq_lock[victim]`. The two locks are never held
  together, so there is no cross-lock ordering constraint.
- Under `rq_lock[victim]`, the validator re-reads
  `candidate->generation` and compares it to the generation captured
  at push time (#139 ABA mitigation). A mismatch means the slot has
  been recycled into a different logical task; the steal is
  rejected.
- `preempt_disabled[victim]` is checked as a cheap early-out (not a
  correctness requirement) to avoid contending a lock the victim is
  almost certainly about to take.

**Observability (sched_diag[].steal_* counters):**

Five per-CPU counters are exposed via the `cpu` shell command and
the `bench stealing` output:

| Counter | Meaning |
|---|---|
| `Attempts`  | `sched_try_steal()` entries on the thief side |
| `Successes` | live task returned |
| `Stale`     | stale pointer popped and rejected (state/generation mismatch) |
| `EmptyVic`  | every probed victim had an empty deque |
| `PushFull`  | `scheduler_add_task_to_cpu` saw `steal_deque_push` return -1 (deque at capacity) — #175 |

`PushFull` cannot be nonzero since #1210. The owner never pops its own
deque (`pick_next_task` takes the run-queue head), so an entry is not a
live task: before #1210 a task woken 32 times on a CPU that no thief
probed filled the 32-entry deque with its own entries, and `NULL` slots
left by `steal_deque_remove` (terminated tasks) counted against the
capacity until a thief stole past them. `steal_deque_push` now keeps one
entry per task pointer (a second push refreshes the existing entry's
captured generation) and compacts the `NULL` slots out when the index
range is full, so the live entries are distinct `task_table` pointers.
`STEAL_DEQUE_CAPACITY` is 64, and `_Static_assert(STEAL_DEQUE_CAPACITY
>= MAX_TASKS)` next to the define (`kernel/include/steal_deque.h`) fails
the build if a `MAX_TASKS` bump outgrows it. Unit tests:
`test_repeat_push_of_one_task_keeps_one_entry`,
`test_push_compacts_removed_slots`, `test_max_tasks_distinct_pushes_fit`
and two more in `kernel/tests/test_steal_deque.c`. Still asserted zero
in `test_work_stealing_distributes_load`.

The duplicate scan costs a push time linear in the deque's entries; the
benchmark's push was a flat append. `test_steal_deque_push_cost`
(`kernel/tests/test_steal_deque.c`, prints `dq-cost:` lines, not pass/fail)
times `steal_deque_push` on a private deque, IRQs masked, lock not
included. QEMU TCG, shape only; not measured on Pi 5 or Jetson. Every
timed loop runs an untimed warm-up pass first, and the timing code is
laid out so no timed loop crosses a 4 KiB page (QEMU TCG does not chain
jumps across a guest page; see the compaction paragraph). Medians of 3
runs of this test alone (one `TEST_FILTER` test kernel per architecture,
844af752), ns per push of an absent task (push plus the pop that restores
the size), single-run range in brackets:

| Entries | benchmark ARM64 | S2 ARM64 | benchmark x86-64 | S2 x86-64 |
|---|---|---|---|---|
| 1 | 77 | 63 [61-73] | 64 | 65 [58-354] |
| 16 | 80 | 160 [151-162] | 64 | 129 [119-603] |
| 32 | 79 | 243 [242-246] | 65 | 204 [195-528] |
| 64 | (capacity 32) | 424 [409-432] | (capacity 32) | 357 [326-593] |

About 6 ns per entry on QEMU ARM64 and 5 on x86-64. The upper ends of the
x86-64 ranges are all the first of the 3 repeats (1 entry: 354 against 58
and 65); the warm-up pass did not remove that, and the cause is not
established. On ARM64 the warm-up removed the first-repeat excess that
earlier runs showed. The full `make test` suite at 844af752 read 432
(ARM64), 417 (ARM64 `WORK_STEALING=ON`) and 366 (x86-64) at 64 entries.
Before the warm-up and layout change, isolated runs read ARM64 medians up
to 667 at 64 entries, and single figures from 320 (x86-64 present) to 853.
The benchmark's 65-80 ns is the "absent" case; its "present" case
(appending a duplicate) read 97-137 ns below a full deque.

A push into a full index range with `NULL` holes (left by
`steal_deque_remove`) also runs `steal_deque_compact`. Its cost depends on
where the holes are, so the test times two layouts (1, 8 and 32 holes
each). "No-move": the holes are the oldest slots; every live entry is
already in place and compaction only walks the range and clears the holes.
"Move": the holes are the newest slots (a task removed soon after its
wake), so every live entry moves, 63 of them with one hole; this is the
most expensive push. Same kernels, holes = 1, median [single runs]:

| Layout | ARM64 | x86-64 |
|---|---|---|
| no-move | 865 [864-897] | 758 [710-882] |
| move, 63 entries | 1060 [957-1069] | 874 [837-921] |

The move layout reads 116-195 ns above no-move, about 2 to 3 ns per moved
entry on QEMU. The full suite at 844af752 read no-move / move 1171 / 1173
(ARM64), 880 / 1033 (ARM64 `WORK_STEALING=ON`) and 832 / 933 (x86-64).
Earlier x86-64 compaction figures are not usable as a cost: over the four
kernels before 844af752 the same compaction code read 690-12658 ns
(bf1cb1d1 `TEST_FILTER` 703-1357, 8ec2da9f full suite 746-1873, b71b25c5
`TEST_FILTER` 3661-12658, f5167f79 full suite 690-943). In the
`TEST_FILTER` builds the rebuild loop, inlined into the timed loop, crossed
a 4 KiB page while the subtracted rebuild-only copy did not, so the
subtraction left several microseconds no push costs; the test now calls
one page-safe rebuild function from both loops. The cost of a compaction
push on hardware is unmeasured. The scan and the compaction run under
`steal_deque_lock` with IRQs masked (`scheduler_add_task_to_cpu`,
`spin_lock_irqsave`), so their
time is IRQ-off time. How long the scan is on a real wake depends on how many
distinct unpinned tasks were added to that CPU since a thief last took
from its deque; no counter records it yet. The owner accepted this cost;
#1516 tracks counting scan lengths and compaction moves on real wakes, and
a per-task slot index (O(1) check) if long scans occur. `bench ipc` creates pinned tasks
and never reaches the scan.

### Steals of a task that is still on a CPU (#1216, #1122)

`sched_try_steal` validates a candidate under `rq_lock[victim]`
(generation, `TASK_READY`, `assigned_cpu`, unpinned, on the victim's run
queue) and does not look at `on_cpu`. Two kinds of candidate pass while
another CPU is still running on their stack: the victim's outgoing task in
its switch window (re-queued READY before `switch_to` saved it; the
`preempt_disabled[victim]` early-out is a relaxed hint and a thief that
read it as 0 just before the victim set it gets past it, #1216), and a
`pi_mutex` waiter made READY by an unlock before it reached `schedule()`
(#1122). Both are safe because the thief's `schedule()` switches a task in
only after its old CPU released it (`pick_ready_locked`, ADR 0008). The
check does not depend on how a task got onto the queue, so the same
argument covers a `task_sleep` waiter woken before it switched away, an
IPC waiter in `block_on_queue` (`kernel/ipc/ipc.c`) woken before it reached
`schedule()`, and a task moved by the rebalance walker; none of those three
paths has a forced test of its own. `test_steal_midswitch_outgoing_task` and
`test_pi_mutex_waiter_steal` (`kernel/tests/test_steal_races.c`) force
both windows with `RACE_INJECT=ON` (points 301, 302, 310 in
`kernel/include/steal_race.h`) and fail with that check removed;
`test_steal_aba_recycled_slot` builds the #139 sequence (an entry from an
earlier life of a `task_table` slot meeting the slot's new occupant on
the victim's queue) and fails with the generation check removed.

### `task_current()` and migration (#1505)

`task_current()` is two loads: this CPU's id (`cpu_id()`, MPIDR or the
LAPIC id through `cpu_logical_id()`), then `current_task[id]`. It runs
both with IRQs masked (`irq_save_tick`/`irq_restore`, `kernel/sched/task.c`;
IRQs and FIQs under `PI5_FIQ_TIMER`, where the Pi 5 tick is an FIQ).
Before #1505 they ran with the caller's IRQ state, and a task with IRQs on
could take a tick between them, be stolen, and resume on another CPU with
the old id; the second load then returned the task the old CPU was running
by then. On x86-64 QEMU, that happened at the
natural rate: `task_exit` took another task as itself, marked it
`TASK_TERMINATED` and then had `schedule()` return to the real caller
(`task_exit: schedule returned!`), and `pi_mutex_lock` took a CPU's idle
task as the owner. With IRQs masked no tick can move the caller between
the two loads, and `current_task[id]` is written only by CPU `id`, so the
second load names the caller. The returned pointer stays right after the
restore even if the caller migrates. Callers do not need to mask IRQs
around the call themselves. One exception is unchanged: inside
`schedule()`, between `task_set_current(next)` and `switch_to`, the
outgoing code reads `next`. `test_task_current_migration`
(`kernel/tests/test_steal_races.c`) checks every return against the caller
while workers queued on CPU 0 keep being stolen; `RACE_INJECT=ON` holds
the window open 1 ms (point 320, `RI_S2_TASK_CURRENT`). Without
`RACE_INJECT` a run in which no call migrated prints
`WINDOW-NOT-EXERCISED`, which is common: the window is a few
instructions long. With `RACE_INJECT` the test fails after
`TC_UNEXERCISED_MAX` (10) consecutive iterations in which no call migrated,
so a forced run cannot pass without testing the window.

The mask costs one DAIF save, mask and restore per call: about 3.8 ns per
switch on Jetson when `schedule()` went through it (round 1), and on Pi 5
`bench ipc same` +22 ns, about 11 ns per masked call (the round trip calls
`task_current()` twice, in `block_on_queue`, `kernel/ipc/ipc.c`), isolated
by reverting only the masking (`docs/perf/context-switch.md`, row "S2 steal
races"). The owner decided to narrow it for callers that already run with
IRQs masked (#1517: a helper that asserts IRQs are masked, then re-measure
`bench ipc same` on Pi 5 and Jetson); not done yet.
`schedule()` and `scheduler_tick()` already run with IRQs masked and a
known CPU id, so they read `task_current_on_cpu(cpu)` directly. The
masking helper, `irq_save_tick()` in `spinlock.h`, is one function shared
by `schedule()` and `task_current()`; its `PI5_FIQ_TIMER` branch is
compile-checked only (no `PI5_FIQ_TIMER` image has been booted with it).

---

*Last updated: 17 December 2026*
