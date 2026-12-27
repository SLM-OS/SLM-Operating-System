/*
 * smp.c - Symmetric Multi-Processing for SLM-OS
 *
 * Handles secondary core boot via PSCI and per-CPU data management.
 */

#include "smp.h"
#include "spinlock.h"
#include "platform.h"
#include "debug.h"
#include "gic.h"
#include "timer.h"
#include "sched.h"
#include "cpu_supervisor.h"
#include "task.h"
#include "preempt.h"
#include "pmu.h"
#include "dtb.h"
#include "cache.h"
#include "tegra_cpufreq.h"
#include "vmm.h"        /* secondary_mmu_* */
#include "cpu_security.h"

#include <stddef.h>

/* Per-CPU data array */
struct per_cpu cpu_data[MAX_CPUS];

/* Maps logical CPU ID -> MPIDR value. */
uint64_t cpu_logical_map[MAX_CPUS];
static uint64_t cpu_current_el_fallback[MAX_CPUS];

/* Number of CPUs in the system */
uint32_t cpu_count = 0;

/* Number of CPUs currently online */
volatile uint32_t cpus_online = 0;

/* Per-CPU boot handshake flags, one cacheline each. */
volatile uint32_t cpu_boot_flag[MAX_CPUS] __attribute__((aligned(64)));

/* Per-CPU boot stacks (16 KB each, 16-byte aligned) */
/* NOT static - needs to be visible to smp_boot.S */
_Alignas(16) uint8_t cpu_stacks[MAX_CPUS][STACK_SIZE];

/*
 * Record CurrentEL for the calling CPU into its per-CPU slot.
 * Used by both the primary boot path (CPU 0) and secondary_init
 * (CPUs 1..N) so the kernel can later verify every CPU landed at
 * the same EL — the explicit acceptance criterion for #683 PR-3.
 *
 * Reads only registers legal at every EL (CurrentEL is always
 * accessible). At EL2h with VHE, CurrentEL reads 0xC; at EL1h it
 * reads 0x4. cpu_get_current_el() returns the recorded value or
 * CPU_EL_NOT_RECORDED if not yet captured.
 *
 * Ordering: no explicit barrier here. The happens-before edge between
 * "EL recorded" and "CPU 0 reads it" is
 * established by the caller — secondary_init records the EL BEFORE
 * the online-handshake atomic store-release on cpu_boot_flag, and
 * the primary's smp_init waits on that flag before reading. Move
 * the record call after the online handshake and that ordering
 * invariant breaks.
 */
void cpu_record_current_el(uint32_t cpu)
{
    if (cpu >= MAX_CPUS) {
        return;
    }
    uint64_t cur;
    __asm__ volatile("mrs %0, CurrentEL" : "=r"(cur));
    cpu_current_el_fallback[cpu] = cur;
}

uint64_t cpu_get_current_el(uint32_t cpu)
{
    if (cpu >= MAX_CPUS) {
        return CPU_EL_NOT_RECORDED;
    }
    return cpu_current_el_fallback[cpu];
}

/*
 * Invoke PSCI function.
 * Pi 5 uses SMC (Secure Monitor Call) — TF-A handles PSCI at EL3.
 * QEMU virt uses HVC (Hypervisor Call) — QEMU's PSCI handler at EL2.
 */
static int64_t psci_call(uint64_t fn, uint64_t arg1,
                         uint64_t arg2, uint64_t arg3)
{
    register uint64_t x0 __asm__("x0") = fn;
    register uint64_t x1 __asm__("x1") = arg1;
    register uint64_t x2 __asm__("x2") = arg2;
    register uint64_t x3 __asm__("x3") = arg3;

#if defined(PLATFORM_QEMU_VIRT)
    /* QEMU: PSCI handler at EL2, use HVC */
    __asm__ volatile("hvc #0"
        : "+r"(x0)
        : "r"(x1), "r"(x2), "r"(x3)
        : "memory");
#else
    /* Pi 5 and Jetson: PSCI handler at EL3 (TF-A), use SMC */
    __asm__ volatile("smc #0"
        : "+r"(x0)
        : "r"(x1), "r"(x2), "r"(x3)
        : "memory");
#endif

    return (int64_t)x0;
}

/*
 * Get logical CPU ID from MPIDR value.
 */
int cpu_logical_id(uint64_t mpidr)
{
    uint64_t aff = mpidr & MPIDR_AFF_MASK;

#if defined(PLATFORM_JETSON_ORIN_NANO)
    /* Hardcoded MPIDR table — avoids all cache visibility issues.
     * Secondary CPUs call this during GIC init, before they have read
     * any data the primary wrote. */
    static const uint64_t jetson_map[] = {
        0x000, 0x100, 0x200, 0x300, 0x10200, 0x10300
    };
    for (int i = 0; i < 6; i++) {
        if (jetson_map[i] == aff) return i;
    }
    return -1;
#elif defined(PLATFORM_RASPI5)
    /* Hardcoded MPIDR table — avoids all cache visibility issues.
     * BCM2712 Cortex-A76: 4 cores, Aff1 encoding (0x000-0x300). */
    static const uint64_t pi5_map[] = { 0x000, 0x100, 0x200, 0x300 };
    for (int i = 0; i < 4; i++) {
        if (pi5_map[i] == aff) return i;
    }
    return -1;
#else
    for (uint32_t i = 0; i < cpu_count; i++) {
        if (cpu_logical_map[i] == aff) {
            return (int)i;
        }
    }
    return -1;  /* Unknown CPU */
#endif
}

/*
 * ARM64 backend for smp_notify_cpu() (see include/smp.h, #1396).
 *
 * Mechanism. The wake must end whatever the target's idle loop waits in
 * (sched.c idle_task_func):
 *   - SMP_NOTIFY_SGI builds idle in WFI on every CPU (QEMU virt, and the
 *     default Pi 5 and Jetson builds, which need WFI so the per-CPU
 *     timer tick preempts on secondaries). SEV is a WFE wake-up event
 *     only and does not end WFI, so the old SEV-only notify left a task
 *     queued to an idle CPU waiting for that CPU's next tick (up to
 *     10 ms; `bench ipc cross` p50 9.999 ms on Pi 5, #1396). These
 *     builds send SGI_RESCHED: an interrupt pending at the CPU interface
 *     ends WFI whether or not PSTATE.I masks it. An SGI that arrives
 *     while the target's idle loop runs with IRQs unmasked outside WFI
 *     (after its schedule() found the queue empty, before the masked
 *     pre-WFI check) is taken there and ends nothing; the handler
 *     therefore sets smp_wake_sgi_seen[cpu], and the idle loop skips its
 *     WFI when the flag is set (ordering argument in idle_task_func).
 *   - The other ARM64 builds idle in WFE on the secondaries (CPU 0 WFIs
 *     and is tick-bound, unchanged) and keep SEV; on stock-BL31 Jetson
 *     an SGI would be routed to EL3, so it must not be sent there.
 *
 * Why an SGI rather than idling in WFE with the timer still able to wake
 * it: WFE with PSTATE.I clear would also wake on the tick (an unmasked
 * pending IRQ is a WFE wake-up event), but every spin_unlock on any CPU
 * issues SEV, which sets the event register of every CPU, so an idle
 * WFE loop wakes on all lock traffic in the system and on its own
 * unlocks (the local event register is set by its own SEV). Measured on
 * Jetson in coherency run 3: 53,000 to 205,000 idle passes per second
 * per CPU at rest against 100 with WFI (#1226, closed). A directed SGI
 * wakes exactly the CPU that gained work and leaves the others asleep.
 *
 * Callers (all release the target's rq_lock just before the call; each
 * needs the target, if idle, to run schedule() promptly, and nothing
 * more: none needs the target preempted when it is busy):
 *   - enqueue_task() (sched.c): new tasks (scheduler_add_task*), and
 *     through scheduler_wake_task* every wake path that re-queues a
 *     blocked task: IPC wake (ipc.c), task_wake_sleepers (task_sleep.c),
 *     pi_mutex hand-off (pi_mutex.c); and load balancing
 *     (sched_rebalance_tick).
 *   - sched_reposition_task() (sched.c): a queued task moved forward;
 *     an idle target re-picks.
 *   - sched_migrate_task() (sched.c): a task moved onto target_cpu.
 * Ordering: the caller inserts the task and releases the target's
 * rq_lock (store-release) before calling here; gic_send_sgi's DSB ISHST
 * makes those stores complete (observable by every CPU in the Inner
 * Shareable domain) before the SGI is generated. So when the target
 * takes the SGI, any later rq_lock acquire on it observes the release
 * and the insert. That DSB is load-bearing for the idle loop's flag
 * check (idle_task_func), which trusts "SGI taken" to mean "the task is
 * visible to my next schedule()".
 *
 * Platform-shared: the x86-64 backend is in kernel/arch/x86_64/platform_x86.c.
 * This file only compiles when the target is not X86_64.
 */
void smp_notify_cpu(uint32_t logical_cpu)
{
    if (logical_cpu == cpu_id()) {
        return;
    }
    if (logical_cpu >= cpu_count) {
        return;
    }
#if defined(SMP_NOTIFY_SGI)
    /* IRQs masked so the sender id is stable and the count (owner row,
     * plain increment) cannot be torn by this CPU's own IRQ path, which
     * also notifies (tick -> task_wake_sleepers). */
    irq_flags_t f = irq_save();
    uint32_t self = cpu_id();
    if (self < MAX_CPUS) {
        smp_resched_sgi_sent[self].to[logical_cpu]++;
    }
    gic_send_sgi(SGI_RESCHED, logical_cpu);
    irq_restore(f);
#else
    __asm__ volatile("sev" ::: "memory");
#endif
}

/* SGIs taken per CPU (smp.h). Incremented only by the owning CPU, in its
 * IRQ handler, so a plain increment is enough. */
percpu_u64_t smp_resched_sgi_count[MAX_CPUS];

/* Wake recorded for the idle loop (smp.h, #1396 round 2). */
percpu_u32_t smp_wake_sgi_seen[MAX_CPUS];

/* Sent counts and the wake-source trace (smp.h). */
struct smp_sgi_sent_row smp_resched_sgi_sent[MAX_CPUS];
volatile uint32_t smp_wake_trace_on;
struct smp_wake_trace_row smp_wake_trace[MAX_CPUS];
percpu_u32_t smp_wake_in_tick[MAX_CPUS];

uint64_t smp_resched_sgi_sent_to(uint32_t target)
{
    uint64_t sum = 0;
    if (target >= MAX_CPUS) {
        return 0;
    }
    for (uint32_t s = 0; s < MAX_CPUS; s++) {
        sum += smp_resched_sgi_sent[s].to[target];
    }
    return sum;
}

/*
 * Record one cross-CPU notify in the sender's row (diagnostic only).
 * Called with or without IRQs masked; masks them itself so this CPU's
 * tick cannot interleave with a task-context update of the same row.
 * Only the sender writes its row; the reader (bench idle-wakes) reads
 * after turning the trace off.
 */
void smp_wake_trace_note(uint32_t target, const struct task *t,
                         uint32_t site)
{
    if (t == NULL || target >= MAX_CPUS) {
        return;
    }
    irq_flags_t f = irq_save();
    uint32_t self = cpu_id();
    if (self < MAX_CPUS && self != target) {
        struct smp_wake_trace_row *r = &smp_wake_trace[self];
        uint8_t tick = smp_wake_in_tick[self].v ? 1u : 0u;
        uint32_t i;
        for (i = 0; i < SMP_WAKE_TRACE_SLOTS; i++) {
            struct smp_wake_trace_ent *e = &r->e[i];
            if (e->n == 0) {
                e->tid = t->id;
                e->target = (uint8_t)target;
                e->site = (uint8_t)site;
                e->in_tick = tick;
                uint32_t k = 0;
                for (; k + 1 < SMP_WAKE_TRACE_NAME && t->name[k]; k++) {
                    e->name[k] = t->name[k];
                }
                e->name[k] = '\0';
                e->n = 1;
                break;
            }
            if (e->tid == t->id && e->target == target && e->site == site &&
                e->in_tick == tick) {
                e->n++;
                break;
            }
        }
        if (i == SMP_WAKE_TRACE_SLOTS) {
            r->other++;
        }
    }
    irq_restore(f);
}

/*
 * Runs on the target CPU (IRQ context, after the EOI). The count is for
 * diagnostics; the flag is what makes the wake reliable: an SGI taken
 * while the idle loop is between its schedule() and its masked pre-WFI
 * check ends no WFI, and without the flag that loop would then WFI with
 * a task queued until its next tick (the 10.003 ms round trip seen once
 * on pi-5-1). The idle loop reads and clears the flag on this same CPU.
 */
void smp_resched_sgi_handler(void)
{
    uint32_t cpu = cpu_id();
    if (cpu < MAX_CPUS) {
        smp_resched_sgi_count[cpu].v++;
        __atomic_store_n(&smp_wake_sgi_seen[cpu].v, 1, __ATOMIC_RELAXED);
    }
}

/*
 * Enable SGI_RESCHED on the calling CPU (smp.h). Priority 0xA0: below
 * the timer PPI's default 0x80, above the GIC_PRIORITY_LOW (0xF0)
 * mask. Enabled on every ARM64 build so a stray SGI_RESCHED is handled
 * (counted) rather than masked as "unhandled"; only SMP_NOTIFY_SGI
 * builds send it.
 */
void smp_resched_sgi_percpu_init(void)
{
    gic_set_priority(SGI_RESCHED, 0xA0);
    gic_enable_irq(SGI_RESCHED);
}

/*
 * Power on a secondary CPU via PSCI.
 */
int psci_cpu_on(uint64_t target_mpidr, uintptr_t entry_point,
                uintptr_t context_id)
{
    return (int)psci_call(PSCI_CPU_ON_64, target_mpidr,
                          entry_point, context_id);
}

int psci_affinity_info(uint64_t target_mpidr)
{
    /* Second argument: lowest affinity level 0, the CPU itself. */
    return (int)psci_call(PSCI_AFFINITY_INFO_64, target_mpidr, 0, 0);
}

/*
 * Power off the calling CPU via PSCI.
 */
void psci_cpu_off(void)
{
    /* No task may be placed here from now on (#1692). */
    smp_set_cpu_online(cpu_id(), false);
    psci_call(PSCI_CPU_OFF, 0, 0, 0);

    /* Should not return, but loop if it does */
    while (1) {
        __asm__ volatile("wfi");
    }
}

/*
 * Reset the system via PSCI.
 */
void psci_system_reset(void)
{
    psci_call(PSCI_SYSTEM_RESET, 0, 0, 0);

    /* Should not return */
    while (1) {
        __asm__ volatile("wfi");
    }
}

/*
 * Power off the system via PSCI.
 */
void psci_system_off(void)
{
    psci_call(PSCI_SYSTEM_OFF, 0, 0, 0);

    /* Should not return */
    while (1) {
        __asm__ volatile("wfi");
    }
}

/*
 * Get stack top for a given CPU.
 */
static void *cpu_stack_top(uint32_t cpu)
{
    return &cpu_stacks[cpu][STACK_SIZE];
}

/*
 * Initialize CPU logical map.
 * Uses DTB if available, otherwise falls back to platform defaults.
 * Assumes contiguous MPIDR values (valid for QEMU virt and most ARM64 systems).
 */
static void init_cpu_map(void)
{
    for (int i = 0; i < MAX_CPUS; i++) {
        cpu_current_el_fallback[i] = CPU_EL_NOT_RECORDED;
    }

    /* CPU 0 is always the boot CPU - get its real MPIDR */
    cpu_logical_map[0] = cpu_get_mpidr() & MPIDR_AFF_MASK;
    cpu_count = 1;

    /*
     * Determine number of CPUs:
     * 1. Use DTB cpu_count if available and valid
     * 2. Otherwise fall back to platform's CPU_MAX
     */
    uint32_t expected_cpus = CPU_MAX;  /* Platform default */

    const fdt_info_t *fdt = dtb_get_info();
    if (fdt && fdt->valid && fdt->cpu_count > 0) {
        expected_cpus = fdt->cpu_count;
        DEBUG_PRINT("CPU count from DTB: %u", expected_cpus);
    } else {
        DEBUG_PRINT("CPU count from platform.h: %u", expected_cpus);
    }

    /* Clamp to MAX_CPUS (kernel limit) */
    if (expected_cpus > MAX_CPUS) {
        WARN("DTB reports %u CPUs, limiting to MAX_CPUS=%u", expected_cpus, MAX_CPUS);
        expected_cpus = MAX_CPUS;
    }

    /* Populate logical map with MPIDR affinity values.
     * MPIDR encoding is platform-specific:
     *   QEMU virt:      Aff0 = core (0, 1, 2, 3)
     *   Pi 5 BCM2712:   Aff1 = core (0x000, 0x100, 0x200, 0x300)
     *   Jetson Orin:    Aff2.Aff1 = cluster.core
     *     Cluster 0: cores 0-3 → 0x000, 0x100, 0x200, 0x300
     *     Cluster 1: cores 2-3 → 0x10200, 0x10300
     *     (from Linux dmesg: GICv3 redistributor IDs)
     */
#if defined(PLATFORM_JETSON_ORIN_NANO)
    /* Jetson Orin Nano: dual-cluster A78AE layout.
     * Hardcoded from Linux GICv3 redistributor discovery. */
    static const uint64_t jetson_mpidr[] = {
        0x000, 0x100, 0x200, 0x300, 0x10200, 0x10300
    };
    for (uint32_t i = 1; i < expected_cpus && i < 6; i++) {
        cpu_logical_map[i] = jetson_mpidr[i];
        cpu_count++;
    }
#elif defined(PLATFORM_RASPI5)
    for (uint32_t i = 1; i < expected_cpus; i++) {
        cpu_logical_map[i] = (uint64_t)i << 8;   /* Aff1 encoding */
        cpu_count++;
    }
#else
    for (uint32_t i = 1; i < expected_cpus; i++) {
        cpu_logical_map[i] = i;                    /* Aff0 encoding */
        cpu_count++;
    }
#endif

    INFO("CPU map: %u CPUs configured", cpu_count);
}

/*
 * Initialize per-CPU data for a given CPU.
 */
static void init_cpu_data(uint32_t cpu)
{
    struct per_cpu *p = &cpu_data[cpu];

    p->cpu_id = cpu;
    p->mpidr = cpu_logical_map[cpu];
    p->state = CPU_OFF;
    p->stack_top = cpu_stack_top(cpu);
    p->boot_time_ns = 0;
}

/*
 * Translate PSCI error code to string for debugging.
 */
static const char *psci_error_str(int err)
{
    switch (err) {
    case PSCI_SUCCESS:          return "SUCCESS";
    case PSCI_NOT_SUPPORTED:    return "NOT_SUPPORTED";
    case PSCI_INVALID_PARAMS:   return "INVALID_PARAMS";
    case PSCI_DENIED:           return "DENIED";
    case PSCI_ALREADY_ON:       return "ALREADY_ON";
    case PSCI_ON_PENDING:       return "ON_PENDING";
    case PSCI_INTERNAL_FAILURE: return "INTERNAL_FAILURE";
    case PSCI_NOT_PRESENT:      return "NOT_PRESENT";
    case PSCI_DISABLED:         return "DISABLED";
    case PSCI_INVALID_ADDRESS:  return "INVALID_ADDRESS";
    default:                    return "UNKNOWN";
    }
}

/*
 * Secondary CPU initialization (called from smp_boot.S).
 * This runs on each secondary CPU after it wakes up.
 */
void secondary_init(uint32_t logical_cpu_id)
{
    DEBUG_PRINT("CPU %u: secondary_init starting", logical_cpu_id);

    /* Capture CurrentEL into its per-CPU slot before any further setup so
     * CPU 0's `cpu` shell command can confirm this CPU landed at the
     * expected EL (EL2h with VHE on Pi 5/Jetson, EL1h on QEMU). */
    cpu_record_current_el(logical_cpu_id);

#if !defined(PLATFORM_X86_64)
    /* PAN on, SPAN and DSSBS off, CSV3 read (#1673, cpu_security.h). Before
     * this CPU reports itself online, so it never runs a task without. */
    cpu_security_init_this_cpu(logical_cpu_id);
#endif

    /* #137: confirm the trampoline's MPIDR fold produces this CPU's
     * logical id. Panics early on platforms where the formula
     * collides (e.g. dual-cluster Jetson under SECONDARY_PREEMPT).
     * No-op when SECONDARY_PREEMPT is undefined. */
    preempt_check_cpu_mpidr(logical_cpu_id);

    /* Initialize per-CPU GIC interface */
    DEBUG_PRINT("CPU %u: GIC percpu init...", logical_cpu_id);
    gic_percpu_init();
    smp_resched_sgi_percpu_init();   /* #1396 cross-CPU wake */
    DEBUG_PRINT("CPU %u: GIC percpu done", logical_cpu_id);

    /* Initialize per-CPU timer */
    DEBUG_PRINT("CPU %u: timer percpu init...", logical_cpu_id);
    timer_percpu_init();
    DEBUG_PRINT("CPU %u: timer percpu done", logical_cpu_id);

#if !defined(PLATFORM_X86_64)
    /* Initialize PMU on this CPU (#874). PMU sysregs are per-CPU, so
     * every CPU must run pmu_enable_self() — primary CPU does it from
     * kernel_main, secondaries from here. The return value is intentionally
     * discarded: a per-CPU PMU enable failure stamps the readiness flag
     * to false, and `pmu probe` (#875) is the surface that reports it.
     * The readiness flag, not a print, reports the result: CPU 0 is
     * printing the boot log at this point. */
    (void)pmu_enable_self();
#endif

    /* A restarted CPU waits here until the supervisor has settled the tasks
     * of its last life (enum cpu_state). The supervisor does that with
     * interrupts masked, so it cannot be killed half way. */
    while (__atomic_load_n(&cpu_data[logical_cpu_id].state, __ATOMIC_ACQUIRE) ==
           CPU_RESTARTING) {
        __asm__ volatile("yield" ::: "memory");
    }
    cpu_supervisor_cpu_reports(logical_cpu_id);

    /* Signal the primary CPU that we're online. The store-release
     * (STLR) orders the CPU's state and everything before it ahead of
     * the flag that boot_secondary polls with a load-acquire. From here on
     * tasks may be queued to this CPU; scheduler_start() below finds them. */
#if !defined(PLATFORM_X86_64)
    /* A CPU without PAN or with CSV3 = 0 stays out once a user process has
     * been allowed (#1673): this one reported too late to be counted when
     * that was decided (#1692). It never goes online, gets no task and
     * waits here with interrupts masked. */
    if (!cpu_security_go_online(logical_cpu_id)) {
        ERROR("CPU %u: unfit for user processes (no PAN or CSV3=0) and one was "
              "already allowed; it stays offline", logical_cpu_id);
        __asm__ volatile("msr daifset, #0xf" ::: "memory");
        for (;;) {
            __asm__ volatile("wfi");
        }
    }
#else
    smp_set_cpu_online(logical_cpu_id, true);
#endif
    __atomic_store_n(&cpu_boot_flag[logical_cpu_id], 1, __ATOMIC_RELEASE);
    __asm__ volatile("dsb sy" ::: "memory");

    /* No INFO print: the boot handshake above already confirms the
     * CPU is online, and CPU 0 is printing the boot log. */

    /*
     * Wait for CPU 0 to initialize the scheduler.
     * This is necessary because smp_init() runs before scheduler_init().
     */
    /* Poll scheduler_is_initialized with a timer-driven delay between
     * retries (#94). timer_busy_wait_us uses CNTPCT_EL0, which is
     * readable at any EL after timer_init() has run. */
    {
        int retry;
        for (retry = 0; retry < SCHED_INIT_MAX_RETRIES; retry++) {
            if (scheduler_is_initialized()) {
                break;
            }
            timer_busy_wait_us(100);
        }
        if (!scheduler_is_initialized()) {
            panic("CPU %u: scheduler init timeout", logical_cpu_id);
        }
    }

    /* Initialize scheduler for this CPU (creates idle task) */
    scheduler_init_secondary(logical_cpu_id);

    /* Start scheduler — this starts the timer, enables interrupts,
     * and switches to the idle task. Does not return. */
    scheduler_start(logical_cpu_id);

    /* Should never reach here */
    panic("CPU %u: scheduler_start returned!", logical_cpu_id);
}

/*
 * Bring up a single secondary CPU.
 */
static int boot_secondary(uint32_t cpu)
{
    uint64_t mpidr = cpu_logical_map[cpu];
    uintptr_t entry = (uintptr_t)secondary_entry;
    int ret;

    /* Clear boot flag before starting the CPU. The secondary writes it
     * from secondary_init with its MMU and caches on, so no cache
     * maintenance is needed (#1193); the DSB completes this store and
     * the cpu_data writes before CPU_ON. */
    cpu_boot_flag[cpu] = 0;
    smp_set_cpu_state(cpu, CPU_STARTING);
    __asm__ volatile("dsb sy" ::: "memory");

    DEBUG_PRINT("CPU %u: booting (MPIDR=0x%lx, entry=0x%lx)",
                cpu, mpidr, entry);

    /*
     * Call PSCI CPU_ON.
     * - target_mpidr: the CPU to wake
     * - entry_point: address of secondary_entry in smp_boot.S
     * - context_id: pass the logical CPU ID for easy lookup
     */
    ret = psci_cpu_on(mpidr, entry, cpu);

    if (ret != PSCI_SUCCESS) {
        smp_set_cpu_state(cpu, CPU_OFF);
        WARN("CPU %u: PSCI CPU_ON failed: %s (%d)",
             cpu, psci_error_str(ret), ret);
        return ret;
    }

    /* Wait up to 500 ms for the secondary's boot flag. */
    for (volatile int timeout = 0; timeout < 5000; timeout++) {
        if (__atomic_load_n(&cpu_boot_flag[cpu], __ATOMIC_ACQUIRE)) {
            return PSCI_SUCCESS;
        }
        /* Brief delay between checks (~100us). #94. */
        timer_busy_wait_us(100);
    }

    /* The secondary did not reach secondary_init() in time. It is not
     * counted as running, so no task is queued to it (#1692); if it does get
     * there later, it marks itself online. */
    WARN("CPU %u: started but did not report within 500 ms; it gets no tasks "
         "until it does", cpu);
    return PSCI_ON_PENDING;
}

/*
 * Run spinlock validation tests.
 * Tests basic spinlock and ticket lock functionality on a single core.
 * Returns 0 on success, non-zero on failure.
 */
static int spinlock_run_tests(void)
{
    int errors = 0;
    spinlock_t test_lock = SPINLOCK_INIT;
    ticket_lock_t test_ticket = TICKET_LOCK_INIT;

    uart_puts("\nSpinlock Validation Tests:\n");

    /* Test 1: Spinlock starts unlocked */
    if (!spin_is_locked(&test_lock)) {
        uart_printf("  [PASS] Spinlock initialized unlocked\n");
    } else {
        uart_printf("  [FAIL] Spinlock should start unlocked\n");
        errors++;
    }

    /* Test 2: spin_lock acquires the lock */
    spin_lock(&test_lock);
    if (spin_is_locked(&test_lock)) {
        uart_printf("  [PASS] spin_lock acquires lock\n");
    } else {
        uart_printf("  [FAIL] spin_lock did not acquire lock\n");
        errors++;
    }

    /* Test 3: spin_trylock fails when lock is held */
    if (spin_trylock(&test_lock) == 0) {
        uart_printf("  [PASS] spin_trylock returns 0 when lock held\n");
    } else {
        uart_printf("  [FAIL] spin_trylock should return 0 when lock held\n");
        errors++;
    }

    /* Test 4: spin_unlock releases the lock */
    spin_unlock(&test_lock);
    if (!spin_is_locked(&test_lock)) {
        uart_printf("  [PASS] spin_unlock releases lock\n");
    } else {
        uart_printf("  [FAIL] spin_unlock did not release lock\n");
        errors++;
    }

    /* Test 5: spin_trylock succeeds when lock is free */
    if (spin_trylock(&test_lock) == 1) {
        uart_printf("  [PASS] spin_trylock returns 1 when lock free\n");
        spin_unlock(&test_lock);  /* Clean up */
    } else {
        uart_printf("  [FAIL] spin_trylock should return 1 when lock free\n");
        errors++;
    }

    /* Test 6: Ticket lock basic acquire/release */
    ticket_lock(&test_ticket);
    ticket_unlock(&test_ticket);
    uart_printf("  [PASS] Ticket lock acquire/release works\n");

    /* Test 7: IRQ save/restore */
    {
        irq_flags_t flags = irq_save();
        irq_restore(flags);
        uart_printf("  [PASS] IRQ save/restore works\n");
    }

    /* Test 8: spin_lock_irqsave/spin_unlock_irqrestore */
    {
        irq_flags_t flags = spin_lock_irqsave(&test_lock);
        if (spin_is_locked(&test_lock)) {
            spin_unlock_irqrestore(&test_lock, flags);
            if (!spin_is_locked(&test_lock)) {
                uart_printf("  [PASS] IRQ-safe spinlock works\n");
            } else {
                uart_printf("  [FAIL] IRQ-safe unlock failed\n");
                errors++;
            }
        } else {
            uart_printf("  [FAIL] IRQ-safe lock failed\n");
            errors++;
        }
    }

    /* Test 9: Memory barrier compilation (just verify they compile and run) */
    smp_mb();
    smp_rmb();
    smp_wmb();
    barrier();
    uart_printf("  [PASS] Memory barriers execute without fault\n");

    if (errors == 0) {
        INFO("Spinlock tests passed");
    } else {
        ERROR("Spinlock tests failed: %d errors", errors);
    }

    return errors;
}

/*
 * Run SMP validation tests.
 * Returns 0 on success, non-zero on failure.
 */
static int smp_run_tests(void)
{
    int errors = 0;

    uart_puts("\nSMP Validation Tests:\n");

    /* Test 1: Expected number of CPUs online */
    if (cpus_online == cpu_count) {
        uart_printf("  [PASS] All %u CPUs online\n", cpus_online);
    } else {
        uart_printf("  [FAIL] Expected %u CPUs online, got %u\n",
                    cpu_count, cpus_online);
        errors++;
    }

    /* Test 2: Each CPU's online flag set */
    for (uint32_t i = 0; i < cpu_count; i++) {
        if (cpu_is_online(i)) {
            uart_printf("  [PASS] CPU %u online flag set\n", i);
        } else {
            uart_printf("  [FAIL] CPU %u not online\n", i);
            errors++;
        }
    }

    /* Test 3: CPU logical map populated correctly */
    {
        bool map_valid = true;
        for (uint32_t i = 0; i < cpu_count; i++) {
            if (cpu_logical_id(cpu_logical_map[i]) != (int)i) {
                map_valid = false;
                uart_printf("  [FAIL] CPU %u logical map lookup failed\n", i);
                errors++;
            }
        }
        if (map_valid) {
            uart_printf("  [PASS] CPU logical map valid\n");
        }
    }

    /* Test 4: Boot CPU (CPU 0) MPIDR matches what we read */
    {
        uint64_t boot_mpidr = cpu_get_mpidr() & MPIDR_AFF_MASK;
        if (cpu_logical_map[0] == boot_mpidr) {
            uart_printf("  [PASS] Boot CPU MPIDR correct (0x%lx)\n", boot_mpidr);
        } else {
            uart_printf("  [FAIL] Boot CPU MPIDR mismatch: map=0x%lx, actual=0x%lx\n",
                        cpu_logical_map[0], boot_mpidr);
            errors++;
        }
    }

    if (errors == 0) {
        INFO("SMP tests passed");
    } else {
        ERROR("SMP tests failed: %d errors", errors);
    }

    return errors;
}

/*
 * Initialize SMP subsystem.
 * Called by primary CPU after basic kernel init.
 */
void smp_init(void)
{
    INFO("SMP: initializing");
    /* #1193 build switch: print only when switched off, so the default
     * build is unchanged and a board log shows which variant booted. */
#if defined(SETWAY_INVAL_OFF)
    INFO("SMP: SETWAY_INVAL=OFF, no set/way loop on secondaries (#1193)");
#endif

    DEBUG_PRINT("  About to run spinlock tests...");

    /* Run spinlock tests before booting secondary cores */
    spinlock_run_tests();

    /* Set up CPU logical map */
    init_cpu_map();

    /* Initialize per-CPU data for all CPUs */
    for (uint32_t i = 0; i < cpu_count; i++) {
        init_cpu_data(i);
    }

    /* Mark CPU 0 (boot CPU) as online */
    cpu_data[0].state = CPU_ONLINE;
    cpus_online = 1;

    /* CPU 0's half of the #1396 wake SGI; gic_init() ran before us. */
    smp_resched_sgi_percpu_init();

    /* Record CPU 0's CurrentEL into its per-CPU slot. Must come after
     * init_cpu_map() (which resets every slot) but before secondaries
     * boot. Each secondary records its own slot
     * from secondary_init. */
    cpu_record_current_el(0);

    /*
     * smp_boot.S loads secondary_mmu_{ttbr,mair,tcr} with the MMU and
     * caches off, so those loads bypass every cache and read DRAM.
     * vmm_init wrote the words with caches on, so clean them to the PoC
     * before CPU_ON (C0 facts section (b) step 1, #1193 audit D1). The
     * secondary's own DC IVAC only worked because Cortex-A76 / A78AE
     * execute DC IVAC as DC CIVAC, which writes back this CPU's dirty
     * line; architecturally an invalidate may discard it, and the
     * secondary would then read TTBR 0 and skip MMU enable.
     */
    cache_clean(&secondary_mmu_ttbr);
    cache_clean(&secondary_mmu_mair);
    cache_clean(&secondary_mmu_tcr);

    /* Boot secondary CPUs via PSCI CPU_ON */
    for (uint32_t cpu = 1; cpu < cpu_count; cpu++) {
        (void)boot_secondary(cpu);      /* prints why, if it fails */
    }

    INFO("SMP: %u/%u secondary CPUs online", cpus_online - 1, cpu_count - 1);
    INFO("SMP: total %u CPUs active", cpus_online);

#if defined(PLATFORM_JETSON_ORIN_NANO)
    /* After UEFI-direct boot the PSCI-booted cores request NDIV 157,
     * above the table, and are lowered to CPU 0's (#26). (On the removed
     * kexec entry, #1252, the cores Linux offlined sat at the 115.2 MHz
     * floor and were raised, #1053.) */
    tegra234_cpufreq_sync_to_boot_cpu();
#endif

    /* Run SMP validation tests */
    smp_run_tests();
}
