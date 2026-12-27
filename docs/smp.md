# Symmetric Multi-Processing (SMP) for SLM-OS

How the CPUs are started, how each one gets its identity and stack, how a CPU
idles, and how one CPU wakes another. Run queues, policies, task lifecycle and
locks inside the scheduler are in [`scheduler.md`](scheduler.md); the lock
checker and the lock rules are in [`lockdep.md`](lockdep.md).

References name a file and a function, not a line.

---

## Platforms at a glance

| | QEMU virt | Raspberry Pi 5 | Jetson Orin Nano | x86-64 |
|---|---|---|---|---|
| CPUs | 4 (`-smp` in the Makefile) | 4 Cortex-A76 | 6 Cortex-A78AE, two clusters | those the ACPI MADT lists as enabled, at most `MAX_CPUS` (8) |
| Start | PSCI `CPU_ON` by HVC | PSCI `CPU_ON` by SMC (TF-A) | PSCI `CPU_ON` by SMC (TF-A) | INIT-SIPI-SIPI |
| Kernel exception level | EL1 | EL2 with VHE | EL2 with VHE | ring 0 |
| Interrupt controller | GICv2 | GICv2 (GIC-400) | GICv3 | local APIC |
| Tick (100 Hz, `TIMER_HZ`) | PPI 30 | PPI 26 (CNTHP) | PPI 26 (CNTHP) | vector 48 |
| Wake interrupt | SGI 1 | SGI 1 | SGI 1 | vector 49 |

The interrupt rows are the default builds; the fallback builds are in "Idle
and wake, by build".

---

## CPU Identification

Every per-CPU array is indexed by a logical id, 0 to `cpu_count - 1`. The
hardware id (MPIDR affinity on ARM64, APIC id on x86-64) is in
`cpu_logical_map[]` (`kernel/include/smp.h`), and these are the only ways
between the two:

- `cpu_id()` returns the calling CPU's logical id.
- `cpu_logical_id(mpidr)` (`kernel/sched/smp.c`) maps a hardware id. On Pi 5
  and Jetson it uses a constant table, because a secondary calls it before
  it has read anything the boot CPU wrote.
- `ARM64_GET_LOGICAL_CPU` (`kernel/include/cpu_id_asm.h`) does the same lookup
  in assembly, through `cpu_logical_map[]`.

| Platform | Affinity values, logical CPU 0 upwards |
|---|---|
| QEMU virt | 0, 1, 2, 3 (Aff0) |
| Pi 5 | 0x000, 0x100, 0x200, 0x300 (Aff1) |
| Jetson | 0x000, 0x100, 0x200, 0x300, 0x10200, 0x10300 (Aff1, with Aff2 for the second cluster) |

No arithmetic on the affinity fields replaces the lookup: folding Aff0 and
Aff1 together gives Jetson CPUs 4 and 5 the ids 2 and 3 (fixed in PR #647,
pinned by `kernel/tests/test_mpidr_lookup.c`). `init_cpu_map()` fills the map
and takes the CPU count from the device tree when it has one, else from
`CPU_MAX` in `platform.h`.

A task can be moved to another CPU whenever interrupts are unmasked, so an id
read by a task is only current while interrupts are masked or the task is
pinned (#1242).

---

## Bringing up the secondary CPUs on ARM64

`smp_init()` (`kernel/sched/smp.c`) runs on CPU 0 from `kernel_main`, before
`scheduler_init()`:

1. Run the spinlock self-tests, fill the CPU map and the per-CPU data.
2. Enable the wake SGI on CPU 0 (`smp_resched_sgi_percpu_init()`).
3. Clean `secondary_mmu_{ttbr,mair,tcr}` to memory. A secondary reads them
   with its caches off, so this is one of the few places where CPU-to-CPU data
   needs cache maintenance.
4. For each secondary, `boot_secondary()` calls
   `psci_cpu_on(mpidr, entry, logical_id)` and polls `cpu_boot_flag[cpu]` with a
   load-acquire, up to 5000 times 100 us. If PSCI returned success but the flag
   never appears, it prints a WARN and leaves the CPU offline: no task is placed
   on it unless it still gets to `secondary_init()` later (#1692).
5. On Jetson, `tegra234_cpufreq_sync_to_boot_cpu()` sets every core to CPU 0's
   clock multiplier (#1053).

The secondary starts in `kernel/arch/arm64/smp_boot.S` with the MMU off and its
logical id in `x0`. It sets up VHE when it starts at EL2 (Pi 5, Jetson), enables
the MMU with the tables the boot CPU built, sets its stack and vectors, and
calls `secondary_init()`. That function:

1. records its exception level and checks its MPIDR against the map;
2. initialises its GIC interface, the wake SGI, its timer and its PMU;
3. marks itself online (`smp_set_cpu_online()`), then stores
   `cpu_boot_flag[cpu]` with release semantics, which ends CPU 0's poll;
4. waits for `scheduler_is_initialized()`, because `smp_init()` runs before
   `scheduler_init()`, and panics if that times out;
5. creates its idle task (`scheduler_init_secondary()`) and enters
   `scheduler_start(cpu)`, which starts the tick and does not return.

**Boot stacks.** `smp_boot.S` sets SP to `cpu_stacks + (cpu + 1) * 64 KB`. The
array's elements are `STACK_SIZE` (256 KB), so the secondaries' stacks all lie
in the array's first two elements, and the comment in `smp_boot.S` that gives
`STACK_SIZE` as 64 KB is stale (#1403). The boot stack is used only until
`scheduler_start()` switches to the first task.

**PSCI conduit.** `psci_call()` uses HVC on QEMU, whose PSCI is in the
hypervisor, and SMC on Pi 5 and Jetson, where TF-A at EL3 answers.

**A secondary that stops (Pi 5).** `kernel/sched/cpu_supervisor.c` runs a task on
CPU 0 that looks at every secondary once a second. A CPU whose tick,
`schedule()` or idle-pass count moves is alive, however busy it is. After 6
samples without any of them, or at the first sample if the CPU reported its fault
itself, the supervisor asks PSCI (`AFFINITY_INFO`). Only if
the answer is OFF does it start the CPU again. A CPU that is on, for example
one running a long task with IRQs masked, keeps its queue, and one `[WARN]` line
names it (#1686). `cpu resurrect <N>` asks PSCI and restarts in the same way, at
once: rc 0 restarted, -2 the CPU is not off, -3 PSCI gave an error, -4 the start
failed (the supervisor tries again), -5 the CPU is retired. The supervisor runs
only in Pi 5 production images (#216, closed); QEMU ARM64 test kernels build the
same code for `kernel/tests/test_cpu_supervisor.c`.

What the death of the CPU means for its tasks is decided in one place,
`sched_settle_dead_cpu()` (#1733). The restarted CPU waits in `secondary_init()`
until that is done. The console names every task it touches.

| Task | Result |
|---|---|
| The one the CPU was running, and one it was just switching out of or into (`task->on_cpu` names the CPU) | Ended (`TASK_TERMINATED`, on no CPU). `task_is_over()` is the one test for it: `kill`, the clock boost and the parallel loops use it. A `pi_mutex` it holds stays locked (#1500) |
| Queued there, unpinned, or being stolen by the CPU | Moved to a CPU that runs |
| Queued there, pinned to it | Stays queued, and the restarted CPU runs it |

The slot of an ended task is not freed at once, because the task's owner may still
wait for it and use the pointer. The owner's `task_destroy()` frees it, or `kill <id>`,
or `task_create()` when no other slot is left. It is never freed if the task held a
`pi_mutex`, which points to it, or if the task's `wait_lock` was lost with the CPU
(`enum task_slot_fate`, `task.h`).

The restart counts as a success once the CPU itself reports. From then on it takes
tasks and a share of the [parallel loops](scheduler.md#loops-split-over-the-cpus-1170)
again. In two cases the CPU is **retired** instead, which means it stays off until a
reboot, its pinned tasks are ended too, and one line says why:

- It died for the third time within one hour (`CPU_FAULT_LIMIT`,
  `CPU_FAULT_WINDOW_S`).
- It died with its own run-queue lock held, or another scheduler lock that the
  restart needs. The lock is not broken, because what it protects may be half changed.

A CPU is retired only if it reported its fault itself. PSCI alone is not enough, since
no `CPU_ON` follows whose answer could contradict it: such a CPU is left alone, with a
`[WARN]` (rc -2).

Neither the supervisor nor any other CPU spins for ever on such a lock. A path that
takes another CPU's run-queue lock gives up when that CPU is not running and the lock
has not come free for 500 ms, and marks the queue closed; every later path sees that
at once. This holds on every platform: on QEMU, Jetson and x86-64 a faulted CPU stays
halted and is never restarted, but its queue lock can no longer hang the others. Not
covered: a CPU that dies with some other lock held, such as the page allocator's or
another CPU's queue lock, or in the middle of waking another task.

**Which CPUs get tasks (#1692).** `cpu_count` is the number of configured CPUs, not
of running ones. Each CPU has one state (`enum cpu_state`, `smp.h`): off, starting,
online, faulted, restarting or retired. `cpu_is_online(cpu)` says whether it is
online, and every path that places a task asks it. `cpus_online` is the number of
CPUs in that state, not the highest running CPU.

- A CPU is online from the moment it reports itself, before its first `schedule()`.
  A task queued in between stays on its queue and runs.
- It goes offline when it calls `psci_cpu_off()`, and, if it is not CPU 0, on a
  fault that ends in a halt: `panic()`, the page-fault dump on ARM64, any CPU
  exception on x86-64. What was already queued there waits for the supervisor on a
  Pi 5 (above). Elsewhere it never runs, except for unpinned tasks that another CPU
  steals or the rebalancer takes away.
- An unpinned task is placed on a running CPU only, whatever the policy answers.
- A pin to a CPU that is not running is refused: `scheduler_add_task()`,
  `scheduler_add_task_to_cpu()`, `sched_set_task_affinity()` and
  `sched_migrate_task()` return -1 and the task stays as it was. The first two also
  print a WARN.
- A wake-up is not refused, because nobody would see the error. An unpinned task
  wakes on a running CPU. A pinned one is queued on its own CPU and waits there, also
  while that CPU is off and being restarted. If the CPU is retired or its queue is
  closed, nothing can ever run the task: it is ended, and a WARN names it. A
  `pi_mutex` that was just handed to it goes on to the next waiter.

## Bringing up the secondary CPUs on x86-64

`smp_init()` in `kernel/arch/x86_64/platform_x86.c` reads the CPU list from the
ACPI MADT, copies the trampoline (`ap_trampoline.S`) to 0x8000, and starts one AP
at a time with `boot_ap()`: it allocates a stack, writes the boot page-table root,
GDT, IDT, stack and entry point at offset 0xF00 of the trampoline page, and sends
INIT, then SIPI. It waits up to about a second for the AP's flag, sends a second
SIPI, waits again, and otherwise prints `SIPI timeout` and leaves the CPU offline.

The trampoline page is not executable in the kernel's page tables, so the AP
reaches long mode on the boot tables, jumps to `ap_enter_kernel` in the kernel
image, and switches to the kernel's tables there
([mmu.md](mmu.md#x86-64-paging)).

The AP enters `ap_entry_64()`, which installs its TSS before any interrupt can
fire, initialises its local APIC and timer, marks itself online, waits for the
scheduler, creates its idle task (`scheduler_init_secondary()`) and calls
`scheduler_start()` with its own CPU id. Interrupts stay masked until
`scheduler_start()` enables them, after it has set the current task and
`preempt_disabled`. The wait is much longer than a tick period, so a timer interrupt
is normally pending by then; it is taken with `preempt_disabled` set, counted, and
does not switch. `scheduler_start()` then switches to the first task and never
returns to the boot stack. Until #1550 the AP enabled interrupts itself, the pending
tick switched it away early, and that hid a `scheduler_start(0)` naming CPU 0's run
queue. `test_ap_scheduler_start_own_cpu` and
`test_ap_pending_boot_tick_does_not_switch` check both halves, and the `apstart` step
of `make test-sched-wake PLATFORM=X86_64` repeats them with no tick pending.

---

## Per-CPU data

Run queues, their locks, the current-task pointers, `preempt_disabled[]`,
`reschedule_pending[]`, the wake records and the counters are ordinary cacheable
arrays with one 64-byte cache line per CPU (#1263). The layout rule, the
declaration macros and the audit table are in `scheduler.md`, "Per-CPU data
layout".

**Coherency.** The L1 and L2 caches of Cortex-A76 and Cortex-A78AE are coherent in
hardware for Normal Write-Back Inner Shareable memory, with no enable bit. Shared
kernel state needs locks or acquire/release ordering and no cache maintenance
(#1193, [ADR 0007](adr/0007-cross-cpu-coherency.md)). Cache maintenance is for device
DMA, page tables, and the caches-off reads in step 3 above.

**Ordering.** `smp_mb()`, `smp_rmb()` and `smp_wmb()` (`kernel/include/spinlock.h`)
order accesses between CPUs; most code needs only a lock or `__atomic_*` with
acquire/release. Locks, including the barrier-only mode before the MMU is on, are
described in `lockdep.md`, "The lock itself".

---

## Scheduling on each CPU

Each CPU has its own run queue, idle task and `rq_lock`. `schedule()` runs on the
CPU that calls it and only ever switches that CPU; its steps are in
`scheduler.md`, "`schedule()`, step by step". Two things matter for code that crosses
CPUs:

- **A woken or migrated task can be queued before its old CPU has saved its
  registers.** `schedule()` never switches in a task whose `on_cpu` it still reads
  as 1; it runs something else or idles and polls ([ADR 0008](adr/0008-switch-in-window.md)).
- **Queueing is not enough to make it run.** The target CPU may be idle, so every path
  that queues a task on another CPU calls `smp_notify_cpu()` after releasing that
  CPU's `rq_lock`.

### Sleep/Delay

`task_sleep_ms()` (`kernel/sched/task_sleep.c`) blocks the task and puts it on one
global sleep queue. `scheduler_tick()` on every CPU calls `task_wake_sleepers()`
first, so whichever CPU ticks first after the deadline wakes the sleeper, and
notifies its CPU when that is another one. The resolution is one tick.

### Task Initial DAIF

Every task starts with interrupts masked: `task_create()` writes
`context.daif = 0x080`, and `switch_to` (`kernel/arch/arm64/context.S`) restores
DAIF last, just before its `ret`. No timer interrupt can therefore land on a
half-restored context. `task_entry_trampoline()` (`kernel/sched/task.c`) then
finishes the switch and unmasks where `task_entry_unmasks_irq(cpu)` says so:

| Build | Unmasked at task entry |
|---|---|
| `SECONDARY_PREEMPT=ON` (the Pi 5 and Jetson defaults), `PI5_FIQ_TIMER`, QEMU | Every CPU (`PI5_FIQ_TIMER` clears I and F) |
| Pi 5 / Jetson without `SECONDARY_PREEMPT` | CPU 0 only. A secondary's timer ISR would call `schedule()` directly, which corrupts the abandoned frame on real hardware |
| x86-64 | Not applicable; its own context code sets the flags |

Before #1047 nothing unmasked them, so a running task was never preempted.
`test_task_entry_unmasks_irq` (`kernel/tests/test_scheduler.c`) checks a new task's
DAIF on CPU 0 and CPU 1.

### Secondary-CPU Preemption (`SECONDARY_PREEMPT`)

Calling `schedule()` directly from a timer ISR on real ARM64 hardware
corrupts the abandoned exception frame and hangs the CPU. These builds
use an ELR trampoline instead (`kernel/sched/preempt.c`,
`resched_trampoline` in `kernel/arch/arm64/vectors.S`): the timer IRQ
handler (`scheduler_tick()`) sets `reschedule_pending[cpu].v = 1`, and
`maybe_arm_resched_trampoline()` saves the interrupted ELR and SPSR and
points the exception return at the trampoline, with interrupts masked.
`eret` then lands in the trampoline in task context, which calls
`schedule()` and afterwards returns to the saved address. Nothing is armed
while `preempt_disabled[cpu]` is set or when the interrupted context is not
EL1h or EL2h.

A tick that interrupts EL0 needs no trampoline (#1673). `el0_irq` and `el0_fiq`
call `preempt_el0_irq_exit()` once the handler has returned. If a
reschedule is pending and `preempt_disabled[cpu]` is clear, it calls
`schedule()` on the task's own kernel stack, where the trap frame holds the EL0
state, as in `SYS_YIELD`. Unlike a `schedule()` inside the ISR, this one runs
with the handler's C frames gone, after `lockdep_irq_exit()`, and with the
task's DAIF. (The end-of-interrupt write is no difference: the tick handlers
send it before `timer_handler()`.) The evidence that this works on hardware is
the runs on jetson-nano-1 and pi-5-1 in `docs/evidence/el0-preempt-1673/`
([`testing.md`](testing.md#preemption-of-el0-code-1673)).
Pi 5 and Jetson builds without `SECONDARY_PREEMPT` are not covered: an EL0 loop
without system calls can keep its CPU there.

The feature is gated behind the `SECONDARY_PREEMPT` compile-time option:

| Build invocation | Effect |
|---|---|
| *default* (QEMU, x86-64) | Trampoline not compiled. QEMU's emulated timer allows `schedule()` from the ISR; x86-64 has no ELR. |
| *default* (Pi 5) | The Makefile sets `SECONDARY_PREEMPT ?= ON` for `PLATFORM=RASPI5`, and CMake defaults `COOP_PREEMPT` to OFF there (#777). Trampoline compiled; PPI 26 drives true HW preemption on every CPU. The patched BL31 is not needed for this: with the kernel at EL2 the ticks also arrive on the firmware's built-in BL31 (pi-5-2, 2026-12-07, [capture](evidence/bench-1394/pi5-2-final-72581507.txt)). |
| *default* (Jetson) | `JETSON_HW_TICK=ON` implies `SECONDARY_PREEMPT=ON COOP_PREEMPT=OFF` (Makefile and CMake since #1050; before that the build kept `COOP_PREEMPT=ON` with no trampoline). Trampoline compiled; PPI 26 drives true HW preemption on every CPU under the patched tegra234 BL31. |
| `make kernel SECONDARY_PREEMPT=ON` | The same, stated explicitly. On QEMU ARM64 it is an opt-in that builds the boards' path there for tests (`make test SECONDARY_PREEMPT=ON`, #1673); on x86-64 the option has no effect. |
| `make kernel PI5_SECONDARY_PREEMPT=ON` | Deprecated alias. Sets `SECONDARY_PREEMPT=ON`. Kept so existing Pi 5 Makefile invocations continue working. |

**Boot-time MPIDR uniqueness check (#137):** when
`SECONDARY_PREEMPT` is defined, `preempt_check_cpu_mpidr(this_cpu)`
runs once per CPU — from `scheduler_init` on the boot CPU and from
`secondary_init` on each secondary. It looks up the caller's MPIDR
in `cpu_logical_map[]` (the same path the asm trampoline uses via
the `ARM64_GET_LOGICAL_CPU` macro in `kernel/include/cpu_id_asm.h`)
and panics if the result disagrees with the caller's known logical
CPU id. The legacy `(mpidr & 0xFF) | ((mpidr >> 8) & 0xFF)` fold
collided on Jetson dual-cluster CPUs 4/5 (`MPIDR=0x10200, 0x10300`);
PR #647 replaced it with the cpu_logical_map[] lookup so the
trampoline handles every supported MPIDR encoding correctly. The
pure helper `preempt_trampoline_cpu_for_mpidr(mpidr)` is exercised
by `test_mpidr_lookup` (`kernel/tests/test_mpidr_lookup.c`) with
Pi 5 / QEMU / Jetson encodings.

### Idle and wake, by build

`idle_task_func()` (`kernel/sched/sched.c`) loops: wait for an interrupt or event,
then `yield()`, whose `schedule()` picks up whatever was queued. How it waits, and
what ends the wait when another CPU queues a task, depends on the build:

| Build | CPU | Waits in | Checked, masked, before waiting | A wake from another CPU ends the wait |
|---|---|---|---|---|
| QEMU; Pi 5 default; Jetson default (`JETSON_HW_TICK=ON`) | all | WFI, IRQs masked | `idle_may_wait()` | at once: SGI 1 |
| Jetson with `JETSON_HW_TICK` or `SECONDARY_PREEMPT` off | 0 | does not wait: calls `yield()` in a loop. With `JETSON_HW_TICK=OFF` no timer interrupt would end a WFI; with only `SECONDARY_PREEMPT` off it takes the same branch | not applicable | at its next `yield()` |
| | 1-5 | WFE | `idle_may_wait()`, with nothing unmasked first. No wake record is needed: SEV is latched in the event register | at once: SEV |
| Pi 5 `SECONDARY_PREEMPT=OFF` | 0 | WFI, IRQs masked | `idle_may_wait()`; no wake record on this build | **at its next tick, up to 10 ms** (SEV does not end WFI) |
| | 1-3 | WFE | as above | at once: SEV |
| Pi 5 `PI5_FIQ_TIMER` (experimental) | all | WFI, IRQ and FIQ masked | `idle_may_wait()`; no wake record on this build | **at its next tick, up to 10 ms** |
| x86-64 | all | `sti; hlt` after `cli` | `idle_may_wait()` | at once: vector 49 |

The first row is exactly the set of ARM64 builds that define `SMP_NOTIFY_SGI`
(`kernel/include/smp.h`). The branches are chosen in this order: `PLATFORM_X86_64`; on Pi 5
and Jetson `PI5_FIQ_TIMER`, then `SECONDARY_PREEMPT` (on Jetson together with
`JETSON_HW_TICK`), then the platform's fallback; QEMU last. On every QEMU and default build
each CPU takes its own 100 Hz tick (`timer_start()` in `scheduler_start()`), so a wake that
is lost costs at most 10 ms there and does not hang the CPU.

`idle_may_wait()` (`sched.c`) is that masked check, and every idle branch that waits must
use it. It tests three things:

- **`idle_waiting()`**: a queued task that `schedule()` refused to switch in because
  its old CPU has not released it yet (`on_cpu`). Idle polls for that release instead
  of waiting.
- **`smp_idle_wake_seen()`**: a wake interrupt that was already taken, so it can no
  longer end the wait. On ARM64 it is `smp_wake_sgi_seen[cpu]`, set by every SGI 1
  taken. On x86-64 it is `smp_resched_ipi_dropped[cpu]`, set only when the IPI
  arrived inside the switch window and could not call `schedule()`. On both, the idle
  loop clears it with `smp_idle_wake_clear()` just before its `yield()`. Builds that send
  no wake interrupt have no record and the function returns false.
- **The CPU's own run queue is not empty** (#1558). This covers a task the CPU queued for
  itself from an interrupt handler: `smp_notify_cpu()` skips the calling CPU, so there is
  neither an interrupt nor a record. A tick that lands in the switch window does this when
  it wakes a sleeper, because it cannot reschedule there. A device interrupt that wakes a
  task (RTL8168, Hailo) never reschedules, so it does this in the switch window, in the
  trampoline, and between idle's `schedule()` and this masked check. Before this test the
  CPU then waited with the task queued until its next interrupt, at most one tick (10 ms).
  A device interrupt that itself ended the wait was never late: idle's `yield()` follows. The
  queue head is read without the lock, which is enough: this CPU's handlers are masked,
  and a remote insert the read misses is followed by its own interrupt.

A queued task cannot keep idle spinning: `schedule()` switches in the head of the queue
without looking at affinity or isolation, or sets the `idle_waiting()` record.

`COOP_PREEMPT` does not change how a CPU idles; it adds a synthetic tick at the
entry of `schedule()` (`coop_preempt_maybe_tick()`) where the timer interrupt is not
delivered. It is on in the Jetson `JETSON_HW_TICK=OFF` build. A Pi 5 without
`SECONDARY_PREEMPT` should turn it on as well: the two spellings needed are in
`fact-sheets/preemption.md`.

The WFI must be entered with interrupts masked (a pending interrupt still ends it), and
the unmask must be inside the loop: a tick that preempts idle saves idle's DAIF with
I set, and the loop is what clears it again.

### Inter-Processor Interrupts (IPI) / Cross-CPU Notification

One use: telling another CPU that a task was put on its run queue. There
is no TLB-shootdown IPI.

#### A wake, step by step

What happens when CPU A wakes a blocked task that is then placed on CPU B.
Each step relies on the one before it.

1. **A, under the wait's own lock** (queue lock, mutex guard, or sleep-queue lock),
   unlinks the task and calls `task_wake_locked()`: it sets `in_transit`, stores
   READY, waits until no inspector holds the task's `wait_lock`, and clears
   `wait_kind`/`wait_obj`. `in_transit` tells a concurrent kill, terminate or migrate
   that the task is READY but on no queue yet, so they retry instead of reclaiming it
   (#1147, #1241; `scheduler.md`, "Blocking, waking and kill").
2. **A** calls `scheduler_wake_task()`, which picks B (the pi_mutex hand-off keeps the
   task's `assigned_cpu` through `scheduler_wake_task_on()` instead, if that CPU runs)
   and, in `enqueue_task()`, links the task into B's queue under B's `rq_lock`,
   setting `assigned_cpu` and clearing `in_transit` under that lock.
3. **A** releases that `rq_lock` and then calls `smp_notify_cpu(B)`. The wait's lock may
   still be held here (`wake_one()` in `ipc.c` does that); the target's `rq_lock` must
   not be, because B needs it as soon as the interrupt lands. `sched_migrate_task()`
   notifies after releasing both `rq_lock`s and `wait_lock`. `smp_notify_cpu()` masks
   interrupts itself where it has to. On ARM64 `gic_send_sgi()`
   issues DSB ISHST before the register write, so the queue entry is visible before
   the interrupt exists.
4. **B** takes the interrupt, or leaves WFI with it pending, and reaches `yield()`.
   If the interrupt came before B's masked check, the record makes B skip the wait.
5. **B**'s `schedule()` takes its own `rq_lock`, sees the task, and switches to it once
   its `on_cpu` reads 0.

From step 2 on, the task may run, exit and be reclaimed at any moment, so A must not
touch it after `scheduler_wake_task()` unless something else keeps it alive.

When B is busy, ARM64 does not preempt it: the interrupt only leaves the record, and the
task waits for B's next `schedule()`. On x86-64 the interrupt handler calls `schedule()`
itself, so B may switch at once.

A change to this path should keep `make test-sched-wake` green (it forces the windows
named below) and re-measure `bench ipc`.

**Measured.** A blocking round trip between two CPUs (`bench ipc cross`) fell from about
10 ms to 2.0-2.2 us on jetson-nano-2 and 2.9 us on pi-5-1; the same change set made
the same-CPU round trip 10.2 % and 6.9 % slower. Runs, method and the Pi 5 figure's "below method" mark:
[`results.md`](results.md#cross-cpu-ipc-after-the-wake-interrupt).

#### `smp_notify_cpu()` — platform-neutral API

All platforms route through the common `smp_notify_cpu(logical_cpu)`
API (`kernel/include/smp.h`), called after a task is put on the target
CPU's run queue (and that CPU's `rq_lock` released). Per-platform:

| Platform | Implementation | Notes |
|---|---|---|
| ARM64, idle in WFI (`SMP_NOTIFY_SGI`: QEMU virt; Pi 5 with `SECONDARY_PREEMPT` and without `PI5_FIQ_TIMER`, the default; Jetson with `JETSON_HW_TICK` and `SECONDARY_PREEMPT`, the default) | `gic_send_sgi(SGI_RESCHED, cpu)`, SGI 1 to that CPU only | Ends the target's WFI. The handler (`smp_resched_sgi_handler`) counts it (`smp_resched_sgi_count[cpu]`) and sets `smp_wake_sgi_seen[cpu]`, which makes the idle loop skip its next WFI (see "The idle loop's record of the SGI" below); the idle loop's `yield()` runs `schedule()`. A busy target takes one short IRQ and keeps running (no preemption). #1396. |
| ARM64, without `SMP_NOTIFY_SGI` (Jetson `JETSON_HW_TICK=OFF` or `SECONDARY_PREEMPT=OFF`, Pi 5 `SECONDARY_PREEMPT=OFF`, `PI5_FIQ_TIMER`) | `__asm__ volatile("sev")` broadcast | Wakes every CPU in WFE. CPU 0 does not wait in WFE on any of these builds, and under `PI5_FIQ_TIMER` no CPU does; see "Idle and wake, by build" for what a wake does there. No SGI on stock-BL31 Jetson: its BL31 routes NS IRQs to EL3. |
| x86-64 | LAPIC IPI on `RESCHED_VECTOR` (49) | `kernel/arch/x86_64/platform_x86.c`. Handler calls `schedule()` directly — not `scheduler_tick()` — so quantum accounting stays owned by the local LAPIC timer. A kick that lands in the switch window (`preempt_disabled`, #1236) cannot call `schedule()`; the handler records it in `smp_resched_ipi_dropped[cpu]` and the idle loop, which checks the record between `cli` and `sti; hlt`, skips the halt (#1396). Runs on the interrupted task's stack (IST=0). |

**Why an SGI and not WFE (#1396).** SEV is a WFE wake-up event only; it
does not end WFI. The default Pi 5 and Jetson builds idle in WFI on every
CPU because the per-CPU timer tick must preempt on the secondaries, so
with SEV a task queued to an idle CPU waited for that CPU's next tick
(`bench ipc cross` p50 9.999 ms on Pi 5, 10 ms tick). Idling in WFE with
IRQs unmasked would let the tick and SEV both end the wait, but every
`spin_unlock` in the system issues SEV and sets every CPU's event
register, including the unlocking CPU's own, so an idle WFE loop wakes
on all lock traffic: measured in coherency run 3, 53,000 to 205,000 idle
passes per second per CPU at rest on Jetson against 100 with WFI (#1226,
closed unmerged). A directed SGI wakes exactly the CPU that gained work.

**The idle loop's record of the SGI (#1396 round 2).** An interrupt
pending at the CPU interface ends WFI even with PSTATE.I set, so an SGI
that is still pending when the idle loop reaches its masked
check-then-WFI (ADR 0008) ends the WFI at once. But the idle loop also
runs with IRQs unmasked outside WFI: from the end of its `yield()`
(whose `schedule()` saw the queue empty, or which just switched idle
back in) to the `msr daifset` at the top of the next pass. An SGI taken
there ends no WFI. The first version of the handler only counted, so the
loop then masked, found no `switch_in_waiting` task and waited in WFI
with a task queued until its next tick: one round trip of 10.003 ms in
about 12,000 cross wakes on pi-5-1 (`bench ipc cross`), and the shape
`test_wake_in_idle_pre_wfi_window` forces with the race_inject point
`RI_S0_IDLE_PRE_MASK`. The handler now sets `smp_wake_sgi_seen[cpu]`;
the idle loop reads it in the masked check (`smp_idle_wake_seen()`),
skips the WFI when it is set, and clears it just before `yield()`
(`smp_idle_wake_clear()`). Only the owning CPU touches its cell, and the
read is done with IRQs masked, so the handler cannot run between the read
and the WFI. An SGI taken before the clear belongs to a task queued
before it, which the following `schedule()` sees; one taken after it
leaves the flag set for the next masked check. That `schedule()` sees the
task because the sender queued it under the target's `rq_lock`, released
the lock, and `gic_send_sgi` issued DSB ISHST before writing the SGI
register: the stores are complete for every CPU before the SGI exists,
so the DSB is load-bearing. An SGI taken while a task runs leaves the
flag set, so the next idle entry skips one WFI (one extra idle pass).
The full argument is the comment in `idle_task_func`.

**Counting sends and takes; who wakes whom.** `smp_resched_sgi_sent[s].to[t]`
counts the SGIs CPU s sent to CPU t (owner row, IRQs masked, exact).
`bench ipc cross` prints `Wake SGIs sent/taken` per side: one per round
trip plus the bench's own set-up and tear-down wakes and any other wake
aimed at that CPU during the run, so the counts vary by one or two
between runs; taken below sent means SGIs merged with one already
pending at the target (one pending state per SGI per target, per source
CPU on GICv2), not a lost wake. `bench idle-wakes` prints `sent=` next
to `resched_sgis=` per CPU and an `iw-src` line per (sender, target,
task, call site, inside-tick) seen during its interval: the wake-source
trace (`SMP_WAKE_TRACE`, one load per notify while off).

**Cost at rest.** A sleeping task is woken by whichever CPU's tick finds
it expired, and since #1396 that wake ends the sleeper's CPU's WFI at once
instead of waiting for its own tick. CPU 0, which runs `net_pump`, therefore
wakes about 50 times a second more than before at rest on Pi 5 and about 50
to 71 more on Jetson (150, 167 and 172 passes per second on three boots;
see "What sets the rate" below); each extra wake is one sleeper served up to
a tick earlier. The secondaries gain nothing on Pi 5 and at most 2 per
second on Jetson. `bench idle-wakes`, 5 s at rest, baseline fbbd0ebf (3
boots, one run each) against 30bfe0e1 (2 boots, 2 runs each) and 05148502
(1 boot, 1 run):

| Board | CPU | Idle passes/s before | Idle passes/s after | Passes in 5 s after | Ticks + SGIs in 5 s after |
|---|---|---|---|---|---|
| pi-5-1 | 0 | 100.0-100.1 | 150.0-150.3 | 751-752 (5 runs) | 500 + 252 |
| pi-5-1 | 1-3 | 99.8-100.0 | 99.8-99.9 | 500 | 500-501 + 0 |
| jetson-nano-2 | 0, boot 1 | 100.8-101.7 (3 boots) | 150.4-150.5 | 753 | 501 + 243 to 245 |
| jetson-nano-2 | 0, boot 2 | as above | 167.4-167.5 | 838 | 500 + 333 to 334 |
| jetson-nano-2 | 0, boot 3 (05148502) | as above | 171.7 | 859 | 501 + 353 |
| jetson-nano-2 | 1-5 | 99.8-100.0 | 99.9-101.9 | 500-510 | 500-501 + 2 to 11 |

Every idle pass is accounted for by a tick or an SGI, except 4 to 9 per 5 s
on Jetson's CPU 0, which took 4 to 8 such passes before the change as well
(interrupts other than these two). An SGI that arrives while the CPU is
awake, or together with its tick, adds no pass, so the Jetson secondaries
show up to 7 passes fewer than ticks + SGIs, and one Pi 5 run one fewer. No CPU spins. The senders
(`iw-src` lines) are all tick-time sleeper wakes: `net_pump` on CPU 0 (251 of
252 SGIs on Pi 5; on Jetson every one of CPU 0's on boot 1, 326 of 333 to 334
on boot 2 and 345 of 353 on boot 3), the shell's own sleep, and on Jetson
`rtl_watch` and `fan_ctl`.

**What sets the rate of `net_pump`'s wakes.** The pump polls and then sleeps
10 ms, and the first tick of any CPU after that deadline wakes it, so one
cycle is 10 ms plus the gap to the next tick. How long the gap is depends on
how the CPUs' 100 Hz ticks are offset from each other. All ticks together:
the deadline falls just after them and the pump waits for the next round, 20
ms a cycle, 250 wakes in 5 s. Six ticks spread evenly: 11.7 ms a cycle, 429
wakes, of which the one sixth found by CPU 0's own tick needs no SGI, leaving
357. The measured 251 on Pi 5 is the first case, and 243 to 245, 326 and 345
on the three Jetson boots fall from there up to the second; on boot 3 the
five other CPUs sent nearly equal shares (58 to 79 each). Nothing aligns the
ticks (each CPU arms its timer during its own bring-up), so the offsets can
differ by boot. The arithmetic follows from the code (`net_pump_task_entry`,
`task_wake_sleepers`); the tick offsets themselves were not recorded on these
boots, so the split per boot is inferred, not measured.

**Groups and firmware.** Both patched BL31s leave SGIs 0-7 in Group 1
Non-secure, so no TF-A change is needed: Pi 5's TF-A writes
`GICD_IGROUPR0 = ~0` on every CPU (`gicv2_pcpu_distif_init`, no secure
SGIs); Tegra234's TF-A sets every SGI/PPI to G1NS
(`gicv3_ppi_sgi_config_defaults`) and makes only SGI 8 (SDEI) secure,
and `tools/tfa-patches/0004-*` touches the PPI bits only. QEMU virt's
GICv2 has no Security Extensions; everything stays in Group 0, signalled
as IRQ (#1051). SGI 0 is left to the Pi 5 `timdiag sgi` probe.

**Addressing.** GICv3 (Jetson) sends through `ICC_SGI1R_EL1` with the
target's affinity from `cpu_logical_map[]` (`gic_v3_sgi1r_for_mpidr`):
Aff3.Aff2.Aff1 plus the Aff0 bit in the target list. The old encoding put
`1 << logical_cpu` in the Aff0 list with Aff1 = Aff2 = 0, which addresses
no Jetson CPU but CPU 0 (Aff0 is always 0 there; the #909 fix covered
SPI routing only). GICv2 (Pi 5, QEMU) uses the CPU-interface bit each
CPU reads from its banked `GICD_ITARGETSR0` at `gic_cpu_init`.

**EOI of a GICv2 SGI.** `GICC_IAR` for an SGI carries the source CPU in
bits [12:10] and the EOI must write that same value back. The handler
used to EOI with the ID only (`IAR & 0x3FF`), which would leave an SGI
from any CPU but CPU 0 active, and an active SGI is not signalled again.
`gic_acknowledge()` now returns the whole IAR and `gic_end_interrupt()`
takes it back (`GIC_IAR_INTID()` gives the ID).

**Callers** (each needs an idle target to run `schedule()` promptly;
none needs a busy target preempted): `enqueue_task()` (new tasks through
`scheduler_add_task()` and `scheduler_add_task_to_cpu()`; IPC, sleepers,
`pi_mutex` hand-off and load balancing through `scheduler_wake_task()` and
`scheduler_wake_task_on()`),
`sched_reposition_task()` and `sched_migrate_task()`.

**Tests** (`kernel/tests/test_cross_cpu_wake.c`).
`test_wake_of_idle_cpu_is_well_under_a_tick` wakes a task on an idle CPU
at a random phase of its tick, 200 attempts per run. Under deterministic
virtual time (QEMU `-icount shift=0,sleep=off`) the SEV-only notify left
1,086 of 1,200 wakes over 1 ms (median about 5 ms, every slow wake ending
on the target's tick) and the SGI left 0 of 1,200 (4 us each).
`test_wake_ping_pong_between_secondaries` bounces a message between CPUs
1 and 2, 500 round trips each way, so every wake lands on a CPU that has
just blocked (the `bench ipc cross` path); a round trip of 1 ms or more is
slow. `test_wake_in_idle_pre_wfi_window` (RACE_INJECT=ON test kernels)
delays the target at `RI_S0_IDLE_PRE_MASK` and sends into the delay; the
counting-only handler left the worker waiting for the target's tick.
The test also reads the target's SGI count before the send and 100 us
after it (`sgi_in_delay=`), which shows that the SGI was taken inside the
delay and not left pending across it. Grading is strict (no slow attempt)
on Pi 5 and Jetson and in a test kernel built with `XWAKE_STRICT=ON` (the
icount runs); there the pre-WFI test also fails on any forced wake that
waited for a target tick and on any SGI not taken inside the delay.
`test_wake_in_switch_window` (SWITCH_WINDOW_TEST=ON test kernels) holds the
switch window of a CPU going idle until it has taken the interrupt of a wake
sent into it. On x86-64 that is the kick the handler drops; with the idle
loop's check of the drop record removed, 500 of 1000 such wakes waited for
the tick (after each lost one the tick itself switches idle out past its
`hlt`, and the next wake gets through).
`make test-sched-wake` runs the forced tests and the strict icount ones
(docs/testing.md "Cross-CPU Wake Tests"). Under the normal real-time `make test`
QEMU a busy host holds a vCPU off a core for milliseconds: with six busy
loops on an 8-core host at load average 10 to 13, single runs were up to
46.5% slow on the idle test with the fix (57.5% on `8197e79b`, the tree
before the lost-wake fix; ping-pong up to 35.9%). So there a run fails only when more than 75% of its graded
attempts are slow: every run of the SEV-only notify was 88 to 100% slow
(30 runs, quiet and loaded), and the forced pre-WFI window before the fix
100%. `test_spawn_returns_id_of_finished_task`
(RACE_INJECT=ON) holds `slm_task_create()` 20 ms after its add at
`RI_S0_SPAWN_AFTER_ADD` and fails if it returns 0: a task woken at once can
exit and be reaped before its creator continues, so the creator reads the
id before the add (also Lua's task create). `test_gic.c` checks the
GICv3 encoding for every Jetson MPIDR and that SGI_RESCHED reaches every
CPU from CPU 0 and from the last CPU, three times each.

**x86-64 vector table:**

| Vector | Purpose | IST |
|---|---|---|
| 48 | LAPIC timer (100 Hz, `scheduler_tick`) | 0 |
| 49 | Reschedule IPI — `smp_notify_cpu` target | 0 |

Both run on the interrupted task's kernel stack. A1 in
`docs/archive/plans/x86-64-capstone-gap-closure-plan.md` originally put them
on IST1, but both handlers can call `schedule()` from the ISR: on IST1 the
outgoing task's saved RSP pointed into the shared per-CPU IST stack, which
the next timer IRQ overwrote. `schedule()`'s SP-range guard panicked on
exactly this, so #237 moved them back to IST=0. The per-CPU TSS + IST1
stack are still installed, and #DF (vector 8) now uses IST1. A fault taken
with an unusable RSP (corrupted, non-canonical, or outside the mapped
range) escalates to #DF. With IST1, that double fault still prints its
register dump instead of becoming a silent triple fault. Ordinary
task-stack overflow does not fault, because task stacks have no guard
page; the stack canary and `schedule()`'s SP-range check catch it.

Both backends short-circuit when `logical_cpu == cpu_id()` (self-IPI
is redundant — the caller is already running) and when `logical_cpu >=
cpu_count` (stale `task->assigned_cpu` values from a prior migration).

#### Init-time broadcast

`scheduler_init()` ends with a plain `sev`. The secondaries are then polling
`scheduler_is_initialized()` with a timed delay, so nothing depends on it.

---

## Known limits

- The six scheduler issues left open after PR #1545 (#1262, #1260, #1495, #1441, #1440,
  #1438) and the same-CPU IPC cost (#1546): `scheduler.md`, "Known limits".
- `PI5_FIQ_TIMER` cannot deliver the tick as an FIQ on the shipped firmware (#1440,
  #1507) and keeps the 10 ms wake.
- A tick that lands in the switch window does not reschedule. If the CPU is switching to
  another task, not to idle, a sleeper that tick woke on the same CPU waits for the next
  `schedule()`, at most one tick. #1558 covered the switch to idle.
- The same delay, at most one tick, remains in the ELR trampoline (`SECONDARY_PREEMPT`
  builds). If its `schedule()` does not switch, `preempt_disabled` stays set until the
  trampoline clears it. A tick in that stretch can queue a sleeper on the same CPU but
  cannot reschedule, and an interrupted task other than idle then runs on.
- The per-CPU placement `bench smp` reports is not reliable (#1200).
- `smp_boot.S` and `STACK_SIZE` disagree on the boot-stack size (#1403).

---

## Source files

| File | Contents |
|---|---|
| `kernel/sched/smp.c`, `kernel/include/smp.h` | PSCI, CPU map, ARM64 bring-up, `smp_notify_cpu()`, wake counters |
| `kernel/arch/arm64/smp_boot.S` | Secondary entry point |
| `kernel/sched/sched.c` | Run queues, `schedule()`, `idle_task_func()`, migration, stealing |
| `kernel/sched/preempt.c`, `kernel/arch/arm64/vectors.S` | Reschedule trampoline |
| `kernel/arch/arm64/context.S`, `kernel/arch/x86_64/context.S` | `switch_to` |
| `kernel/sched/cpu_supervisor.c` | Pi 5 secondary recovery |
| `kernel/drivers/gic.c`, `kernel/drivers/timer.c` | Per-CPU interrupt and timer set-up, SGI send |
| `kernel/arch/x86_64/platform_x86.c`, `ap_trampoline.S`, `lapic.c`, `acpi.c` | x86-64 bring-up and IPI |
| `kernel/tests/test_cross_cpu_wake.c`, `test_integration.c`, `test_mpidr_lookup.c`, `test_percpu_layout.c` | Tests |

## See also

- [`scheduler.md`](scheduler.md), [`lockdep.md`](lockdep.md), [`ipc.md`](ipc.md)
- [`fact-sheets/smp.md`](fact-sheets/smp.md), [`fact-sheets/preemption.md`](fact-sheets/preemption.md)
- [`testing.md`](testing.md), "Cross-CPU Wake Tests"
- [ARM PSCI specification (DEN0022)](https://developer.arm.com/documentation/den0022/latest/)

*Last updated: 17 December 2026*
