/*
 * cpu_supervisor.c — Tier 2 of #216 (secondary-CPU dormancy recovery).
 *
 * Tier 1 (PR #290) made handle_page_fault on Pi 5 power-gate the
 * faulting CPU via psci_cpu_off() instead of wedging it in a
 * `while(1) wfi` loop. That kept the rest of the suite running, but
 * left the dead CPU off the bus permanently — a CPU 1 fault during
 * test_isolated_core_latency cost the system 25 % of its compute
 * for the rest of the boot.
 *
 * Tier 2 (this file) closes that loop. A supervisor task on CPU 0 looks
 * at every secondary once a second:
 *
 *   1. A CPU whose tick, schedule() or idle-loop count moved is alive.
 *      The idle count alone is no sign of life: a busy CPU never idles
 *      (#1686).
 *   2. A CPU with no such activity for SUPERVISOR_FROZEN_THRESHOLD
 *      samples may still be alive (a task that runs with IRQs masked), so
 *      PSCI AFFINITY_INFO decides. Unless it says OFF, the CPU and its run
 *      queue are left alone and one warning is printed.
 *      A CPU that reported its fault itself (CPU_FAULTED) is asked about at
 *      the first sample.
 *   3. A CPU that is OFF is started again with PSCI CPU_ON, unless it has to
 *      stay off (below). It waits in secondary_init() while cpu_died()
 *      settles what its last life left behind: the task it was running is
 *      ended, tasks queued on it move to other CPUs or, if they are pinned to
 *      it, wait for it (sched_settle_dead_cpu, #1733). Each is named on the
 *      console.
 *   4. The supervisor waits up to RESURRECT_TIMEOUT_US for
 *      cpu_boot_flag[cpu]. The restart counts as a success, and parallel
 *      loops (cpu_par.h) use the CPU again, once the CPU itself reports.
 *
 * A CPU is retired, off for the rest of the boot (CPU_RETIRED), if
 *   - it died CPU_FAULT_LIMIT times within CPU_FAULT_WINDOW_S: the next
 *     restart would only cost the next tasks; or
 *   - it died holding its own run-queue lock or another lock that its restart
 *     needs. The lock is not broken, since what it protects may be half
 *     changed. Nothing waits for it either: the queue is closed (sched.h).
 *
 * `cpu resurrect <N>` runs steps 2 to 4 by hand, for one CPU and at once.
 *
 * Not covered: a CPU that dies with another lock held, such as the page
 * allocator's or another CPU's queue lock. Whoever needs that lock next waits
 * for ever, as before.
 *
 * The task starts in Pi 5 production images only, because only there does
 * a fault turn the CPU off; no build option controls it. QEMU ARM64 test
 * kernels build the code too, and call it from test_cpu_supervisor.c.
 */

#include "config.h"

#if defined(PLATFORM_RASPI5) || \
    (defined(PLATFORM_QEMU_VIRT) && defined(ENABLE_BOOT_TESTS))

#include "smp.h"
#include "sched.h"
#include "task.h"
#include "timer.h"
#include "spinlock.h"
#include "debug.h"
#include "cpu_boost.h"
#include "cpu_par.h"
#include "cpu_supervisor.h"
#include <stdint.h>
#include <stdbool.h>

/* Sample interval, and how many samples in a row a CPU must show no
 * activity before PSCI is asked. */
#define SUPERVISOR_TICK_MS          1000u
#define SUPERVISOR_FROZEN_THRESHOLD 6u
#define RESURRECT_TIMEOUT_US        5000000u   /* 5 s */
#define RESURRECT_POLL_US           100u

/* Per-CPU dormancy state. last_activity, frozen_samples and
 * dormancy_warnings are written by the supervisor task only,
 * resurrect_attempts[cpu] under restart_lock, and resurrect_successes[cpu] by
 * that CPU. */
static volatile uint32_t last_activity[MAX_CPUS];
static volatile uint32_t frozen_samples[MAX_CPUS];
static volatile uint64_t resurrect_attempts[MAX_CPUS];
static volatile uint64_t resurrect_successes[MAX_CPUS];
static volatile uint64_t dormancy_warnings;
static volatile bool supervisor_running;

/* One restart at a time. Held with interrupts masked from the second question
 * to PSCI until the dead CPU's tasks are settled, so a kill of the caller
 * cannot leave a restarted CPU waiting. Outside every scheduler lock. */
static DEFINE_SPINLOCK(restart_lock);

/* When each CPU died before, newest first (timer counts). Under restart_lock.
 * The death at hand is not in it, so one less than the limit is enough. */
static struct {
    uint64_t at[CPU_FAULT_LIMIT - 1u];
    uint32_t known;
} past_faults[MAX_CPUS];

#if defined(CPU_SUPERVISOR_TEST_HOOKS)
static int (*affinity_info)(uint64_t mpidr) = psci_affinity_info;
static int (*cpu_on)(uint64_t mpidr, uintptr_t entry, uintptr_t context) = psci_cpu_on;
static struct sched_dead_list last_dead;
#else
#define affinity_info psci_affinity_info
#define cpu_on        psci_cpu_on
#endif

bool cpu_supervisor_is_running(void)
{
    return supervisor_running;
}

/* Moves whenever the CPU takes a tick, schedules or idles. */
static uint32_t cpu_activity(uint32_t cpu)
{
    const struct sched_diag_cpu *d = &sched_diag[cpu];
    return d->tick + d->schedule + d->idle_loops;
}

/*
 * Wait up to `timeout_us` microseconds for `cpu_boot_flag[cpu]` to
 * become non-zero. Returns the elapsed microseconds when the flag
 * was observed, or `timeout_us` if the wait expired.
 *
 * The secondary publishes the flag with a store-release; a load-acquire
 * is enough on coherent hardware (#1193). Mirrors the wait loop in
 * smp.c's boot path.
 */
static uint32_t wait_for_boot_flag(uint32_t cpu, uint32_t timeout_us)
{
    uint32_t waited_us = 0;
    while (waited_us < timeout_us) {
        if (__atomic_load_n(&cpu_boot_flag[cpu], __ATOMIC_ACQUIRE)) {
            return waited_us;
        }
        timer_busy_wait_us(RESURRECT_POLL_US);
        waited_us += RESURRECT_POLL_US;
    }
    return timeout_us;
}

/* What restart_if_off() found and did. */
struct restart_result {
    int state;          /* AFFINITY_INFO answer. The rest is valid if OFF */
    bool died;          /* it had not been settled since it stopped */
    bool locks_ok;      /* if died: sched_dead_cpu_ok() */
    uint32_t faults;    /* if died: within the window, this one included */
    bool doubtful;      /* OFF is not enough to retire it; nothing was done */
    bool retired;       /* it stays off; CPU_ON was not called */
    int on_rc;          /* CPU_ON answer, if not retired */
    struct sched_dead_list dead;
};

static bool is_contradiction(int on_rc)
{
    return on_rc == PSCI_ALREADY_ON || on_rc == PSCI_ON_PENDING;
}

/* Deaths of `cpu` within CPU_FAULT_WINDOW_S, with one that is happening now. */
static uint32_t count_faults(uint32_t cpu)
{
    const uint64_t window = timer_get_frequency() * CPU_FAULT_WINDOW_S;
    const uint64_t now = timer_get_count();
    uint32_t n = 1;
    for (uint32_t i = 0; i < past_faults[cpu].known; i++) {
        n += now - past_faults[cpu].at[i] < window ? 1u : 0u;
    }
    return n;
}

/*
 * The one step that says what the death of a CPU means (#1733). PSCI said
 * OFF. The CPU may have been started again since, but then it waits in
 * secondary_init(). Under restart_lock.
 */
static void cpu_died(uint32_t cpu, bool restart, struct sched_dead_list *dead)
{
    const uint32_t room = CPU_FAULT_LIMIT - 1u;
    for (uint32_t i = room - 1u; i > 0; i--) {
        past_faults[cpu].at[i] = past_faults[cpu].at[i - 1u];
    }
    past_faults[cpu].at[0] = timer_get_count();
    if (past_faults[cpu].known < room) {
        past_faults[cpu].known++;
    }
    cpu_par_cpu_settling(cpu);
    sched_settle_dead_cpu(cpu, restart, dead);
#if defined(CPU_SUPERVISOR_TEST_HOOKS)
    last_dead = *dead;
#endif
}

/*
 * If PSCI says that `cpu` is off, settle its last life and start it again, or
 * retire it.
 */
static void restart_if_off(uint32_t cpu, struct restart_result *res)
{
    const uint64_t mpidr = cpu_logical_map[cpu];
    const irq_flags_t flags = spin_lock_irqsave(&restart_lock);

    /* Asked again: another caller may have restarted it meanwhile. */
    res->state = affinity_info(mpidr);
    if (res->state != PSCI_AFF_OFF) {
        goto out;
    }
    const enum cpu_state before = cpu_state(cpu);
    if (before == CPU_RETIRED) {
        res->retired = true;
        goto out;
    }

    /* OFF: it never started, or was settled and CPU_ON failed then. */
    res->died = before != CPU_OFF;
    if (res->died) {
        /* From here on nobody places tasks there or waits long for its locks. */
        smp_set_cpu_state(cpu, CPU_FAULTED);
        res->locks_ok = sched_dead_cpu_ok(cpu);
        res->faults = count_faults(cpu);
        if (!res->locks_ok || res->faults >= CPU_FAULT_LIMIT) {
            if (before != CPU_FAULTED) {
                /* The CPU did not report that it stops, as every path to
                 * CPU_OFF does (it runs, or is still starting), and there is
                 * no CPU_ON here whose answer could show that PSCI is wrong. */
                res->doubtful = true;
                sched_cpu_not_dead(cpu);
                smp_set_cpu_state(cpu, before);
                goto out;
            }
            cpu_died(cpu, false, &res->dead);
            smp_set_cpu_state(cpu, CPU_RETIRED);
            res->retired = true;
            goto out;
        }
    }

    const uint32_t boot_flag = cpu_boot_flag[cpu];
    cpu_boot_flag[cpu] = 0;
    smp_set_cpu_state(cpu, CPU_RESTARTING);
    /* Complete the stores above before CPU_ON, as boot_secondary does. */
    __asm__ volatile("dsb sy" ::: "memory");

    res->on_rc = cpu_on(mpidr, (uintptr_t)&secondary_entry, cpu);
    resurrect_attempts[cpu]++;

    if (is_contradiction(res->on_rc)) {
        /* Contradicts OFF, which no other caller can have changed. Trust
         * the answer that keeps the tasks: nothing was settled yet. */
        cpu_boot_flag[cpu] = boot_flag;
        sched_cpu_not_dead(cpu);
        smp_set_cpu_state(cpu, before);
        goto out;
    }
    if (res->died) {
        cpu_died(cpu, true, &res->dead);
    }
    /* STARTING lets the CPU out of its wait in secondary_init(). */
    smp_set_cpu_state(cpu, res->on_rc == PSCI_SUCCESS ? CPU_STARTING : CPU_OFF);
out:
    spin_unlock_irqrestore(&restart_lock, flags);
}

static void print_death(uint32_t cpu, const struct restart_result *res)
{
    static const char *const fate[] = {
        [SCHED_DEAD_RUNNING] = "was running there: ended",
        [SCHED_DEAD_MOVED] = "was waiting there: moved to another CPU",
        [SCHED_DEAD_KEPT] = "is pinned there: waits for the restarted CPU",
        [SCHED_DEAD_ENDED] = "is pinned there: ended",
        [SCHED_DEAD_STUCK] = "could not be ended; its slot is lost",
    };
    WARN("cpu_supervisor: CPU %u died (fault %u; limit %u within %u s)", cpu,
         res->faults, CPU_FAULT_LIMIT, CPU_FAULT_WINDOW_S);
    for (uint32_t i = 0; i < res->dead.count; i++) {
        WARN("cpu_supervisor: CPU %u: task '%s' (id %u) %s", cpu,
             res->dead.task[i].name, res->dead.task[i].id,
             fate[res->dead.task[i].fate]);
        if (res->dead.task[i].mutexes != 0) {
            WARN("cpu_supervisor: it held %u mutex(es), which stay locked (#1500)",
                 (unsigned)res->dead.task[i].mutexes);
        }
    }
    if (res->retired) {
        WARN("cpu_supervisor: CPU %u stays off until a reboot: %s", cpu,
             !res->locks_ok ? "it died with a scheduler lock held"
                            : "too many faults");
    }
}

int cpu_supervisor_resurrect(uint32_t cpu)
{
    if (cpu == 0 || cpu >= cpu_count) {
        WARN("cpu_supervisor: invalid resurrect target %u (cpu_count=%u)",
             cpu, cpu_count);
        return -1;
    }

    if (cpu_state(cpu) == CPU_RETIRED) {
        return -5;      /* said once, when it was retired */
    }

    /* Asked once without the lock, for the message: a call for a CPU that is
     * on prints and masks nothing. */
    struct restart_result res = { .state = affinity_info(cpu_logical_map[cpu]) };
    if (res.state == PSCI_AFF_OFF) {
        INFO("cpu_supervisor: CPU %u is off", cpu);
        restart_if_off(cpu, &res);
    }

    if (res.state < 0) {
        WARN("cpu_supervisor: AFFINITY_INFO for CPU %u failed (%d); "
             "left alone", cpu, res.state);
        return -3;
    }
    if (res.state != PSCI_AFF_OFF) {
        INFO("cpu_supervisor: CPU %u is %s, not off; left alone", cpu,
             res.state == PSCI_AFF_ON ? "on" : "being started");
        return -2;
    }
    if (res.doubtful) {
        WARN("cpu_supervisor: PSCI said OFF for CPU %u, which did not report "
             "that it stops; left alone", cpu);
        return -2;
    }
    if (!res.retired && is_contradiction(res.on_rc)) {
        WARN("cpu_supervisor: PSCI said OFF for CPU %u, then CPU_ON returned "
             "%d; left alone", cpu, res.on_rc);
        return -2;
    }
    if (res.died) {
        print_death(cpu, &res);
        sched_reap_exited(&res.dead);
    }
    if (res.retired) {
        return -5;
    }
    if (res.on_rc != PSCI_SUCCESS) {
        WARN("cpu_supervisor: psci_cpu_on(%u) returned %d; CPU left offline",
             cpu, res.on_rc);
        return -4;
    }

    uint32_t waited_us = wait_for_boot_flag(cpu, RESURRECT_TIMEOUT_US);
    if (waited_us < RESURRECT_TIMEOUT_US) {
        INFO("cpu_supervisor: CPU %u resurrected (boot flag set after "
             "%u us; total successes=%lu)",
             cpu, waited_us, (unsigned long)resurrect_successes[cpu]);
    } else {
        /* It stays marked offline until it reaches secondary_init(). */
        WARN("cpu_supervisor: CPU %u was started but did not signal within "
             "%u us", cpu, RESURRECT_TIMEOUT_US);
    }
    return 0;
}

void cpu_supervisor_cpu_reports(uint32_t cpu)
{
    if (resurrect_attempts[cpu] == 0) {
        return;         /* its first start, by smp_init() */
    }
    resurrect_successes[cpu]++;
    cpu_par_cpu_back(cpu);
}

void cpu_supervisor_get_stats(struct cpu_supervisor_stats *out)
{
    if (!out) return;
    out->dormancy_warnings = dormancy_warnings;
    for (uint32_t i = 0; i < MAX_CPUS; i++) {
        out->frozen_samples[i]      = frozen_samples[i];
        out->resurrect_attempts[i]  = resurrect_attempts[i];
        out->resurrect_successes[i] = resurrect_successes[i];
    }
}

static void supervisor_seed(void)
{
    for (uint32_t c = 0; c < MAX_CPUS; c++) {
        last_activity[c]  = cpu_activity(c);
        frozen_samples[c] = 0;
    }
}

/* One sample of every secondary. Task context. */
static void supervisor_tick(void)
{
    for (uint32_t c = 1; c < cpu_count; c++) {
        if (cpu_state(c) == CPU_RETIRED) {
            continue;
        }
        /* One that reported its fault needs no proof by standing still. */
        const bool reported = cpu_state(c) == CPU_FAULTED;
        uint32_t cur = cpu_activity(c);
        if (cur != last_activity[c] && !reported) {
            last_activity[c]  = cur;
            frozen_samples[c] = 0;
            continue;
        }

        uint32_t frozen = frozen_samples[c] + 1u;
        frozen_samples[c] = frozen;
        if (frozen < SUPERVISOR_FROZEN_THRESHOLD && !reported) {
            continue;
        }

        /* Asked again on every further sample: a CPU that is still printing
         * its fault dump is on now and off a moment later. */
        int state = affinity_info(cpu_logical_map[c]);
        if (state == PSCI_AFF_OFF) {
            (void)cpu_supervisor_resurrect(c);
            frozen_samples[c] = 0;      /* a failed start is tried again */
        } else if (frozen == SUPERVISOR_FROZEN_THRESHOLD) {
            WARN("cpu_supervisor: CPU %u: no tick, schedule or idle pass for "
                 "%u samples, but it is not off (PSCI %d); left alone",
                 c, frozen, state);
            dormancy_warnings++;
        }
    }
}

#if defined(PLATFORM_RASPI5)
/*
 * Supervisor task entry. Runs forever on CPU 0, sampling once per
 * SUPERVISOR_TICK_MS. Lives at TASK_PRIORITY_LOW — it's monitoring
 * infrastructure, not load-bearing for any deadline.
 */
static void cpu_supervisor_task_entry(void *arg)
{
    (void)arg;
    supervisor_seed();

    while (true) {
        sleep_ms(SUPERVISOR_TICK_MS);
        supervisor_tick();
        cpu_boost_keepalive();
    }
}

void cpu_supervisor_start(void)
{
    /* Single-CPU deployments don't need the supervisor — there are
     * no secondaries to monitor. */
    if (cpu_count <= 1) {
        return;
    }

    struct task *sup = task_create_with_priority("cpu_supervisor",
                                                 cpu_supervisor_task_entry,
                                                 NULL,
                                                 TASK_PRIORITY_LOW);
    if (!sup) {
        WARN("cpu_supervisor: failed to create supervisor task — "
             "auto-resurrection disabled");
        return;
    }
    /* Pin to CPU 0. The supervisor monitors secondary CPUs; pinning
     * it ensures it always has a live CPU to schedule on, even if a
     * secondary is the one being resurrected. */
    sup->cpu_affinity = 0;
    supervisor_running = scheduler_add_task(sup) == 0;
    INFO("cpu_supervisor: started (sample %u ms, threshold %u samples)",
         SUPERVISOR_TICK_MS, SUPERVISOR_FROZEN_THRESHOLD);
}

#else
void cpu_supervisor_start(void) {}
#endif /* PLATFORM_RASPI5 */

#if defined(CPU_SUPERVISOR_TEST_HOOKS)
_Static_assert(SUPERVISOR_TEST_THRESHOLD == SUPERVISOR_FROZEN_THRESHOLD,
               "tests and supervisor disagree on the threshold");

void cpu_supervisor_set_running_for_test(bool on)
{
    supervisor_running = on;
}

void cpu_supervisor_seed_for_test(void)
{
    supervisor_seed();
}

void cpu_supervisor_tick_for_test(void)
{
    supervisor_tick();
}

void cpu_supervisor_set_affinity_info_for_test(int (*fn)(uint64_t mpidr))
{
    affinity_info = fn ? fn : psci_affinity_info;
}

void cpu_supervisor_set_cpu_on_for_test(int (*fn)(uint64_t mpidr, uintptr_t entry,
                                                  uintptr_t context))
{
    cpu_on = fn ? fn : psci_cpu_on;
}

const struct sched_dead_list *cpu_supervisor_last_dead_for_test(void)
{
    return &last_dead;
}

void cpu_supervisor_age_faults_for_test(uint32_t cpu, uint32_t seconds)
{
    for (uint32_t i = 0; i < past_faults[cpu].known; i++) {
        /* May wrap: only differences are used. */
        past_faults[cpu].at[i] -= timer_get_frequency() * seconds;
    }
}

void cpu_supervisor_forget_faults_for_test(uint32_t cpu)
{
    past_faults[cpu].known = 0;
    if (cpu_state(cpu) == CPU_RETIRED) {
        sched_test_reopen_dead_cpu(cpu);
        smp_set_cpu_state(cpu, CPU_OFF);
    }
}
#endif

#else  /* not built for this platform */

#include "cpu_supervisor.h"

/* Stubs, so that the API is callable unconditionally from kernel init and
 * the shell. */
void cpu_supervisor_start(void) {}
bool cpu_supervisor_is_running(void) { return false; }
int  cpu_supervisor_resurrect(uint32_t cpu) { (void)cpu; return -1; }
void cpu_supervisor_cpu_reports(uint32_t cpu) { (void)cpu; }
void cpu_supervisor_get_stats(struct cpu_supervisor_stats *out)
{
    if (!out) return;
    *out = (struct cpu_supervisor_stats){0};
}

#endif
