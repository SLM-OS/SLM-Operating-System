/*
 * smp.h - Symmetric Multi-Processing for SLM-OS
 *
 * Handles secondary core boot via PSCI and per-CPU data management.
 */

#ifndef SMP_H
#define SMP_H

#include <stdint.h>
#include <stdbool.h>
#include "config.h"
#include "cacheline.h"

/* PSCI function IDs (PSCI v0.2+) */
#define PSCI_VERSION            0x84000000
#define PSCI_CPU_SUSPEND_32     0x84000001
#define PSCI_CPU_SUSPEND_64     0xC4000001
#define PSCI_CPU_OFF            0x84000002
#define PSCI_CPU_ON_32          0x84000003
#define PSCI_CPU_ON_64          0xC4000003
#define PSCI_AFFINITY_INFO_32   0x84000004
#define PSCI_AFFINITY_INFO_64   0xC4000004
#define PSCI_SYSTEM_OFF         0x84000008
#define PSCI_SYSTEM_RESET       0x84000009

/* PSCI return codes */
#define PSCI_SUCCESS            0
#define PSCI_NOT_SUPPORTED      (-1)
#define PSCI_INVALID_PARAMS     (-2)
#define PSCI_DENIED             (-3)
#define PSCI_ALREADY_ON         (-4)
#define PSCI_ON_PENDING         (-5)
#define PSCI_INTERNAL_FAILURE   (-6)
#define PSCI_NOT_PRESENT        (-7)
#define PSCI_DISABLED           (-8)
#define PSCI_INVALID_ADDRESS    (-9)

/* AFFINITY_INFO answers (PSCI, DEN0022, 5.7) */
#define PSCI_AFF_ON             0
#define PSCI_AFF_OFF            1
#define PSCI_AFF_ON_PENDING     2

/* Secondary-CPU wait bound for scheduler_init() on CPU 0 to complete:
 * retries of 100 us each (secondary_init), so 12.5 s. */
#define SCHED_INIT_MAX_RETRIES  125000

/* MPIDR masks */
#define MPIDR_AFF0_MASK         0x000000FFUL
#define MPIDR_AFF1_MASK         0x0000FF00UL
#define MPIDR_AFF2_MASK         0x00FF0000UL
#define MPIDR_AFF3_MASK         0xFF00000000UL
#define MPIDR_AFF_MASK          (MPIDR_AFF0_MASK | MPIDR_AFF1_MASK | \
                                 MPIDR_AFF2_MASK | MPIDR_AFF3_MASK)

/*
 * What a CPU is doing. smp_set_cpu_state() is the only writer once the CPUs
 * are up, and at any time one party may call it:
 *
 *   OFF         not started, or it died and its tasks are settled
 *   STARTING    told to start; it has not reported in yet
 *   ONLINE      runs, or is about to run, its queue
 *   FAULTED     stopped by a fatal fault; its tasks are not settled yet. On
 *               platforms that only halt it, and after a fault inside its
 *               dump (fault_dump_nested_halt), it stays like this
 *   RESTARTING  started again, but it waits in secondary_init() until the
 *               supervisor has settled the tasks of its last life
 *   RETIRED     off for the rest of the boot
 *
 *   OFF -> STARTING             boot_secondary(), before CPU_ON (x86-64 does
 *                               without this state)
 *   STARTING -> ONLINE          the CPU itself, in secondary_init()
 *   any -> FAULTED              the CPU itself, in its fault path
 *   FAULTED, OFF -> RESTARTING -> STARTING, or -> OFF, or -> RETIRED
 *                               the supervisor (cpu_supervisor.c), only while
 *                               PSCI says OFF or the CPU waits for it
 */
enum cpu_state {
    CPU_OFF = 0,
    CPU_STARTING,
    CPU_ONLINE,
    CPU_FAULTED,
    CPU_RESTARTING,
    CPU_RETIRED,
};

/* Per-CPU data structure */
struct per_cpu {
    uint32_t cpu_id;            /* Logical CPU ID */
    uint64_t mpidr;             /* Physical MPIDR value */
    volatile uint32_t state;    /* enum cpu_state. Read it with cpu_state() or
                                 * cpu_is_online() */
    void *stack_top;            /* Top of this CPU's boot stack */

    /* Statistics */
    uint64_t boot_time_ns;      /* Time when this CPU came online */
};

/* Global SMP state */
extern struct per_cpu cpu_data[MAX_CPUS];
extern uint64_t cpu_logical_map[MAX_CPUS];
extern uint32_t cpu_count;
extern volatile uint32_t cpus_online;   /* how many CPUs are CPU_ONLINE */

static inline enum cpu_state cpu_state(uint32_t cpu)
{
    return (enum cpu_state)cpu_data[cpu].state;
}

/*
 * Is `cpu` running? The one answer for every path that places a task
 * (#1692). cpu_count is the configured number: a CPU below it may never have
 * started, or may have been turned off by a fault.
 *
 * A CPU counts as running from the moment it reports itself, shortly before
 * its first schedule(): a task queued in between stays on its queue and is
 * the first it runs. It stops counting when it takes a fatal fault or calls
 * psci_cpu_off(). What becomes of a task placed just before that is
 * sched_settle_dead_cpu()'s business (sched.h).
 */
static inline bool cpu_is_online(uint32_t cpu)
{
    return cpu < cpu_count && cpu_state(cpu) == CPU_ONLINE;
}

/* The highest running CPU: for a task that should stay off CPU 0 if it can. */
static inline uint32_t cpu_last_online(void)
{
    uint32_t cpu = cpu_count;
    while (cpu > 1u && !cpu_is_online(cpu - 1u)) {
        cpu--;
    }
    return cpu > 0u ? cpu - 1u : 0u;
}

/* See enum cpu_state for who may call this. */
static inline void smp_set_cpu_state(uint32_t cpu, enum cpu_state state)
{
    const uint32_t old = __atomic_exchange_n(&cpu_data[cpu].state, (uint32_t)state,
                                             __ATOMIC_SEQ_CST);
    if (old != CPU_ONLINE && state == CPU_ONLINE) {
        __atomic_add_fetch(&cpus_online, 1, __ATOMIC_SEQ_CST);
    } else if (old == CPU_ONLINE && state != CPU_ONLINE) {
        __atomic_sub_fetch(&cpus_online, 1, __ATOMIC_SEQ_CST);
    }
}

/* Called by the CPU itself: it runs its queue from now on, or never again. */
static inline void smp_set_cpu_online(uint32_t cpu, bool online)
{
    smp_set_cpu_state(cpu, online ? CPU_ONLINE : CPU_FAULTED);
}

#if defined(PLATFORM_X86_64)

/*
 * Get current CPU's LAPIC ID.
 * The LAPIC ID register is memory-mapped at LAPIC_BASE + 0x020.
 * Reading it from the default address 0xFEE00000 works for all CPUs.
 */
static inline uint32_t cpu_get_lapic_id(void) {
    volatile uint32_t *lapic = (volatile uint32_t *)0xFEE00000UL;
    return (lapic[0x020 / 4] >> 24) & 0xFF;
}

/*
 * Get logical CPU ID from LAPIC ID.
 * Returns -1 if LAPIC ID not found in mapping table.
 */
int cpu_logical_id(uint64_t mpidr);

/*
 * Get current CPU's logical ID.
 */
static inline uint32_t cpu_id(void) {
    int id = cpu_logical_id(cpu_get_lapic_id());
    return (id >= 0) ? (uint32_t)id : 0;
}

static inline struct per_cpu *this_cpu(void) {
    return &cpu_data[cpu_id()];
}

#else /* ARM64 */

/*
 * Get current CPU's MPIDR value.
 */
static inline uint64_t cpu_get_mpidr(void) {
    uint64_t mpidr;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
    return mpidr;
}

/*
 * Get logical CPU ID from MPIDR value.
 * Returns -1 if MPIDR not found in mapping table.
 */
int cpu_logical_id(uint64_t mpidr);

/*
 * Get current CPU's logical ID.
 */
static inline uint32_t cpu_id(void) {
    int id = cpu_logical_id(cpu_get_mpidr());
    return (id >= 0) ? (uint32_t)id : 0;
}

/*
 * Get per-CPU data for current CPU.
 */
static inline struct per_cpu *this_cpu(void) {
    return &cpu_data[cpu_id()];
}

#endif /* PLATFORM_X86_64 */

/*
 * Initialize SMP subsystem.
 * Called by primary CPU after basic kernel init.
 * Discovers CPUs and brings up secondary cores.
 */
void smp_init(void);

/*
 * Power on a secondary CPU via PSCI.
 *
 * @target_mpidr: MPIDR of target CPU
 * @entry_point:  Address where CPU starts execution
 * @context_id:   Value passed to CPU in x0 on entry
 *
 * Returns: PSCI return code (0 = success)
 */
int psci_cpu_on(uint64_t target_mpidr, uintptr_t entry_point,
                uintptr_t context_id);

/*
 * Ask PSCI for the power state of one CPU: PSCI_AFF_ON, PSCI_AFF_OFF,
 * PSCI_AFF_ON_PENDING, or a negative PSCI return code. OFF means the CPU
 * executes nothing any more, and only a CPU_ON changes it. ARM64 only.
 */
int psci_affinity_info(uint64_t target_mpidr);

/*
 * Record / read the calling CPU's CurrentEL at boot. Used to verify
 * every CPU landed at the expected EL (#683 PR-3 — EL2h+VHE on Pi 5
 * and Jetson, EL1h on QEMU). Returns CPU_EL_NOT_RECORDED if the slot
 * was not recorded (e.g. NC alloc failed, or the CPU never reached
 * secondary_init / smp_init). Real CurrentEL values fit in 4 bits
 * (0/4/8/0xC), so the sentinel cannot collide with a valid reading.
 */
#define CPU_EL_NOT_RECORDED  0xFFFFFFFFUL
void cpu_record_current_el(uint32_t cpu);
uint64_t cpu_get_current_el(uint32_t cpu);

/*
 * Power off the calling CPU via PSCI.
 * Does not return on success.
 */
void psci_cpu_off(void);

/*
 * Reset the system via PSCI.
 * Does not return.
 */
void psci_system_reset(void);

/*
 * Power off the system via PSCI.
 * Does not return.
 */
void psci_system_off(void);

/*
 * Secondary CPU entry point (called from smp_boot.S).
 * Performs per-CPU initialization and enters idle loop.
 */
void secondary_init(uint32_t cpu_id);

/*
 * Assembly entry point for secondary CPUs.
 * Defined in smp_boot.S.
 */
extern void secondary_entry(void);

/*
 * Cross-core boot handshake flag, indexed by logical CPU id. Defined
 * in kernel/sched/smp.c. The secondary CPU's bring-up assembly STLRs
 * a 1 here once it reaches `secondary_init`; the BSP polls this slot
 * after issuing `psci_cpu_on`. Also reset and re-polled by the
 * resurrection path in kernel/sched/cpu_supervisor.c.
 */
extern volatile uint32_t cpu_boot_flag[MAX_CPUS];

/*
 * SMP_NOTIFY_SGI (#1396): defined on the ARM64 builds whose idle loop
 * (sched.c idle_task_func) waits in WFI on every CPU. SEV does not end
 * WFI (it is a WFE wake-up event only), so on these builds
 * smp_notify_cpu() sends SGI_RESCHED instead. An IRQ pending at the GIC
 * CPU interface ends WFI even while PSTATE.I masks it (Arm ARM, "Wait
 * For Interrupt"). An SGI taken while the idle loop is not yet in its
 * masked pre-WFI check would be consumed without ending any WFI, so the
 * handler records it (smp_wake_sgi_seen) and the idle loop skips the
 * WFI when it is set (smp_idle_wake_seen, sched.c idle_task_func).
 *
 *   QEMU virt   — every CPU WFIs, GICv2 without Security Extensions
 *                 (all interrupts Group 0, signalled as IRQ).
 *   Pi 5        — SECONDARY_PREEMPT (default ON), not PI5_FIQ_TIMER.
 *   Jetson      — SECONDARY_PREEMPT with JETSON_HW_TICK (default ON),
 *                 the patched BL31 that clears SCR_EL3.IRQ.
 *
 * Not defined (SEV kept): x86-64 (LAPIC IPI backend); Jetson with
 * JETSON_HW_TICK=OFF (stock BL31 routes NS IRQs to EL3, so an SGI must
 * not be sent) and Pi 5 with SECONDARY_PREEMPT=OFF, where the
 * secondaries WFE and SEV wakes them; and PI5_FIQ_TIMER (experimental,
 * timer as FIQ). On those builds CPU 0 idles in WFI and a wake aimed
 * at it still waits for its tick, as before.
 */
#if !defined(PLATFORM_X86_64)
#if !defined(PLATFORM_RASPI5) && !defined(PLATFORM_JETSON_ORIN_NANO)
#define SMP_NOTIFY_SGI 1
#elif !defined(PI5_FIQ_TIMER) && defined(SECONDARY_PREEMPT) && \
      (!defined(PLATFORM_JETSON_ORIN_NANO) || defined(JETSON_HW_TICK))
#define SMP_NOTIFY_SGI 1
#endif
#endif

/*
 * smp_notify_cpu() — nudge a remote CPU to re-check its run queue.
 *
 * The scheduler calls this after enqueuing a task on another CPU's
 * run queue (under that CPU's rq_lock, released before the call) so
 * that the target CPU, if it is idle (WFI or WFE on ARM64, HLT on
 * x86-64), wakes up and picks up the new task without waiting for its
 * next timer tick.
 *
 * Backends:
 *   ARM64, SMP_NOTIFY_SGI — sends SGI_RESCHED to the target
 *           (gic_send_sgi). The handler counts it and sets the target's
 *           smp_wake_sgi_seen flag; a pending SGI ends WFI, and the
 *           flag makes the idle loop skip its next WFI when the SGI was
 *           taken before the loop's masked check. The idle loop's
 *           yield() then runs schedule(). A busy target takes one short
 *           IRQ and keeps running (no preemption); the queued task waits
 *           for its schedule(), as with SEV.
 *   ARM64, otherwise — issues `SEV`; a target in WFE falls through and
 *           the idle loop re-checks the run queue.
 *   x86-64 — sends a RESCHED_VECTOR LAPIC IPI to the target's APIC
 *            ID; the IPI handler calls schedule() directly, except
 *            inside the switch window, where it records the kick
 *            (smp_resched_ipi_dropped) and the idle loop skips its
 *            next hlt.
 *
 * A call with @logical_cpu == cpu_id() is a cheap no-op: the idle loop
 * looks at its own run queue before it waits (#1558).
 * If @logical_cpu >= cpu_count the implementation must ignore it
 * (some callers compute from task->assigned_cpu which can be stale).
 */
void smp_notify_cpu(uint32_t logical_cpu);

/* race_inject point ids owned by S0 (#1365 range 100-199). */
#define RI_S0_IDLE_PRE_MASK  100u   /* sched.c idle_task_func, loop top */
#define RI_S0_SPAWN_AFTER_ADD 102u  /* slm_ffi.c slm_task_create, after the add */

#if !defined(PLATFORM_X86_64)
/*
 * SGI_RESCHED plumbing (#1396), ARM64 only. smp_resched_sgi_percpu_init()
 * sets the SGI's priority and enables it on the calling CPU (SGI enable
 * and priority are banked per CPU); CPU 0 runs it from smp_init(), the
 * secondaries from secondary_init(). smp_resched_sgi_handler() runs from
 * el1_irq_handler after the EOI. smp_resched_sgi_count[cpu] counts SGIs
 * taken on each CPU (tests, `cpu`-style diagnostics).
 */
void smp_resched_sgi_percpu_init(void);
void smp_resched_sgi_handler(void);
extern percpu_u64_t smp_resched_sgi_count[MAX_CPUS];

/*
 * smp_wake_sgi_seen[cpu] (#1396 round 2): set to 1 by that CPU's own
 * SGI_RESCHED handler, read by that CPU's idle loop in its masked pre-WFI
 * check and cleared by it just before its yield(). Only the owning CPU
 * reads or writes its cell (handler and idle loop, both on that CPU), so
 * no cross-CPU ordering is involved; the argument is at the idle loop.
 */
extern percpu_u32_t smp_wake_sgi_seen[MAX_CPUS];

/*
 * SGI_RESCHED sends (#1396 round 2): smp_resched_sgi_sent[s].to[t] counts
 * the SGIs CPU s sent to CPU t. Each row is written only by its sender,
 * with IRQs masked, so the counts are exact; one row is one cache line.
 * Sent minus taken (smp_resched_sgi_count) over an interval is the
 * number of SGIs that found one already pending at the target and
 * merged with it (a GIC holds one pending state per SGI and target, per
 * source CPU on GICv2), plus any still in flight at the second read.
 */
struct smp_sgi_sent_row {
    volatile uint64_t to[MAX_CPUS];
} CACHE_LINE_ALIGNED;
extern struct smp_sgi_sent_row smp_resched_sgi_sent[MAX_CPUS];
uint64_t smp_resched_sgi_sent_to(uint32_t target);   /* sum over senders */

/*
 * Wake-source trace (#1396 round 2, `bench idle-wakes`): while
 * smp_wake_trace_on is 1, every smp_notify_cpu() call site in sched.c
 * records, on the sending CPU, which task it queued for which CPU, from
 * which call site, and whether it ran inside scheduler_tick (sleeper
 * wake or policy tick). Off (the default) it costs one load per notify.
 */
#define SMP_WAKE_SITE_ADD        1u   /* enqueue_task */
#define SMP_WAKE_SITE_REPOSITION 2u   /* sched_reposition_task */
#define SMP_WAKE_SITE_MIGRATE    3u   /* sched_migrate_task */
#define SMP_WAKE_TRACE_SLOTS     6u
#define SMP_WAKE_TRACE_NAME      16u

struct smp_wake_trace_ent {
    uint32_t n;
    uint32_t tid;
    uint8_t target;
    uint8_t site;
    uint8_t in_tick;
    char name[SMP_WAKE_TRACE_NAME];
};

struct smp_wake_trace_row {
    struct smp_wake_trace_ent e[SMP_WAKE_TRACE_SLOTS];
    uint32_t other;           /* notifies that found every slot taken */
} CACHE_LINE_ALIGNED;

extern volatile uint32_t smp_wake_trace_on;
extern struct smp_wake_trace_row smp_wake_trace[MAX_CPUS];
extern percpu_u32_t smp_wake_in_tick[MAX_CPUS];
struct task;
void smp_wake_trace_note(uint32_t target, const struct task *t,
                         uint32_t site);
#endif

#if defined(SMP_NOTIFY_SGI)
#define SMP_WAKE_TRACE(target, t, site)                                    \
    do {                                                                   \
        if (smp_wake_trace_on) {                                           \
            smp_wake_trace_note((target), (t), (site));                    \
        }                                                                  \
    } while (0)
static inline void smp_wake_in_tick_set(uint32_t cpu, uint32_t v)
{
    if (cpu < MAX_CPUS) {
        smp_wake_in_tick[cpu].v = v;
    }
}
#else
#define SMP_WAKE_TRACE(target, t, site) do { } while (0)
static inline void smp_wake_in_tick_set(uint32_t cpu, uint32_t v)
{
    (void)cpu;
    (void)v;
}
#endif

#if defined(PLATFORM_X86_64)
/*
 * x86-64 (#1396 round 3). The RESCHED_VECTOR handler normally calls
 * schedule() itself, so a kick taken before hlt needs no record. The
 * exception is a kick taken inside the switch window (preempt_disabled,
 * #1236): the handler drops it, and the schedule() in progress may have
 * read the queue before the insert and be switching to idle. The handler
 * sets this cell when it drops one; the idle loop checks it between cli
 * and sti;hlt and clears it before yield(). Only the owning CPU touches
 * its cell, and the sender releases the run-queue lock before it sends,
 * so the argument at the idle loop holds here too.
 */
extern percpu_u32_t smp_resched_ipi_dropped[MAX_CPUS];
static inline bool smp_idle_wake_seen(uint32_t cpu)
{
    return __atomic_load_n(&smp_resched_ipi_dropped[cpu].v, __ATOMIC_RELAXED) != 0;
}

static inline void smp_idle_wake_clear(uint32_t cpu)
{
    __atomic_store_n(&smp_resched_ipi_dropped[cpu].v, 0, __ATOMIC_RELAXED);
}
#elif defined(SMP_NOTIFY_SGI)
static inline bool smp_idle_wake_seen(uint32_t cpu)
{
    return __atomic_load_n(&smp_wake_sgi_seen[cpu].v, __ATOMIC_RELAXED) != 0;
}

static inline void smp_idle_wake_clear(uint32_t cpu)
{
    __atomic_store_n(&smp_wake_sgi_seen[cpu].v, 0, __ATOMIC_RELAXED);
}
#else
/* ARM64 builds without the wake SGI: the idle loop's WFE needs no record,
 * because SEV latches in the event register. */
static inline bool smp_idle_wake_seen(uint32_t cpu)
{
    (void)cpu;
    return false;
}

static inline void smp_idle_wake_clear(uint32_t cpu)
{
    (void)cpu;
}
#endif

#endif /* SMP_H */
