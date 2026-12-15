/*
 * pd_witness.h - witness of the preempt_disabled[] protocol (#1287, #1284).
 *
 * Build option PD_WITNESS (Make PD_WITNESS=ON|OFF, CMake PD_WITNESS, C
 * CONFIG_PD_WITNESS): OFF in production images, ON by default in boot-test
 * kernels. Off, every hook below is an empty macro and pd_witness.c is not
 * built, so the production objects are unchanged.
 *
 * The protocol (ADR 0008, #1229, #1242): preempt_disabled[c].v is 1 while
 * CPU c is inside a context switch (from the set in schedule(), or in
 * scheduler_start() or resched_trampoline, to the clear by the task that
 * runs next on c) and 0 while a task runs on c outside the scheduler. Only
 * CPU c writes preempt_disabled[c]. While it is 1, c's tick does not
 * schedule and the trampoline does not arm, so the task on c cannot move.
 *
 * Checks (each read with local interrupts masked, the tick included):
 *
 *  W1 "resume"      schedule(), switch path, when switch_to() returns into
 *                   the incoming task, before the clear:
 *                   preempt_disabled[cpu_id()] == 1. The CPU that switched
 *                   the task in set its own flag before its window and
 *                   nothing clears it before this task does.
 *  W2 "exit"        right after that clear: preempt_disabled[cpu_id()] == 0,
 *                   the CPU id read again. The reverted #1229 line (clear
 *                   with the pre-switch id) fails it.
 *  W1F "first-run"  task_entry_trampoline, a new task's first run, before
 *                   its clear: preempt_disabled[cpu_id()] == 1 (set by the
 *                   schedule() or scheduler_start() that switched it in).
 *  W2F "first-exit" right after that clear: 0.
 *  W3 "owner"       at every store to preempt_disabled[idx] (schedule()'s set
 *                   and clear, scheduler_start(), task_entry_trampoline,
 *                   resched_trampoline's set and clear, the cooperative
 *                   tick's save and restore, the Pi 5 `irqtest single`
 *                   diagnostic's set and clear in shell_sys.c):
 *                   idx == cpu_id(). This is the writer rule itself,
 *                   checked at the writer, so it sees a wrong-CPU set (CPU
 *                   Y writes CPU X's flag: the #1242 class) on the CPU that
 *                   makes it, whatever X is doing. Every C store outside
 *                   the tests goes through PD_STORE below, so the check
 *                   and the store use the same index expression. The two
 *                   assembly stores in resched_trampoline pass x0 to the
 *                   check and then store through x0; a bug that changed
 *                   x0 between the call and the store would not be seen.
 *                   W1 sees the same defect only from Y's incoming task, as
 *                   a 0 where 1 is expected, and X's next switch-in erases
 *                   the stray 1 without a trace.
 *  W4 "early-ret"   schedule()'s return without a switch, still under the
 *                   run-queue lock: preempt_disabled[this_cpu] is the value
 *                   it had when the lock was taken. Nothing else may write
 *                   this CPU's flag in that masked, locked stretch.
 *
 * Every check counts per kind and CPU; a violation counts per kind and CPU
 * and the first PDW_PRINT_MAX print at once (CPU, task, expected, observed,
 * site). pd_witness_report() prints the totals and returns the unexpected
 * count of the same snapshot; the test harness calls it at the end of every
 * run and fails the run when that count is non-zero, that is, on any
 * violation outside the seeded test (test_pd_witness.c), which brackets its
 * deliberate violations with pd_witness_seed_begin()/_end(). A violation
 * whose CPU id is out of range (cpu >= MAX_CPUS) cannot index the per-CPU
 * counts; it is counted in bad_cpu (printed as bad-cpu=N) and is part of
 * the unexpected count, so it fails the run too.
 *
 * One report reads the counters once, so its lines agree with each other
 * even while violations keep arriving (a mutation that fires on every
 * switch): the per-site W3 counts are read first and a site is counted
 * after its violation, so the site total is at most the owner total (equal
 * when nothing is in flight), and the seeded counts are read before the
 * violation counts, so unexpected never underflows.
 */
#ifndef PD_WITNESS_H
#define PD_WITNESS_H

/* Store sites for W3 (printed with a violation). */
#define PDW_SITE_SCHED_SET      1u   /* schedule(): set before the window */
#define PDW_SITE_SCHED_CLEAR    2u   /* schedule(): clear after switch_to() */
#define PDW_SITE_START_SET      3u   /* scheduler_start(): first switch */
#define PDW_SITE_ENTRY_CLEAR    4u   /* task_entry_trampoline(): first run */
#define PDW_SITE_TRAMP_SET      5u   /* resched_trampoline: before schedule */
#define PDW_SITE_TRAMP_CLEAR    6u   /* resched_trampoline: after schedule */
#define PDW_SITE_COOP_SET       7u   /* coop_preempt_maybe_tick(): set */
#define PDW_SITE_COOP_RESTORE   8u   /* coop_preempt_maybe_tick(): restore */
#define PDW_SITE_IRQTEST_SET    9u   /* shell `irqtest single` (Pi 5 diag): set */
#define PDW_SITE_IRQTEST_CLEAR  10u  /* shell `irqtest single`: clear */
#define PDW_SITE_SEEDED         99u  /* test_pd_witness.c */

#if !defined(__ASSEMBLER__)

#include <stdint.h>

enum pd_witness_kind {
    PDW_RESUME = 0,     /* W1 */
    PDW_EXIT,           /* W2 */
    PDW_FIRST_RUN,      /* W1F */
    PDW_FIRST_EXIT,     /* W2F */
    PDW_OWNER,          /* W3 */
    PDW_EARLY_RET,      /* W4 */
    PDW_KINDS
};

#if defined(CONFIG_PD_WITNESS)

struct pd_witness_totals {
    uint64_t checks[PDW_KINDS];     /* all CPUs */
    uint64_t viol[PDW_KINDS];       /* all CPUs, seeded included */
    uint64_t seeded[PDW_KINDS];     /* violations inside a seed bracket */
    uint64_t owner_sites;           /* sum of the per-site W3 counts */
    uint64_t bad_cpu;               /* violations with cpu >= MAX_CPUS */
};

void pd_witness_resume(void);
void pd_witness_exit(void);
void pd_witness_first_run(void);
void pd_witness_first_exit(void);
void pd_witness_owner(uint32_t idx, uint32_t site);
void pd_witness_early_ret(uint32_t cpu, int at_lock);

void pd_witness_totals(struct pd_witness_totals *out);
uint64_t pd_witness_unexpected(void);
/* Prints the totals from one snapshot and returns its unexpected count.
 * The snapshot lives in one static buffer, so only one report may run at a
 * time: its only callers are the test harness's end-of-run gate and its
 * after-pass report, both in the harness task. pd_witness_totals() and
 * pd_witness_unexpected() use the caller's storage and may run anywhere. */
uint64_t pd_witness_report(const char *tag);
const char *pd_witness_kind_name(uint32_t kind);

/* Seeded test only: violations recorded on the calling CPU between begin
 * and end are counted as seeded (printed with "(seeded)", not toward the
 * print limit, and not in pd_witness_unexpected()). Call with local
 * interrupts masked so the bracket stays on one CPU. */
void pd_witness_seed_begin(void);
void pd_witness_seed_end(void);

#define PD_WITNESS_RESUME()             pd_witness_resume()
#define PD_WITNESS_EXIT()               pd_witness_exit()
#define PD_WITNESS_FIRST_RUN()          pd_witness_first_run()
#define PD_WITNESS_FIRST_EXIT()         pd_witness_first_exit()
#define PD_WITNESS_OWNER(idx, site)     pd_witness_owner((uint32_t)(idx), (site))
#define PD_WITNESS_EARLY_RET(cpu, v0)   pd_witness_early_ret((cpu), (v0))
#define PD_WITNESS_ONLY(...)            __VA_ARGS__

#else /* !CONFIG_PD_WITNESS */

#define PD_WITNESS_RESUME()             do { } while (0)
#define PD_WITNESS_EXIT()               do { } while (0)
#define PD_WITNESS_FIRST_RUN()          do { } while (0)
#define PD_WITNESS_FIRST_EXIT()         do { } while (0)
#define PD_WITNESS_OWNER(idx, site)     do { } while (0)
#define PD_WITNESS_EARLY_RET(cpu, v0)   do { } while (0)
#define PD_WITNESS_ONLY(...)

#endif /* CONFIG_PD_WITNESS */

/*
 * PD_STORE(cpu, val, site): every C store to preempt_disabled[] outside
 * kernel/tests/ goes through this (the two assembly stores in
 * resched_trampoline call the check themselves), so the W3 owner check
 * always sees the index the store really uses (a mutation or a bug in the
 * index changes both). Without PD_WITNESS it is exactly
 * `preempt_disabled[cpu].v = val`. Needs sched.h.
 */
#define PD_STORE(cpu, val, site)                                        \
    do {                                                                \
        PD_WITNESS_OWNER((cpu), (site));                                \
        preempt_disabled[(cpu)].v = (val);                              \
    } while (0)

#endif /* !__ASSEMBLER__ */

#endif /* PD_WITNESS_H */
