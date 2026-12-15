/*
 * pd_witness.c - witness of the preempt_disabled[] protocol (#1287, #1284).
 * Built only with PD_WITNESS=ON; the checks and their reasoning are in
 * kernel/include/pd_witness.h.
 *
 * Every read of cpu_id() and of a flag here is made with the tick's
 * interrupt class masked (IRQ, plus FIQ under PI5_FIQ_TIMER), so the CPU
 * cannot change between the id and the flag. Counters are per CPU and
 * updated with atomics: the CPU id used to index them was read inside the
 * masked section, and the task may have moved by the time the counter is
 * bumped, so another CPU can touch the same slot. Check and violation
 * counts are relaxed; the per-site W3 and seeded counts are bumped after
 * the violation count with release and read first with acquire
 * (pdw_record, pd_witness_snapshot), so a report never shows more sites
 * or seeded than violations.
 */
#include "pd_witness.h"
#include "sched.h"
#include "smp.h"
#include "task.h"
#include "uart.h"
#include "spinlock.h"
#include <stdbool.h>

#define PDW_PRINT_MAX   8u

static const char *const pdw_names[PDW_KINDS] = {
    "resume", "exit", "first-run", "first-exit", "owner", "early-ret",
};

static volatile uint64_t pdw_checks[PDW_KINDS][MAX_CPUS];
static volatile uint64_t pdw_viol[PDW_KINDS][MAX_CPUS];
static volatile uint64_t pdw_seeded[PDW_KINDS];
/* Violations whose CPU id is out of range (cpu >= MAX_CPUS), which cannot
 * index the per-CPU counts; any kind. Added to the unexpected count, so
 * they fail the run, and printed as bad-cpu=N when nonzero. */
static volatile uint64_t pdw_viol_badcpu;
/* W3 violations by store site (PDW_SITE_*; ids >= PDW_OWNER_SITES - 1,
 * i.e. the seeded 99, share the last slot). Printed by pd_witness_report()
 * from a safe context, so the site of a violation can be read even when
 * the immediate print of pdw_record() is interleaved with other output or
 * past PDW_PRINT_MAX. */
#define PDW_OWNER_SITES 16u
static volatile uint64_t pdw_owner_site[PDW_OWNER_SITES];
static volatile uint32_t pdw_printed;
/* CPU + 1 of the seeded test while it is inside its bracket, else 0. */
static volatile uint32_t pdw_seeding;

static inline irq_flags_t pdw_mask(void)
{
#if defined(PI5_FIQ_TIMER) && !defined(PLATFORM_X86_64)
    irq_flags_t f;
    __asm__ volatile("mrs %0, daif\n\tmsr daifset, #3" : "=r"(f) :: "memory");
    return f;
#else
    return irq_save();
#endif
}

const char *pd_witness_kind_name(uint32_t kind)
{
    return kind < PDW_KINDS ? pdw_names[kind] : "?";
}

static void pdw_count(uint32_t kind, uint32_t cpu)
{
    if (cpu < MAX_CPUS) {
        __atomic_fetch_add(&pdw_checks[kind][cpu], 1, __ATOMIC_RELAXED);
    }
}

/*
 * A violation. `cpu` is the CPU the check ran on (read masked).
 *
 * Callers include schedule() under rq_lock[cpu] with IRQs masked (W4, and
 * W3 at the SCHED_SET store), and resched_trampoline with IRQs masked. The
 * print therefore takes no lock: uart_printf_unlocked, as slot_trace.c's
 * dump does. The locked uart_printf would add a UART-lock-inside-rq_lock
 * nesting that no other scheduler path has and that nothing checks, so a
 * debug print would carry its own deadlock risk (and on a mutation that
 * fires on every CPU, all of them would queue on one lock with the tick
 * masked). Unlocked, a line can interleave with
 * another CPU's output; the counters, not the text, are what the harness
 * checks. Prints are bounded: PDW_PRINT_MAX outside seed brackets, plus one
 * per seeded violation (test_pd_witness.c seeds one per kind).
 */
static void pdw_record(uint32_t kind, uint32_t cpu, int expected, int observed,
                       uint32_t detail)
{
    /* The site and seeded counts are bumped after the violation count,
     * with release, and only when it was bumped; pd_witness_snapshot()
     * reads them first, with acquire, so a report never shows more sites
     * or seeded than violations. */
    bool counted = cpu < MAX_CPUS;
    if (counted) {
        __atomic_fetch_add(&pdw_viol[kind][cpu], 1, __ATOMIC_RELAXED);
        if (kind == PDW_OWNER) {
            uint32_t slot = detail < PDW_OWNER_SITES - 1u ? detail : PDW_OWNER_SITES - 1u;
            __atomic_fetch_add(&pdw_owner_site[slot], 1, __ATOMIC_RELEASE);
        }
    } else {
        __atomic_fetch_add(&pdw_viol_badcpu, 1, __ATOMIC_RELAXED);
    }
    bool seeded = __atomic_load_n(&pdw_seeding, __ATOMIC_RELAXED) == cpu + 1;
    if (seeded) {
        if (counted) {
            __atomic_fetch_add(&pdw_seeded[kind], 1, __ATOMIC_RELEASE);
        }
    } else if (__atomic_fetch_add(&pdw_printed, 1, __ATOMIC_RELAXED) >=
               PDW_PRINT_MAX) {
        return;
    }
    struct task *t = task_current();
    uart_printf_unlocked("\n[PDW] violation %s%s: cpu=%u task id=%u name='%s' "
                "expected=%d observed=%d detail=%u\n",
                pdw_names[kind], seeded ? " (seeded)" : "", cpu,
                t ? (unsigned int)t->id : 0u, t ? t->name : "(none)",
                expected, observed, detail);
}

/* Read this CPU's id and flag as a pair, masked. */
static uint32_t pdw_read_own(int *flag)
{
    irq_flags_t f = pdw_mask();
    uint32_t cpu = cpu_id();
    *flag = cpu < MAX_CPUS ? preempt_disabled[cpu].v : -1;
    irq_restore(f);
    return cpu;
}

static void pdw_expect_own(uint32_t kind, int want)
{
    int v;
    uint32_t cpu = pdw_read_own(&v);
    pdw_count(kind, cpu);
    if (v != want) {
        pdw_record(kind, cpu, want, v, 0);
    }
}

void pd_witness_resume(void)      { pdw_expect_own(PDW_RESUME, 1); }
void pd_witness_exit(void)        { pdw_expect_own(PDW_EXIT, 0); }
void pd_witness_first_run(void)   { pdw_expect_own(PDW_FIRST_RUN, 1); }
void pd_witness_first_exit(void)  { pdw_expect_own(PDW_FIRST_EXIT, 0); }

/* W3: the store about to be (or just) made indexes `idx`; the storing CPU
 * must be idx. Expected/observed print the two CPU ids. */
void pd_witness_owner(uint32_t idx, uint32_t site)
{
    irq_flags_t f = pdw_mask();
    uint32_t cpu = cpu_id();
    irq_restore(f);
    pdw_count(PDW_OWNER, cpu);
    if (idx != cpu) {
        pdw_record(PDW_OWNER, cpu, (int)cpu, (int)idx, site);
    }
}

/* W4: called masked, under rq_lock[cpu], on schedule()'s no-switch return;
 * at_lock is the flag read when the lock was taken. */
void pd_witness_early_ret(uint32_t cpu, int at_lock)
{
    int v = cpu < MAX_CPUS ? preempt_disabled[cpu].v : -1;
    pdw_count(PDW_EARLY_RET, cpu);
    if (v != at_lock) {
        pdw_record(PDW_EARLY_RET, cpu, at_lock, v, 0);
    }
}

void pd_witness_seed_begin(void)
{
    __atomic_store_n(&pdw_seeding, cpu_id() + 1, __ATOMIC_RELAXED);
}

void pd_witness_seed_end(void)
{
    __atomic_store_n(&pdw_seeding, 0, __ATOMIC_RELAXED);
}

/* One read of every counter, in the order the header describes: sites and
 * seeded first (acquire, pairing with pdw_record's release), then the
 * per-CPU counts. Totals are summed from the copy, so a report's totals,
 * per-CPU lines and unexpected count describe the same instant. */
struct pdw_snapshot {
    uint64_t site[PDW_OWNER_SITES];
    uint64_t checks[PDW_KINDS][MAX_CPUS];
    uint64_t viol[PDW_KINDS][MAX_CPUS];
    struct pd_witness_totals t;
};

static void pd_witness_snapshot(struct pdw_snapshot *s)
{
    s->t.owner_sites = 0;
    for (uint32_t i = 0; i < PDW_OWNER_SITES; i++) {
        s->site[i] = __atomic_load_n(&pdw_owner_site[i], __ATOMIC_ACQUIRE);
        s->t.owner_sites += s->site[i];
    }
    for (uint32_t k = 0; k < PDW_KINDS; k++) {
        s->t.seeded[k] = __atomic_load_n(&pdw_seeded[k], __ATOMIC_ACQUIRE);
    }
    s->t.bad_cpu = __atomic_load_n(&pdw_viol_badcpu, __ATOMIC_RELAXED);
    for (uint32_t k = 0; k < PDW_KINDS; k++) {
        s->t.checks[k] = 0;
        s->t.viol[k] = 0;
        for (uint32_t c = 0; c < MAX_CPUS; c++) {
            s->checks[k][c] = __atomic_load_n(&pdw_checks[k][c], __ATOMIC_RELAXED);
            s->viol[k][c] = __atomic_load_n(&pdw_viol[k][c], __ATOMIC_RELAXED);
            s->t.checks[k] += s->checks[k][c];
            s->t.viol[k] += s->viol[k][c];
        }
    }
}

static uint64_t pdw_unexpected_of(const struct pd_witness_totals *t)
{
    uint64_t n = t->bad_cpu;
    for (uint32_t k = 0; k < PDW_KINDS; k++) {
        n += t->viol[k] - t->seeded[k];
    }
    return n;
}

/* Only pd_witness_report() uses this buffer (about 1 KiB, kept off the
 * caller's stack); see the one-caller rule in pd_witness.h. */
static struct pdw_snapshot pdw_snap;

/* Same read order as pd_witness_snapshot(), summed straight into *out, so
 * any number of callers may run at once. */
void pd_witness_totals(struct pd_witness_totals *out)
{
    out->owner_sites = 0;
    for (uint32_t i = 0; i < PDW_OWNER_SITES; i++) {
        out->owner_sites += __atomic_load_n(&pdw_owner_site[i], __ATOMIC_ACQUIRE);
    }
    for (uint32_t k = 0; k < PDW_KINDS; k++) {
        out->seeded[k] = __atomic_load_n(&pdw_seeded[k], __ATOMIC_ACQUIRE);
    }
    out->bad_cpu = __atomic_load_n(&pdw_viol_badcpu, __ATOMIC_RELAXED);
    for (uint32_t k = 0; k < PDW_KINDS; k++) {
        out->checks[k] = 0;
        out->viol[k] = 0;
        for (uint32_t c = 0; c < MAX_CPUS; c++) {
            out->checks[k] += __atomic_load_n(&pdw_checks[k][c], __ATOMIC_RELAXED);
            out->viol[k] += __atomic_load_n(&pdw_viol[k][c], __ATOMIC_RELAXED);
        }
    }
}

uint64_t pd_witness_unexpected(void)
{
    struct pd_witness_totals t;
    pd_witness_totals(&t);
    return pdw_unexpected_of(&t);
}

uint64_t pd_witness_report(const char *tag)
{
    struct pdw_snapshot *s = &pdw_snap;
    pd_witness_snapshot(s);
    uint64_t seeded = 0;
    uint64_t unexpected = pdw_unexpected_of(&s->t);
    uart_printf("[PDW] %s: checks", tag);
    for (uint32_t k = 0; k < PDW_KINDS; k++) {
        uart_printf(" %s=%lu", pdw_names[k], (unsigned long)s->t.checks[k]);
        seeded += s->t.seeded[k];
    }
    uart_printf("\n[PDW] %s: violations", tag);
    for (uint32_t k = 0; k < PDW_KINDS; k++) {
        uart_printf(" %s=%lu", pdw_names[k], (unsigned long)s->t.viol[k]);
    }
    if (s->t.bad_cpu != 0) {
        uart_printf(" bad-cpu=%lu", (unsigned long)s->t.bad_cpu);
    }
    uart_printf(" seeded=%lu unexpected=%lu\n", (unsigned long)seeded,
                (unsigned long)unexpected);
    uart_printf("[PDW] %s: owner violations by site:", tag);
    uint64_t any_site = 0;
    for (uint32_t i = 0; i < PDW_OWNER_SITES; i++) {
        uint64_t n = s->site[i];
        if (n != 0) {
            uart_printf(i == PDW_OWNER_SITES - 1u ? " site>=%u:%lu" : " site%u:%lu",
                        i, (unsigned long)n);
            any_site += n;
        }
    }
    uart_printf(any_site ? "\n" : " none\n");
    for (uint32_t c = 0; c < MAX_CPUS; c++) {
        uint64_t any = 0;
        for (uint32_t k = 0; k < PDW_KINDS; k++) {
            any += s->checks[k][c] + s->viol[k][c];
        }
        if (any == 0) {
            continue;
        }
        uart_printf("[PDW]   cpu%u:", c);
        for (uint32_t k = 0; k < PDW_KINDS; k++) {
            uart_printf(" %s=%lu/%lu", pdw_names[k],
                        (unsigned long)s->viol[k][c],
                        (unsigned long)s->checks[k][c]);
        }
        uart_printf("\n");
    }
    return unexpected;
}
