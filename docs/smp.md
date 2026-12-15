# Symmetric Multi-Processing (SMP) for SLM-OS

This document describes the design and implementation of multi-core support in SLM-OS.

---

## Overview

SLM-OS targets ARM64 systems with multiple CPU cores. The QEMU virt machine emulates up to 4 cores by default, and the Jetson Orin Nano has 6 Cortex-A78AE cores.

**Goals:**
- Boot all secondary cores using PSCI
- Per-core run queues for load distribution
- Synchronization primitives (spinlocks)
- Inter-processor interrupts (IPI) for cross-core signaling

---

## PSCI (Power State Coordination Interface)

### What is PSCI?

PSCI is an ARM standard (DEN0022) that defines a software interface for power management between an OS and its supervisory firmware. It provides a portable way to:
- Power on/off CPU cores
- Put CPUs into idle states
- Reset or shut down the system

PSCI calls are made using either:
- **HVC** (Hypervisor Call) — when OS runs at EL1 without EL3 firmware
- **SMC** (Secure Monitor Call) — when EL3 firmware is present

### QEMU virt Machine

QEMU's virt machine provides built-in PSCI emulation:
- Uses **HVC** as the default conduit (no EL3 firmware)
- Secondary CPUs start in powered-off state
- Primary CPU (core 0) executes from the kernel entry point

The device tree specifies the PSCI method:
```
psci {
    compatible = "arm,psci-0.2";
    method = "hvc";
};
```

### CPU_ON Function

The `CPU_ON` function powers up a secondary core.

| Parameter | Register | Description |
|-----------|----------|-------------|
| Function ID | x0 | `0xC4000003` (64-bit) or `0x84000003` (32-bit) |
| target_cpu | x1 | MPIDR of target CPU (Aff0 for simple cases) |
| entry_point | x2 | Address where secondary core starts execution |
| context_id | x3 | Value passed to secondary core in x0 on entry |

**Return values (in x0):**

| Value | Name | Meaning |
|-------|------|---------|
| 0 | SUCCESS | CPU powered on successfully |
| -1 | NOT_SUPPORTED | Function not supported |
| -2 | INVALID_PARAMS | Invalid parameters |
| -3 | DENIED | Operation denied |
| -4 | ALREADY_ON | CPU already powered on |
| -5 | ON_PENDING | CPU power-on in progress |
| -6 | INTERNAL_FAILURE | Internal failure |
| -7 | NOT_PRESENT | CPU not present |
| -8 | DISABLED | CPU disabled |
| -9 | INVALID_ADDRESS | Invalid entry point address |

### Implementation

```c
/* PSCI function IDs */
#define PSCI_CPU_ON_64      0xC4000003
#define PSCI_CPU_OFF        0x84000002
#define PSCI_SYSTEM_OFF     0x84000008
#define PSCI_SYSTEM_RESET   0x84000009

/* Invoke PSCI via HVC */
static inline int64_t psci_call(uint64_t fn, uint64_t arg1,
                                 uint64_t arg2, uint64_t arg3) {
    register uint64_t x0 asm("x0") = fn;
    register uint64_t x1 asm("x1") = arg1;
    register uint64_t x2 asm("x2") = arg2;
    register uint64_t x3 asm("x3") = arg3;

    asm volatile("hvc #0"
        : "+r"(x0)
        : "r"(x1), "r"(x2), "r"(x3)
        : "memory");

    return (int64_t)x0;
}

/* Power on a secondary CPU */
int cpu_on(uint32_t cpu_id, uintptr_t entry_point, uintptr_t context_id) {
    return psci_call(PSCI_CPU_ON_64, cpu_id, entry_point, context_id);
}
```

---

## CPU Identification

### MPIDR_EL1 Register

Each core has a unique MPIDR (Multiprocessor Affinity Register):

```
MPIDR_EL1 layout:
┌─────────┬─────────┬─────────┬─────────┬───────┬─────────────────┐
│ Res0    │  Aff3   │  Aff2   │  Aff1   │ Res0  │      Aff0       │
│ [39:32] │ [31:24] │ [23:16] │ [15:8]  │ [7:0] │     [7:0]       │
└─────────┴─────────┴─────────┴─────────┴───────┴─────────────────┘
```

For QEMU virt with simple topology:
- Aff0 = core number (0, 1, 2, 3)
- Aff1, Aff2, Aff3 = 0

### Logical vs Physical CPU IDs

SLM-OS uses a mapping table to translate between logical CPU IDs (0, 1, 2, ...) and physical MPIDR values.

```c
#define MAX_CPUS 8

/* Maps logical CPU ID → MPIDR value */
uint64_t cpu_logical_map[MAX_CPUS];

/* Number of CPUs detected */
uint32_t cpu_count;
```

**Why a mapping table?**

Non-contiguous MPIDR values are common on real hardware:

| Cause | Example |
|-------|---------|
| Big.LITTLE | Big cores at 0x000-0x003, LITTLE at 0x100-0x103 |
| Multi-cluster | Cluster 0 at 0x000-0x002, Cluster 1 at 0x100-0x102 |
| Fused-off cores | Manufacturing defects disable cores, leaving gaps |
| Asymmetric configs | Clusters with different core counts |

The Jetson Orin Nano has 6 Cortex-A78AE cores arranged in two asymmetric clusters: cluster 0 holds CPUs 0–3 with MPIDR `0x000, 0x100, 0x200, 0x300` (Aff1-encoded), and cluster 1 holds CPUs 4–5 with MPIDR `0x10200, 0x10300` (Aff2 set). The legacy `(Aff0 | Aff1)` fold collapsed Aff2 silently and produced `2/3` for CPUs 4/5, colliding with cluster 0 cores 2/3 — fixed by routing all CPU-id resolution through `cpu_logical_map[]` (PR #647). See `kernel/tests/test_mpidr_lookup.c` for the regression coverage.

**Tradeoff:**

| Approach | Pros | Cons |
|----------|------|------|
| Direct MPIDR | Simpler, no table lookup | Breaks on non-contiguous MPIDR |
| Mapping table | Works on all platforms | Extra indirection, table maintenance |

SLM-OS uses the mapping table approach for portability. The overhead is minimal (one array lookup), and it ensures the OS works correctly on any ARM64 platform without code changes.

**Implementation:**

```c
/* Initialize during boot — primary populates table */
void smp_init_cpu_map(void) {
    /* CPU 0 is always the boot CPU */
    cpu_logical_map[0] = cpu_get_mpidr() & MPIDR_AFF_MASK;
    cpu_count = 1;

    /* Discover other CPUs from device tree or ACPI (future) */
    /* For now, assume contiguous for QEMU */
    for (int i = 1; i < MAX_CPUS; i++) {
        cpu_logical_map[i] = i;  /* Works for QEMU */
    }
}

/* Get logical CPU ID from MPIDR */
int cpu_logical_id(uint64_t mpidr) {
    uint64_t aff = mpidr & MPIDR_AFF_MASK;
    for (int i = 0; i < cpu_count; i++) {
        if (cpu_logical_map[i] == aff)
            return i;
    }
    return -1;  /* Unknown CPU */
}

/* Get current CPU's logical ID */
static inline uint32_t cpu_id(void) {
    uint64_t mpidr;
    asm volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
    return cpu_logical_id(mpidr);
}
```

---

## Per-CPU Data Structures

### Design

Per-CPU state is split between two structures:

**`struct per_cpu` (in `smp.h`)** — SMP-level data, used during boot and for CPU identification:

```c
struct per_cpu {
    uint32_t cpu_id;            /* Logical CPU ID */
    uint64_t mpidr;             /* Physical MPIDR value */
    volatile bool online;       /* True when core is up and running */
    void *stack_top;            /* Top of this CPU's boot stack */
    uint64_t boot_time_ns;      /* Time when this CPU came online */
};

extern struct per_cpu cpu_data[MAX_CPUS];
```

**`struct cpu_runqueue` (in `sched.c`)** — Scheduler-level data, one per CPU:

```c
struct cpu_runqueue {
    spinlock_t lock;            /* Per-queue lock (reduces contention) */
    struct task *head;          /* First task in run queue */
    struct task *tail;          /* Last task in run queue */
    struct task *idle_task;     /* This CPU's idle task */
    struct task *zombie;        /* Terminated task pending cleanup */
    uint32_t ready_count;       /* Tasks in this CPU's run queue */
};
```

### Accessing Per-CPU Data

Since there's no thread-local storage in bare metal, per-CPU data is accessed via:
1. Read MPIDR to get CPU ID
2. Index into global `cpu_data[]` or scheduler arrays

This requires a memory access for every per-CPU operation but is simple and reliable.

**Cache coherency note:** `struct per_cpu` is 40 bytes, so adjacent entries share 64-byte cachelines. It is written during boot only, so the sharing costs nothing afterwards; per-CPU data that is written at run time has one line per element (`docs/scheduler.md` "Per-CPU data layout", #1263). The caches are coherent on every supported core, so `cpu_data[]` needs no cache maintenance before secondary boot (see `docs/adr/0007-cross-cpu-coherency.md`).

---

## Secondary Core Boot Sequence

### Overview

1. Primary core (CPU 0) initializes kernel, VMM, GIC distributor
2. Primary calls `smp_init()` to bring up secondaries
3. For each secondary: call PSCI `CPU_ON` with entry point
4. Secondary cores execute `secondary_entry` in assembly
5. Each secondary initializes its GIC CPU interface, timer, stack
6. Each secondary enters idle loop waiting for work

### Boot Flow

```
Primary (CPU 0)                    Secondary (CPU 1-N)
─────────────────                  ──────────────────
kernel_main()
  ├─ vmm_init()
  ├─ gic_init()      ────────────► (powered off)
  ├─ timer_init()
  ├─ scheduler_init()
  └─ smp_init()
       ├─ cpu_on(1, entry, 0) ───► secondary_entry:
       │                             ├─ set SP (per-core stack)
       │                             ├─ enable FPU
       │                             ├─ gic_percpu_init()
       │                             ├─ timer_percpu_init()
       │                             ├─ mark cpu online
       │                             └─ idle loop
       ├─ cpu_on(2, entry, 0) ───► (same)
       └─ cpu_on(3, entry, 0) ───► (same)
```

### Per-Core Stacks

Each core needs its own stack:

```c
/* In linker script or static allocation */
#define BOOT_STACK_SIZE  (16 * 1024)  /* 16 KB per core */

alignas(16) uint8_t cpu_stacks[MAX_CPUS][BOOT_STACK_SIZE];

/* Stack top for CPU n */
#define CPU_STACK_TOP(n) ((uintptr_t)&cpu_stacks[n][BOOT_STACK_SIZE])
```

### Assembly Entry Point

```asm
.global secondary_entry
secondary_entry:
    /* x0 = context_id (passed from CPU_ON, contains cpu_id) */

    /* Set up stack for this core */
    ldr     x1, =cpu_stacks
    add     x1, x1, x0, lsl #14     /* x1 = cpu_stacks + cpu_id * 16KB */
    add     sp, x1, #(16 * 1024)    /* SP = top of stack */

    /* Enable FPU/SIMD */
    mov     x1, #(3 << 20)
    msr     cpacr_el1, x1
    isb

    /* Set exception vectors */
    ldr     x1, =exception_vectors
    msr     vbar_el1, x1
    isb

    /* Jump to C initialization */
    bl      secondary_init

    /* Should not return */
1:  wfi
    b       1b
```

---

## GIC Per-CPU Initialization

GICv2 has two parts:
- **Distributor** (shared) — initialized once by primary core
- **CPU Interface** (per-core) — initialized by each core

```c
void gic_percpu_init(void) {
    /* Enable CPU interface */
    mmio_write32(GICC_CTLR, 1);

    /* Set priority mask (accept all priorities) */
    mmio_write32(GICC_PMR, 0xFF);
}
```

Each core must also enable its own timer interrupt (PPI 27 for virtual timer).

---

## Synchronization Primitives

### Spinlock

Basic spinlock using ARM64 exclusive load/store:

```c
typedef struct {
    volatile uint32_t lock;
} spinlock_t;

#define SPINLOCK_INIT { .lock = 0 }

static inline void spin_lock(spinlock_t *lock) {
    uint32_t tmp;
    asm volatile(
        "   sevl\n"
        "1: wfe\n"
        "   ldaxr   %w0, [%1]\n"
        "   cbnz    %w0, 1b\n"
        "   stxr    %w0, %w2, [%1]\n"
        "   cbnz    %w0, 1b\n"
        : "=&r"(tmp)
        : "r"(&lock->lock), "r"(1)
        : "memory"
    );
}

static inline void spin_unlock(spinlock_t *lock) {
    asm volatile(
        "   stlr    wzr, [%0]\n"
        : : "r"(&lock->lock) : "memory"
    );
}
```

**Key instructions:**
- `ldaxr` — Load-Acquire Exclusive (acquire semantics)
- `stxr` — Store Exclusive (returns 0 on success)
- `stlr` — Store-Release (release semantics)
- `wfe` — Wait For Event (low power wait)
- `sevl` — Send Event Local (ensure first WFE doesn't block)

### Ticket Lock (Fairer)

For better fairness under contention:

```c
typedef struct {
    volatile uint16_t next;
    volatile uint16_t owner;
} ticket_lock_t;

void ticket_lock(ticket_lock_t *lock) {
    uint16_t ticket = __atomic_fetch_add(&lock->next, 1, __ATOMIC_RELAXED);
    while (__atomic_load_n(&lock->owner, __ATOMIC_ACQUIRE) != ticket) {
        asm volatile("wfe");
    }
}

void ticket_unlock(ticket_lock_t *lock) {
    uint16_t next = lock->owner + 1;
    __atomic_store_n(&lock->owner, next, __ATOMIC_RELEASE);
    asm volatile("sev");  /* Wake waiters */
}
```

---

## Multi-Core Scheduler

### Per-Core Run Queues

Each core has its own run queue with a per-queue lock (reduces contention vs. a global lock). Tasks are inserted in priority order (highest `effective_priority` first, FIFO within same priority).

### Task Affinity

Tasks can be pinned to specific cores or allowed to migrate:

```c
/* In struct task */
uint32_t cpu_affinity;      /* CPU_AFFINITY_ANY or specific CPU ID */
uint32_t assigned_cpu;      /* CPU this task is currently assigned to */
```

### Deadline Boost

Tasks with `deadline_ns > 0` get their `effective_priority` boosted as the deadline approaches:
- More than 100ms remaining: no boost
- 50–100ms remaining: +1 priority
- 10–50ms remaining: boost to HIGH (6)
- Under 10ms or missed: boost to CRITICAL (7)

### Schedule Function

The `schedule()` function runs on each CPU independently:
1. Clean up zombie (terminated) task from previous cycle, if its slot still has the generation recorded when it was parked (#1213; see `docs/scheduler.md` "Task Slot Reclaim")
2. If current task is RUNNING, set to READY and re-insert in priority order
3. Pick highest-priority task from queue (or idle task if empty)
4. Context switch via `switch_to()` (saves/restores callee-saved regs, FPU, DAIF); the resumed side then clears the outgoing task's `on_cpu` with a store-release (`sched_finish_switch`)

### Sleep/Delay

`sleep_ms()` and `sleep_us()` provide timer-driven delays using the ARM generic timer counter. The sleeping task calls `yield()` in a loop until the target tick count is reached. Other tasks (including idle) run during the wait. Minimum precision is one scheduler tick (~10ms).

### Idle Task DAIF

The idle task's IRQ unmask (`msr daifclr, #2`) must be inside the `while(1)` loop, not before it. When idle is preempted by the timer ISR, ARM hardware masks IRQ on exception entry, and `context.S` saves this masked DAIF. On resume, the restored DAIF would keep IRQ masked, causing `wfi` to hang. Re-clearing DAIF each iteration prevents this.

### Task Initial DAIF — Masked Through the Switch, Unmasked at Entry

All tasks are created with `DAIF.I=1` (IRQ masked). `task_create()` in `kernel/sched/task.c` writes `task->context.daif = 0x080`, and `context.S:126-128` restores DAIF early in the switch sequence — before GP registers and SP are fully loaded.

Rationale: on real ARM64 hardware (Pi 5, Jetson), a timer IRQ taken mid-context-restore causes the ISR to run on a partially-restored task context, corrupting state. Starting the switch with IRQs masked closes this window.

Once the restore is complete, `task_entry_trampoline()` (also in `task.c`) unmasks IRQs before calling the task's entry function. `task_entry_unmasks_irq(cpu)` decides where, using the same rules `scheduler_start()` applies:

| Build | Unmasked at task entry |
|---|---|
| `SECONDARY_PREEMPT=ON` (the Pi 5 and Jetson defaults), `PI5_FIQ_TIMER`, QEMU | Every CPU (`PI5_FIQ_TIMER` clears I and F) |
| Pi 5 / Jetson without `SECONDARY_PREEMPT` (Jetson `JETSON_HW_TICK=OFF`, or `JETSON_HW_TICK=ON SECONDARY_PREEMPT=OFF`) | CPU 0 only. A secondary's timer ISR would call `schedule()` directly, which corrupts the abandoned frame on real hardware |
| x86-64 | Not changed; its own context code sets up the flags |

Before #1047 nothing on the task path unmasked IRQs. `irq_restore()` and `spin_unlock_irqrestore()` put back the saved flags, which were still masked, and only the idle loop ran `daifclr`. Running tasks therefore never took a timer IRQ. Ticks landed only while idle ran, so there was no real quantum preemption of a running task, and on Pi 5 CPU 0 (whose shell never idles) recorded no ticks at all. `irqtest noirq` on pi-5-2 showed the shell at `DAIF=0x80` with PPI 26 pending. With the fix, the same probe shows `DAIF=0x0`, and CPU 0's tick count matches the other CPUs. `test_task_entry_unmasks_irq` in `kernel/tests/test_scheduler.c` checks a fresh task's DAIF on CPU 0 and CPU 1 against the helper.

Platform-specific consequence: timer IRQ delivery on Pi 5 and Jetson depends on the BL31 in use. Stock TF-A on either platform leaves the GIC PPI Group register EL3-owned with `SCR_EL3.IRQ/FIQ` routed to EL3, so timer IRQs never reach NS-EL1/EL2 (see `docs/archive/investigations/pi5-preemption-resolution.md`, `docs/archive/investigations/jetson-preemption-investigation.md`); these builds rely on `COOP_PREEMPT` (`coop_preempt_maybe_tick` in `kernel/sched/sched.c`) to synthesize ticks at `schedule()` entry via `CNTPCT_EL0` polling. With the patched BL31 (`tools/tfa-patches/0001-*` for Pi 5, `tools/tfa-patches/0004-*` for Jetson) and EL2/VHE, PPI 26 (CNTHP) delivers per-CPU at EL2 and `SECONDARY_PREEMPT=ON` enables true hardware preemption. It is the default on Jetson (under `JETSON_HW_TICK=ON`) and, since #777, on Pi 5. QEMU and x86-64 always have real timer-driven preemption. Run the `timdiag` shell command to inspect live GIC/timer state and confirm which mode is active.

### Secondary-CPU Preemption (`SECONDARY_PREEMPT`)

Calling `schedule()` directly from a timer ISR on real ARM64 hardware
corrupts the abandoned exception frame and hangs the CPU. The fix is
the ELR-trampoline infrastructure (`kernel/sched/preempt.c`,
`resched_trampoline` in `kernel/arch/arm64/vectors.S`): the timer IRQ
handler just sets `reschedule_pending[cpu] = 1` and rewrites the saved
`ELR_EL1` to point at the trampoline. `eret` then lands in the
trampoline in task context, which calls `schedule()` safely.

The feature is gated behind the `SECONDARY_PREEMPT` compile-time option:

| Build invocation | Effect |
|---|---|
| *default* (QEMU, x86-64) | Trampoline not compiled. QEMU's emulated timer allows `schedule()` from the ISR; x86-64 has no ELR. |
| *default* (Pi 5) | The Makefile sets `SECONDARY_PREEMPT ?= ON` for `PLATFORM=RASPI5`, and CMake defaults `COOP_PREEMPT` to OFF there (#777). Trampoline compiled; PPI 26 drives true HW preemption on every CPU under the patched BL31. |
| *default* (Jetson) | `JETSON_HW_TICK=ON` implies `SECONDARY_PREEMPT=ON COOP_PREEMPT=OFF` (Makefile and CMake since #1050; before that the build kept `COOP_PREEMPT=ON` with no trampoline). Trampoline compiled; PPI 26 drives true HW preemption on every CPU under the patched tegra234 BL31. |
| `make kernel SECONDARY_PREEMPT=ON` | Trampoline compiled and linked. All CPUs enable timer preemption. Live on Pi 5 (PR #742, default since #777) and Jetson; QEMU works for trampoline-path CI but isn't strictly needed there. |
| `make kernel PI5_SECONDARY_PREEMPT=ON` | Deprecated alias. Sets `SECONDARY_PREEMPT=ON`. Kept so existing Pi 5 Makefile invocations continue working. |

The option was renamed from the original `PI5_SECONDARY_PREEMPT` to a
capability-neutral spelling during the Jetson capstone Prereq #2 work
(the rename was a prerequisite for P3 — without it, `CMakeLists.txt`'s
`PLATFORM STREQUAL "RASPI5"` gate prevented the trampoline from
compiling into Jetson builds at all).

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

### Inter-Processor Interrupts (IPI) / Cross-CPU Notification

Used for:
- Signaling a core to reschedule (a new task was assigned to its queue,
  or the scheduler decided it should re-check its work).
- TLB shootdown (future, for shared page tables).

#### `smp_notify_cpu()` — platform-neutral API

Both platforms route through the common `smp_notify_cpu(logical_cpu)`
API (`kernel/include/smp.h`), called after a task is put on the target
CPU's run queue (and that CPU's `rq_lock` released). Per-platform:

| Platform | Implementation | Notes |
|---|---|---|
| ARM64, idle in WFI (`SMP_NOTIFY_SGI`: QEMU virt; Pi 5 with `SECONDARY_PREEMPT`, the default; Jetson with `JETSON_HW_TICK`, the default) | `gic_send_sgi(SGI_RESCHED, cpu)`, SGI 1 to that CPU only | Ends the target's WFI. The handler (`smp_resched_sgi_handler`) counts it (`smp_resched_sgi_count[cpu]`) and sets `smp_wake_sgi_seen[cpu]`, which makes the idle loop skip its next WFI (see "The idle loop's record of the SGI" below); the idle loop's `yield()` runs `schedule()`. A busy target takes one short IRQ and keeps running (no preemption). #1396. |
| ARM64, idle in WFE on the secondaries (Jetson `JETSON_HW_TICK=OFF`, Pi 5 `SECONDARY_PREEMPT=OFF`, `PI5_FIQ_TIMER`) | `__asm__ volatile("sev")` broadcast | Wakes every CPU in WFE. CPU 0 still WFIs on these builds, so a wake aimed at it waits for its tick. No SGI on stock-BL31 Jetson: its BL31 routes NS IRQs to EL3. |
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
none needs a busy target preempted): `scheduler_add_task_to_cpu()` (new
tasks and, through `scheduler_add_task()`, every wake: IPC, sleepers,
`pi_mutex` hand-off, `cpu_supervisor`, load balancing),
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

`scheduler_init()` also issues a `sev` broadcast after it finishes
primary init, to wake any secondary CPUs that are busy-waiting in
`scheduler_is_initialized()` during their boot sequence. That site is
semantically broadcast (every secondary is waiting) and is kept as a
direct `sev` rather than `smp_notify_cpu` to document the intent.

---

## Memory Barriers

ARM64 has weak memory ordering. Barriers ensure correct operation:

| Barrier | Instruction | Use |
|---------|-------------|-----|
| Data Memory Barrier | `dmb` | Ensure memory operations complete |
| Data Sync Barrier | `dsb` | Ensure memory + cache operations complete |
| Instruction Sync Barrier | `isb` | Flush pipeline, sync instruction stream |

```c
#define dmb(opt)    asm volatile("dmb " #opt ::: "memory")
#define dsb(opt)    asm volatile("dsb " #opt ::: "memory")
#define isb()       asm volatile("isb" ::: "memory")

/* Common patterns */
#define smp_mb()    dmb(ish)    /* Full barrier, inner shareable */
#define smp_rmb()   dmb(ishld)  /* Read barrier */
#define smp_wmb()   dmb(ishst)  /* Write barrier */
```

---

## Implementation Status

All SMP and multi-core scheduler functionality has been implemented and tested.

### Completed Components

| Component | Files | Status |
|-----------|-------|--------|
| PSCI CPU_ON | `smp.c`, `smp_boot.S` | ✅ Complete |
| Per-core stacks | `smp_boot.S` | ✅ Complete |
| Secondary core boot | `smp_boot.S`, `smp.c` | ✅ Complete |
| Spinlocks | `spinlock.h`, `spinlock.c` | ✅ Complete |
| Ticket locks | `spinlock.h`, `spinlock.c` | ✅ Complete |
| IRQ-safe spinlocks | `spinlock.h` | ✅ Complete |
| Per-core run queues | `sched.c` | ✅ Complete (per-queue locks) |
| Task CPU affinity | `task.h`, `sched.c` | ✅ Complete |
| Task migration | `sched.c` | ✅ Complete |
| Priority scheduling | `sched.c` | ✅ Complete (8 levels + deadline boost) |
| Core isolation | `sched.c`, `gic.c` | ✅ Complete (SPI rerouting) |
| Timer sleep/delay | `timer.c` | ✅ Complete (sleep_ms, sleep_us) |
| GIC per-CPU init | `gic.c` | ✅ Complete |
| Timer per-CPU init | `timer.c` | ✅ Complete |

### Test Results

The full test suite passes on both QEMU and Pi 5 hardware (393 tests, 0 failures).

**QEMU multi-core integration tests** (5 tests):
1. **Basic Multi-Core Execution** — 3 tasks run concurrently on CPUs 1, 2, 3
2. **Cross-Core Task Migration** — Task migrated from CPU 1 to CPU 3 queue
3. **Stress Test** — 6 tasks (2 per CPU) complete correctly
4. **Lock Contention** — 3 tasks across 3 CPUs increment shared counter with no races
5. **Task Lifecycle** — Rapid create/destroy cycles

**Pi 5 (as of April 16, 2026):** All 5 multi-core integration tests PASS on Pi 5 hardware. Cross-CPU task dispatch is fully working. (Until #1193 it also relied on a DC CIVAC lock-word flush in `spinlock.h` and on run queues, task table and current-task pointers in Non-Cacheable memory; both are gone, see below.) `test_work_stealing_distributes_load` passes on any boot where at least one non-owner secondary CPU is alive (its success criterion is "tasks ran off the owner CPU", not "≥ 2 distinct CPUs ran tasks"). Separately, issue #216 tracks a boot-to-boot dormancy pattern where one or more secondary CPUs fail to enter `schedule()` post-boot — when multiple secondaries are dormant the same boot, several multi-CPU tests fail together.

### Key Implementation Details

**Locking Strategy:**
- Per-CPU run queue locks (`sched.cpu[i].lock`) for local operations
- Cross-queue operations (migration) lock both queues in CPU ID order to prevent deadlock
- PMM has its own spinlock for memory allocation
- Task creation protected by task table lock
- IRQ-safe spinlock variants used throughout (save/restore DAIF)

**Task Migration:**
- Only READY tasks can be migrated (not RUNNING)
- `sched_migrate_task(task, target_cpu)` moves task between queues
- Respects CPU affinity constraints

**Task Migration (subtle race fixed April 16, 2026):** `sched_migrate_task` reads `task->assigned_cpu` once at the top and then acquires `rq_lock` for both queues. A work-stealing thief can pull the task from `old_cpu`'s queue between those two points. If the migrate code then blindly called `add_to_cpu_queue_locked(task, target_cpu)` after a silently-failed `remove_from_cpu_queue_locked`, the task ended up linked into two queues at once, both CPUs picked it, and the entry wrapper ran on shared stack state. Current code checks the remove return value and only queues on the target if the task was actually on the old queue; otherwise it leaves `task->assigned_cpu` to the enqueue of whichever mover has the task (writing it here made it name a queue that did not hold the task, #1241) and returns 1, "not moved". It also calls `smp_notify_cpu(target_cpu)` after the unlocks so the target CPU wakes from WFE even when the post-unlock broadcast SEV is racy.

**Known Limitations:**
- UART output is intentionally unsynchronized to avoid deadlock risks with panics
- Blocked-task sleep queue attempted but wake mechanism failed on Pi 5 (deferred)
- Pi 5 hardware timer IRQs deliver via PPI 26 (CNTHP, Hyp Physical Timer) at EL2/VHE under the patched BL31 (`tools/tfa-patches/0001-*`). The default Pi 5 build has been `SECONDARY_PREEMPT=ON / COOP_PREEMPT=OFF` since #777. The cooperative build is still available with `make kernel PLATFORM=RASPI5 SECONDARY_PREEMPT=OFF EXTRA_KERNEL_CMAKE_ARGS="-DCOOP_PREEMPT=ON -DPI5_COOP_PREEMPT=ON"` (both spellings are needed: the deprecated alias also defaults to OFF on Pi 5, and CMake forces `COOP_PREEMPT` OFF when the alias is OFF). Running tasks only became preemptible with #1047 (unmask at task entry; see §"Task Initial DAIF"). Closed: #134, #672 (NS-EL1 GIC pin assertion, resolved by EL2/VHE pivot in #683), #742 (`SECONDARY_PREEMPT` viable at EL2/VHE).

### Files Modified/Added

| File | Changes |
|------|---------|
| `kernel/sched/smp.c` | PSCI wrappers, `smp_init()`, secondary core bring-up, CPU detection |
| `kernel/src/smp_boot.S` | Secondary core entry point, per-core stack setup |
| `kernel/sched/sched.c` | Per-core run queues, task affinity, migration, multi-core `schedule()` |
| `kernel/src/spinlock.c` | Spinlock and ticket lock implementation |
| `kernel/include/spinlock.h` | Lock type definitions, IRQ-safe variants |
| `kernel/include/smp.h` | CPU ID, per-CPU data structures, PSCI constants |
| `kernel/src/gic.c` | Added `gic_percpu_init()` for secondary cores |
| `kernel/src/timer.c` | Added `timer_percpu_init()` for secondary cores |
| `kernel/sched/task.c` | Added locking for concurrent task creation |
| `kernel/mm/pmm.c` | Added spinlock protection for multi-core allocation |

### Pi 5 Platform Notes

**MPIDR Encoding:** The BCM2712 Cortex-A76 cores use Affinity Level 1 (Aff1) for the CPU ID, not Aff0 like QEMU virt. The MPIDR values are:
- CPU 0: `0x000` (Aff1=0)
- CPU 1: `0x100` (Aff1=1)
- CPU 2: `0x200` (Aff1=2)
- CPU 3: `0x300` (Aff1=3)

`boot.S` extracts Aff1 with `lsr x1, x1, #8` for Pi 5 vs masking Aff0 for QEMU.

**PSCI Conduit:** Pi 5 uses SMC (Secure Monitor Call) via ARM Trusted Firmware-A (TF-A) at EL3. QEMU virt uses HVC. The `psci_call()` function selects the conduit at compile time.

**Secondary CPU Boot:** TF-A drops secondary cores at EL2 via PSCI CPU_ON. `smp_boot.S` performs the EL2→EL1 transition and enables the MMU using page tables saved by the primary CPU in `secondary_mmu_ttbr/mair/tcr`.

**4-Core SMP Status:** All 4 Cortex-A76 cores boot successfully and reach C code. The shell reports "4 online / 4 total". Exclusive monitor operations (spinlocks via ldaxr/stxr) work correctly between all cores without any workaround.

**Cache coherency:** Cortex-A76 (Pi 5) and Cortex-A78AE (Jetson) keep their L1 and L2 caches coherent in hardware for Normal Write-Back Inner Shareable memory, with no software enable. Neither core has an SMPEN bit: bit 6 of CPUECTLR_EL1 is RES0 on A76 and PF_MODE[0] on A78AE. Run queues, the task table, current-task pointers, steal deques and scheduler counters live in ordinary cacheable memory, and spinlocks are plain LDAXR/STXR/STLR. The Non-Cacheable block stays mapped for device DMA only. The decision record is `docs/adr/0007-cross-cpu-coherency.md` (#1193).

An earlier version of this section described a workaround for incoherent per-core caches: DC CVAC/CIVAC on shared fields, a DC CIVAC lock-word flush in every Pi 5 spinlock, and NC-memory placement of the scheduler state. That diagnosis rested on reading CPUECTLR_EL1 bit 6 as SMPEN, which the TRMs contradict. All three are gone: scheduler, task, SMP and IPC code make no `cache.h` calls on CPU-shared state, and use locks or acquire/release for ordering. The `cache.h` helpers remain for device DMA, page tables and the caches-off `secondary_mmu_*` reads.

**Cross-CPU Task Dispatch (complete, April 16, 2026):** Tasks without explicit CPU affinity are distributed by the heuristic scheduler policy's round-robin selection, work-stealing rebalances across idle CPUs, and `sched_migrate_task` moves between queues. The earlier "pinned to CPU 0" workaround is removed.

`test_work_stealing_distributes_load` was previously flaky because the assertion required ≥ 2 distinct stealer CPUs per attempt, which isn't stable on Pi 5 — secondary CPUs don't all wake at the same latency, so a single aggressive stealer can grab all 5 short tasks before the others enter `schedule()`. The current assertion ("at least one task ran off the owner CPU") correctly captures the regression the test is meant to catch. A secondary symptom — some boots never wake one or more secondary CPUs at all, not just race-to-wake — is tracked separately in issue #216 and affects several multi-CPU tests, not just this one.

---

## Resources

- [ARM PSCI Specification (DEN0022)](https://developer.arm.com/documentation/den0022/latest/)
- [ARM Trusted Firmware PSCI Implementation](https://github.com/ARM-software/arm-trusted-firmware/tree/master/lib/psci)
- [Linux Kernel PSCI Driver](https://github.com/torvalds/linux/blob/master/drivers/firmware/psci/psci.c)
- [QEMU virt Machine Source](https://github.com/qemu/qemu/blob/master/hw/arm/virt.c)
- [OSDev Wiki — SMP](https://wiki.osdev.org/SMP)

---

*Created: December 2025*
*Updated: May 2026*
*Status: Implementation complete, all tests passing (393 tests on Pi 5, 0 failures)*
