/*
 * test_bench_user.c - Tests of `ubench` (USER_BENCH=ON, ARM64, #1673):
 * kernel/src/bench_user.c and the EL0 programs in kernel/src/user_bench.c.
 *
 * They check that a run really made the calls and round trips it reports,
 * that the bench system calls refuse what they must, and that no run leaves
 * a task, page, address-space id or queue behind. No latency is checked:
 * under QEMU the figures mean nothing.
 */

#include "test_harness.h"
#include "unity.h"
#include "test_wait.h"
#include "../include/bench_user.h"
#include "../include/ipc.h"
#include "../include/kill_defer.h"
#include "../include/pmm.h"
#include "../include/sched.h"
#include "../include/shell.h"
#include "../include/shell_io.h"
#include "../include/shell_session.h"
#include "../include/smp.h"
#include "../include/string.h"
#include "../include/syscall.h"
#include "../include/task.h"
#include "../include/timer.h"
#include "../include/trap.h"
#include "../include/uart.h"
#include "../include/vmm.h"
#include <stddef.h>
#include <stdint.h>

#define TIMEOUT_MS  20000u      /* a hang guard: a loaded host is slow */
#define PLANNED     BENCH_USER_IPC_SEPARATE     /* the calls ADR 0019 plans */

static uint32_t bench_cpu(void)
{
    return cpu_count > 1 ? 1u : 0u;
}

/* ---- Leak accounting ---- */

struct usage {
    size_t   free_pages;
    uint32_t tasks;
    uint32_t queues;
};

static struct usage usage_now(void)
{
    struct usage u = { .free_pages = pmm_get_free_pages() };
    for (uint32_t i = 0; i < MAX_TASKS; i++) {
        const struct task *t = task_slot(i);
        if (t && t->id != 0) {
            u.tasks++;
        }
    }
    struct ipc_stats s;
    ipc_get_stats(&s);
    u.queues = s.queue_count;
    return u;
}

static bool back_to(void *ctx)
{
    const struct usage *before = ctx;
    const struct usage now = usage_now();
    return now.free_pages >= before->free_pages && now.tasks <= before->tasks &&
           now.queues <= before->queues;
}

/* Waits, because another CPU may still be freeing the last task's pages. */
static void check_nothing_left(struct usage *before)
{
    long long us = test_wait_until("ubench resources back", back_to, before,
                                   TEST_WAIT_S(5));
    const struct usage now = usage_now();
    if (us < 0) {
        uart_printf("[ubench] before: %lu free pages, %u tasks, %u queues;"
                    " after: %lu, %u, %u\n",
                    (unsigned long)before->free_pages, before->tasks,
                    before->queues, (unsigned long)now.free_pages, now.tasks,
                    now.queues);
    }
    TEST_ASSERT_TRUE_MESSAGE(now.tasks <= before->tasks, "a task was left behind");
    TEST_ASSERT_TRUE_MESSAGE(now.queues <= before->queues, "a queue was left behind");
    TEST_ASSERT_TRUE_MESSAGE(now.free_pages >= before->free_pages,
                             "pages were left behind");
}

static int ipc_run(uint32_t server_cpu, uint32_t bytes,
                   enum bench_user_ipc_mode mode, uint32_t trips,
                   uint32_t timeout_ms, struct bench_user_ipc_result *r)
{
    return bench_user_ipc_run(bench_cpu(), server_cpu, bytes, mode, trips,
                              timeout_ms, r);
}

static int ipc_run_with_fault(uint32_t fault, enum bench_user_ipc_mode mode,
                              uint32_t timeout_ms, struct bench_user_ipc_result *r)
{
    bench_user_test_faults = fault;
    bench_user_test_killed = 0;
    int rc = ipc_run(bench_cpu(), 64, mode, 20, timeout_ms, r);
    bench_user_test_faults = 0;
    return rc;
}

static int64_t dispatch_here(uint64_t nr)
{
    static uint64_t words[2];
    struct trap_frame f;
    memset(&f, 0, sizeof(f));
    f.x8 = nr;
    f.x0 = UB_H_STREAM;
    f.x1 = (uint64_t)(uintptr_t)words;
    f.x2 = 8;
    syscall_dispatch(&f);
    return (int64_t)f.x0;
}

/* This task is no bench task: nothing that has an effect answers it. */
static void check_refuses_this_task(void)
{
    static const uint64_t nrs[] = {
        SYS_UB_MARK, SYS_UB_DONE,
        SYS_UB_PROBE, SYS_UB_PLANNED, SYS_UB_CALL, SYS_UB_REPLY_WAIT,
        SYS_UB_RECEIVE, SYS_UB_REPLY,
    };
    for (uint32_t i = 0; i < sizeof(nrs) / sizeof(nrs[0]); i++) {
        const int64_t r = dispatch_here(nrs[i]);
        TEST_ASSERT_EQUAL_INT64(UB_E_CALLER, r);
    }
}

/* ---- Before any run ---- */

/* The suite's first test, and it starts no run itself, so in the suite and
 * filtered on its own it makes calls that no run has prepared. The vectors'
 * history loop counts down from the number of rounds: from 0 it would run
 * 2^64 times, so the number every EL0 entry uses is checked here. The
 * numbers of the calls that were removed are not answered. */
static void test_ubench_hardened_call_before_any_run(void)
{
    if (bench_user_runs_started() != 0) {
        uart_printf("[ubench] a run was made before this test (a rerun?)\n");
    }
    const uint32_t rounds = bench_user_history_rounds();
    TEST_ASSERT_TRUE_MESSAGE(rounds == 24u || rounds == 32u,
                             "an entry from EL0 would not end: wrong number of rounds");
    TEST_ASSERT_EQUAL_INT64(0, dispatch_here(SYS_UB_NULL));
    TEST_ASSERT_EQUAL_INT64(-1, dispatch_here(SYS_UB_BASE + 3));
    TEST_ASSERT_EQUAL_INT64(-1, dispatch_here(SYS_UB_BASE + 4));
    TEST_ASSERT_EQUAL_INT64(-1, dispatch_here(SYS_UB_BASE + 6));
    check_refuses_this_task();
}

/* ---- Runs that must succeed ---- */

/* Both levels are read under the same ID register field. QEMU's Cortex-A76
 * has PSTATE.SSBS, and SLM-OS leaves SCTLR.DSSBS and an EL0 task's SPSR
 * clear. On a board the value is reported, not checked. */
static void check_ssb(enum bench_user_ssb kernel, enum bench_user_ssb el0)
{
    TEST_ASSERT_EQUAL_UINT32(kernel == BENCH_USER_SSB_UNKNOWN,
                             el0 == BENCH_USER_SSB_UNKNOWN);
#if !defined(PLATFORM_JETSON_ORIN_NANO) && !defined(PLATFORM_RASPI5)
    TEST_ASSERT_EQUAL_UINT32(BENCH_USER_SSB_OFF, kernel);
    TEST_ASSERT_EQUAL_UINT32(BENCH_USER_SSB_OFF, el0);
#endif
}

/* ---- What the last run did ----
 *
 * Read from what test kernels record while a run goes on (bench_user.h), and
 * compared with numbers written out here. The figures are worked out again
 * from the time stamps, by other code than the bench's. */

struct figures {
    uint64_t total_ns;                      /* converted as a whole */
    uint64_t min_ns, p50_ns, p99_ns, max_ns;    /* of the samples */
    uint64_t stamp_ns;                      /* median empty batch */
};

static uint64_t counter_hz(void)
{
    uint64_t hz;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hz));
    return hz;
}

static uint64_t ns_of(uint64_t ticks)
{
    return ticks * 1000000000u / counter_hz();      /* no overflow below 5 minutes */
}

static void sort(uint64_t *v, uint32_t n)
{
    for (uint32_t i = 1; i < n; i++) {
        for (uint32_t j = i; j > 0 && v[j - 1u] > v[j]; j--) {
            const uint64_t t = v[j];
            v[j] = v[j - 1u];
            v[j - 1u] = t;
        }
    }
}

/* Sorts the ticks. Percentile p is sample n * p / 100, counted from 0. */
static void figures_from(uint64_t *ticks, uint32_t n, struct figures *f)
{
    uint64_t total = 0;
    for (uint32_t i = 0; i < n; i++) {
        total += ticks[i];
    }
    sort(ticks, n);
    f->total_ns = ns_of(total);
    f->min_ns = ns_of(ticks[0]);
    f->p50_ns = ns_of(ticks[n / 2u]);
    f->p99_ns = ns_of(ticks[n * 99u / 100u]);
    f->max_ns = ns_of(ticks[n - 1u]);
}

static void check_stamp(const struct bench_user_stamp *s, uint32_t what)
{
    TEST_ASSERT_EQUAL_UINT32(what, s->what);
    TEST_ASSERT_TRUE_MESSAGE(s->before <= s->taken && s->taken <= s->after,
                             "a time stamp is not the counter's value at its call");
}

struct call_count {
    uint32_t nr, want;
};

/* The task made these calls and no others, and all of them on this CPU. */
static void check_calls(uint32_t who, uint32_t cpu, const struct call_count *c,
                        uint32_t n)
{
    for (uint32_t nr = 0; nr <= SYS_UB_LIMIT; nr++) {
        uint32_t want = 0;
        for (uint32_t i = 0; i < n; i++) {
            want += c[i].nr == nr ? c[i].want : 0u;
        }
        TEST_ASSERT_EQUAL_UINT32(want, bench_user_calls_made(who, nr));
    }
    TEST_ASSERT_EQUAL_UINT32(1u << cpu, bench_user_cpus_seen(who));
}

static void check_calls_none(uint32_t who)
{
    TEST_ASSERT_EQUAL_UINT32(0, bench_user_cpus_seen(who));     /* set at every call */
}

/* Rounds of Linux's branch-history loop per entry from EL0, written out here
 * and not read from the bench. The loop is in the vectors (vectors.S);
 * test_cpu_security.c and check-ubench-code.py check that it is there. */
#if defined(PLATFORM_JETSON_ORIN_NANO)
#define ROUNDS  32u     /* Cortex-A78AE */
#else
#define ROUNDS  24u     /* Cortex-A76: the Pi 5 and QEMU */
#endif

/* Bytes that went through copy_from_user() and copy_to_user(). */
static void check_work(uint64_t lookups, uint64_t copied_in, uint64_t copied_out)
{
    const struct bench_user_work w = bench_user_work_done();
    TEST_ASSERT_EQUAL_UINT64(lookups, w.lookups);
    TEST_ASSERT_EQUAL_UINT64(copied_in, w.copied_in);
    TEST_ASSERT_EQUAL_UINT64(copied_out, w.copied_out);
}

/* The stamps of an IPC run, and the figures they give. A trip is timed from
 * one `call` to the next, from the 33rd on. In between lie that `call` and the
 * server's calls: one, or `reply` and `receive`, of which the last may come
 * just before or just after the client's next `call`. */
static void check_trip_stamps(uint32_t call_nr, bool separate, uint32_t trips,
                              struct figures *f)
{
    static uint64_t ticks[200];
    uint32_t n;
    const struct bench_user_stamp *s = bench_user_stamps(&n);
    TEST_ASSERT_TRUE(trips != 0 && trips <= 200u);
    TEST_ASSERT_EQUAL_UINT32(32u + trips + 1u, n);
    for (uint32_t i = 0; i < n; i++) {
        check_stamp(&s[i], call_nr);
    }
    for (uint32_t i = 0; i < trips; i++) {
        const struct bench_user_stamp *from = &s[32u + i];
        const uint32_t calls = from[1].calls - from[0].calls;
        TEST_ASSERT_TRUE_MESSAGE(from[0].after <= from[1].before, "stamps out of order");
        TEST_ASSERT_TRUE_MESSAGE(separate ? calls >= 2u && calls <= 4u : calls == 2u,
                                 "wrong number of calls in a timed round trip");
        ticks[i] = from[1].taken - from[0].taken;
    }
    const uint32_t all = s[32u + trips].calls - s[32].calls;
    TEST_ASSERT_TRUE_MESSAGE(separate ? all + 1u >= 3u * trips && all <= 3u * trips + 1u
                                      : all == 2u * trips,
                             "wrong number of calls in the timed round trips");
    figures_from(ticks, trips, f);
}

/* The last run made this many timed round trips, and 33 others. Each takes
 * one `call` and the server's one or two; the server's last wait ends the
 * run. Every trip copies the payload in twice (request, reply) and out twice. */
static void check_ipc_run(enum bench_user_ipc_mode mode, uint32_t bytes,
                          uint32_t client, uint32_t server, uint32_t timed,
                          struct figures *f)
{
    const uint32_t trips = 32u + timed + 1u;
    const uint64_t copied = 2ull * trips * bytes;
    const struct call_count c[] = {
        { SYS_UB_CALL, trips },
        { SYS_UB_DONE, 1 },
    };
    const struct call_count s[] = {
        { SYS_UB_DONE, 1 },
        { mode == BENCH_USER_IPC_SEPARATE ? SYS_UB_RECEIVE : SYS_UB_REPLY_WAIT,
          trips + 1u },
        { SYS_UB_REPLY, trips },
    };
    check_calls(0, client, c, 2);
    check_calls(1, server, s, mode == BENCH_USER_IPC_SEPARATE ? 3 : 2);
    const uint32_t calls = (mode == BENCH_USER_IPC_SEPARATE ? 3u : 2u) * trips + 1u;
    check_work(calls, copied, copied);
    check_trip_stamps(c[0].nr, mode == BENCH_USER_IPC_SEPARATE, timed, f);
}

/* What each line of `ubench syscall` stands for. Written out here: the
 * bench's own table is what is checked. */
static const struct {
    uint32_t nr;
    uint32_t hardened;  /* 1: a planned call (handle, checked copy) */
    uint32_t bytes;     /* copied in, after a handle lookup */
    const char *line;   /* how its line begins */
} sys_want[] = {
    [BENCH_USER_NULL]        = { SYS_UB_NULL,     0, 0,
                                 "  null                      mean " },
    [BENCH_USER_PLANNED_16]  = { SYS_UB_PLANNED,  1, 16,
                                 "  + handle, 16 bytes in     mean " },
    [BENCH_USER_PLANNED_256] = { SYS_UB_PLANNED,  1, 256,
                                 "  + handle, 256 bytes in    mean " },
    [BENCH_USER_YIELD]       = { SYS_YIELD,       0, 0,
                                 "  SYS_YIELD, none ready     mean " },
};
_Static_assert(sizeof(sys_want) / sizeof(sys_want[0]) == BENCH_USER_VARIANTS,
               "a variant without an expectation");

/* The stamps of a system-call run, and the figures they give: 16 pairs with
 * nothing between them, then the timed batches with every call between. */
static void check_batch_stamps(uint32_t calls, uint32_t batches, struct figures *f)
{
    static uint64_t ticks[200], empty[16];
    uint32_t n;
    const struct bench_user_stamp *s = bench_user_stamps(&n);
    TEST_ASSERT_TRUE(batches != 0 && batches <= 200u);
    TEST_ASSERT_EQUAL_UINT32(2u * (16u + batches), n);
    for (uint32_t b = 0; b < 16u + batches; b++) {
        const struct bench_user_stamp *begin = &s[2u * b], *end = begin + 1;
        const uint64_t t = end->taken - begin->taken;
        check_stamp(begin, UB_MARK_BEGIN);
        check_stamp(end, b < 16u ? UB_MARK_END_EMPTY : UB_MARK_END);
        TEST_ASSERT_TRUE_MESSAGE(begin->after <= end->before, "stamps out of order");
        TEST_ASSERT_EQUAL_UINT32(b < 16u ? 0u : calls, end->calls - begin->calls);
        if (b < 16u) {
            empty[b] = t;
        } else {
            ticks[b - 16u] = t;
        }
    }
    figures_from(ticks, batches, f);
    sort(empty, 16);
    f->stamp_ns = ns_of(empty[8]);
}

/* The last run made this variant's calls, each with all its steps, and no
 * other call than the time stamps and the one that ends it. */
static void check_syscall_run(uint32_t v, uint32_t cpu, uint32_t calls,
                              uint32_t batches, struct figures *f)
{
    const uint32_t made = calls * batches;
    const struct call_count c[] = {
        { sys_want[v].nr, made },
        { SYS_UB_MARK, 2u * (16u + batches) },
        { SYS_UB_DONE, 1 },
    };
    check_calls(0, cpu, c, 3);
    check_calls_none(1);
    check_work(sys_want[v].bytes ? made : 0u, (uint64_t)sys_want[v].bytes * made, 0);
    /* Every word, not only the two that the program itself checks. */
    TEST_ASSERT_EQUAL_UINT64((uint64_t)sys_want[v].bytes / 8u * made,
                             bench_user_work_done().planned_right);
    if (v == BENCH_USER_YIELD) {    /* its line says "none ready" */
        TEST_ASSERT_TRUE_MESSAGE(bench_user_switches_seen(0) < made / 4u,
                                 "SYS_YIELD switched to another task");
    }
    check_batch_stamps(calls, batches, f);
}

/* The result agrees with the figures worked out from the stamps. */
static void check_stats(const struct figures *f, uint64_t total_ns,
                        const struct bench_lat_stats *lat)
{
    TEST_ASSERT_EQUAL_UINT64(f->total_ns, total_ns);
    TEST_ASSERT_EQUAL_UINT64(f->min_ns, lat->min_ns);
    TEST_ASSERT_EQUAL_UINT64(f->p50_ns, lat->p50_ns);
    TEST_ASSERT_EQUAL_UINT64(f->p99_ns, lat->p99_ns);
    TEST_ASSERT_EQUAL_UINT64(f->max_ns, lat->max_ns);
}

static void test_ubench_syscall_makes_every_call(void)
{
    const uint32_t calls = 50, batches = 10;
    for (uint32_t v = 0; v < BENCH_USER_VARIANTS; v++) {
        struct bench_user_sys_result r;
        int rc = bench_user_syscall_run(bench_cpu(), (enum bench_user_variant)v,
                                        calls, batches, TIMEOUT_MS, &r);
        TEST_ASSERT_EQUAL_INT(BENCH_OK, rc);
        TEST_ASSERT_EQUAL_UINT32(batches, r.batches);
        TEST_ASSERT_EQUAL_UINT32(batches, r.batch.n);
        TEST_ASSERT_EQUAL_UINT64(500u, r.calls_made);
        /* The bench handlers count; SYS_YIELD's real handler does not. */
        TEST_ASSERT_EQUAL_UINT64(v == BENCH_USER_YIELD ? 0u : 500u, r.calls_seen);
        TEST_ASSERT_EQUAL_UINT64(0u, r.bad_returns);
        TEST_ASSERT_EQUAL_UINT32(0u, r.wrong_cpu);
        check_ssb(r.ssb_kernel, r.ssb_el0);
        TEST_ASSERT_EQUAL_UINT32(ROUNDS, r.bhb_rounds);     /* as printed */
        struct figures f = {0};
        check_syscall_run(v, bench_cpu(), calls, batches, &f);
        check_stats(&f, r.total_ns, &r.batch);
        TEST_ASSERT_EQUAL_UINT64(f.total_ns * 10u / 500u, r.mean_ns_x10);
        TEST_ASSERT_EQUAL_UINT64(f.stamp_ns, r.stamp_ns);
        TEST_ASSERT_TRUE(r.mean_ns_x10 > 0);
    }
}

static void check_ipc(uint32_t server_cpu)
{
    static const uint32_t sizes[] = { 8, 64, 256 };
    const uint32_t trips = 40, calls = UB_WARMUP_TRIPS + 40u + 1u;
    const uint32_t modes = BENCH_USER_IPC_MODES;
    for (uint32_t i = 0; i < modes * sizeof(sizes) / sizeof(sizes[0]); i++) {
        const enum bench_user_ipc_mode mode = (enum bench_user_ipc_mode)(i % modes);
        struct bench_user_ipc_result r;
        int rc = ipc_run(server_cpu, sizes[i / modes], mode, trips, TIMEOUT_MS, &r);
        TEST_ASSERT_EQUAL_INT(BENCH_OK, rc);
        TEST_ASSERT_EQUAL_UINT32(ROUNDS, r.bhb_rounds);
        TEST_ASSERT_EQUAL_UINT32(0, r.wrong_cpu[0] + r.wrong_cpu[1]);
        check_ssb(r.ssb_kernel[0], r.ssb_el0[0]);
        check_ssb(r.ssb_kernel[1], r.ssb_el0[1]);
        TEST_ASSERT_EQUAL_UINT32(trips, r.round_trips);
        TEST_ASSERT_EQUAL_UINT32(trips, r.lat.n);
        TEST_ASSERT_EQUAL_UINT32(calls, r.requests);
        TEST_ASSERT_EQUAL_UINT32(calls, r.server_received);
        TEST_ASSERT_EQUAL_INT64(0, r.status[0]);
        TEST_ASSERT_EQUAL_INT64(0, r.status[1]);
        struct figures f = {0};
        check_ipc_run(mode, sizes[i / modes], bench_cpu(), server_cpu, 40, &f);
        check_stats(&f, r.total_ns, &r.lat);
        TEST_ASSERT_EQUAL_UINT64(f.total_ns * 10u / 40u, r.mean_ns_x10);
        TEST_ASSERT_TRUE(r.mean_ns_x10 > 0);
        if (server_cpu == bench_cpu()) {
            TEST_ASSERT_TRUE_MESSAGE(r.switches[0] >= calls && r.switches[1] >= calls,
                                     "the two tasks did not take turns");
        }
    }
}

static void test_ubench_ipc_same_cpu(void)
{
    check_ipc(bench_cpu());
}

static void test_ubench_ipc_cross_cpu(void)
{
    if (cpu_count < 3) {
        TEST_IGNORE_MESSAGE("needs 3 CPUs");
    }
    check_ipc(2);
}

static void test_ubench_rejects_bad_args(void)
{
    struct bench_user_sys_result s;
    struct bench_user_ipc_result r;
    const enum bench_user_variant v = BENCH_USER_NULL;
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_ARG, bench_user_syscall_run(cpu_count, v, 1, 1, 100, &s));
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_ARG, bench_user_syscall_run(0, BENCH_USER_VARIANTS, 1, 1, 100, &s));
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_ARG, bench_user_syscall_run(0, v, 0, 1, 100, &s));
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_ARG, bench_user_syscall_run(0, v, BENCH_USER_MAX_CALLS + 1u, 1, 100, &s));
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_ARG, bench_user_syscall_run(0, v, 1, BENCH_USER_MAX_BATCHES + 1u, 100, &s));
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_ARG, bench_user_syscall_run(0, v, 1, 1, 100, NULL));
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_ARG, bench_user_ipc_run(cpu_count, 0, 8, PLANNED, 1, 100, &r));
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_ARG, bench_user_ipc_run(0, cpu_count, 8, PLANNED, 1, 100, &r));
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_ARG, bench_user_ipc_run(0, 0, 0, PLANNED, 1, 100, &r));
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_ARG, bench_user_ipc_run(0, 0, 12, PLANNED, 1, 100, &r));
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_ARG, bench_user_ipc_run(0, 0, UB_MSG_MAX + 8u, PLANNED, 1, 100, &r));
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_ARG, bench_user_ipc_run(0, 0, 8, PLANNED, 0, 100, &r));
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_ARG, bench_user_ipc_run(0, 0, 8, PLANNED, BENCH_MAX_SAMPLES + 1u, 100, &r));
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_ARG, bench_user_ipc_run(0, 0, 8, BENCH_USER_IPC_MODES, 1, 100, &r));
    TEST_ASSERT_FALSE(bench_user_active());

    /* A CPU that is not running (#1692): refused at once, not after the
     * timeout, and usable again when it runs. */
    const uint32_t off = cpu_last_online();
    if (off == 0) {
        return;
    }
    smp_set_cpu_online(off, false);
    int sys = bench_user_syscall_run(off, v, 1, 1, 100, &s);
    int client = bench_user_ipc_run(off, 0, 8, PLANNED, 1, 100, &r);
    int server = bench_user_ipc_run(0, off, 8, PLANNED, 1, 100, &r);
    smp_set_cpu_online(off, true);
    int again = bench_user_syscall_run(off, v, 1, 1, 5000, &s);
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_OFFLINE, sys);
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_OFFLINE, client);
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_OFFLINE, server);
    TEST_ASSERT_EQUAL_INT(BENCH_OK, again);
    TEST_ASSERT_FALSE(bench_user_active());
}

/* ---- Refusals ---- */

/* Each call is made at EL0 by a bench task whose other arguments are right,
 * so the code names the one thing that is wrong. */
static void test_ubench_calls_refuse_bad_arguments(void)
{
    static uint64_t kernel_words[2] = { 0x1111, 0x2222 };
    const uint64_t ok = USER_STACK_PAGE_VA;     /* mapped, below the frames */
    const uint64_t kva = (uint64_t)(uintptr_t)kernel_words;
    const uint64_t end = USER_VA_LIMIT;
    /* The stack is one page, the highest mapping of a bench task: the page
     * after it is not mapped, and neither is anything 1 GB further up. */
    const uint64_t ok_end = USER_STACK_PAGE_VA + 4096u;
    const uint64_t unmapped = USER_VA_BASE + (128ull << 30);
    const uint32_t gen = UB_HANDLE_GEN;
    const struct {
        uint64_t nr, a0, a1, a2, a3, a4;
        int64_t want;
        const char *what;
    } c[] = {
        { SYS_UB_PLANNED, UB_H_STREAM, ok, 16, 0, 0, 0, "valid 16-byte call" },
        { SYS_UB_PLANNED, UB_H_STREAM, ok, 256, 0, 0, 0, "valid 256-byte call" },
        { SYS_UB_PLANNED, UB_HANDLE(UB_HANDLES, gen), ok, 16, 0, 0, UB_E_HANDLE, "handle past the table" },
        { SYS_UB_PLANNED, UINT64_MAX, ok, 16, 0, 0, UB_E_HANDLE, "handle -1" },
        { SYS_UB_PLANNED, UB_HANDLE(1, gen - 1), ok, 16, 0, 0, UB_E_STALE, "stale handle" },
        { SYS_UB_PLANNED, UB_HANDLE(1, gen + 1), ok, 16, 0, 0, UB_E_STALE, "handle not given yet" },
        { SYS_UB_CALL, UB_HANDLE(2, gen - 1), ok, 8, ok, 8, UB_E_STALE, "call: stale handle" },
        { SYS_UB_PLANNED, 0, ok, 16, 0, 0, UB_E_HANDLE, "empty handle" },
        { SYS_UB_PLANNED, UB_H_CLIENT, ok, 16, 0, 0, UB_E_TYPE, "channel as a stream" },
        { SYS_UB_PLANNED, UB_H_READONLY, ok, 16, 0, 0, UB_E_RIGHT, "no write right" },
        { SYS_UB_PLANNED, UB_H_STREAM, ok, 0, 0, 0, UB_E_SIZE, "length 0" },
        { SYS_UB_PLANNED, UB_H_STREAM, ok, 264, 0, 0, UB_E_SIZE, "length over the limit" },
        { SYS_UB_PLANNED, UB_H_STREAM, ok, (1ull << 32) + 16, 0, 0, UB_E_SIZE, "length above 32 bits" },
        { SYS_UB_PLANNED, UB_H_STREAM, kva, 16, 0, 0, UB_E_PTR, "kernel pointer" },
        { SYS_UB_PLANNED, UB_H_STREAM, 0, 16, 0, 0, UB_E_PTR, "NULL" },
        { SYS_UB_PLANNED, UB_H_STREAM, USER_VA_BASE - 8, 16, 0, 0, UB_E_PTR, "straddles the start" },
        { SYS_UB_PLANNED, UB_H_STREAM, end - 8, 16, 0, 0, UB_E_PTR, "straddles the end" },
        { SYS_UB_PLANNED, UB_H_STREAM, end, 16, 0, 0, UB_E_PTR, "at the end" },
        { SYS_UB_PLANNED, UB_H_STREAM, UINT64_MAX - 7, 16, 0, 0, UB_E_PTR, "wraps around" },
        { SYS_UB_CALL, UB_HANDLE(UB_HANDLES, gen), ok, 8, ok, 8, UB_E_HANDLE, "call: handle past the table" },
        { SYS_UB_CALL, UB_H_STREAM, ok, 8, ok, 8, UB_E_TYPE, "call: stream as a channel" },
        { SYS_UB_CALL, UB_H_CLIENT, ok, 264, ok, 8, UB_E_SIZE, "call: length over the limit" },
        { SYS_UB_CALL, UB_H_CLIENT, kva, 8, ok, 8, UB_E_PTR, "call: kernel request" },
        { SYS_UB_CALL, UB_H_CLIENT, ok, 8, kva, 8, UB_E_PTR, "call: kernel reply buffer" },
        { SYS_UB_CALL, UB_H_CLIENT, ok, 8, end - 8, 16, UB_E_PTR, "call: reply straddles the end" },
        { SYS_UB_REPLY_WAIT, UB_H_CLIENT, ok, 8, ok, 8, UB_E_RIGHT, "reply_wait: no receive right" },
        { SYS_UB_REPLY_WAIT, UB_H_SERVER, ok, 8, ok, 8, UB_E_HANDLE, "reply_wait: the server's handle" },
        { SYS_UB_REPLY_WAIT, UB_H_PROBE, ok, 8, kva, 8, UB_E_PTR, "reply_wait: kernel buffer" },
        { SYS_UB_REPLY, UB_H_PROBE, ok, 8, 0, 0, 0, "reply: valid" },
        { SYS_UB_REPLY, UB_H_CLIENT, ok, 8, 0, 0, UB_E_RIGHT, "reply: no receive right" },
        { SYS_UB_REPLY, UB_H_STREAM, ok, 8, 0, 0, UB_E_TYPE, "reply: stream as a channel" },
        { SYS_UB_REPLY, UB_HANDLE(5, gen - 1), ok, 8, 0, 0, UB_E_STALE, "reply: stale handle" },
        { SYS_UB_REPLY, UB_H_PROBE, ok, 0, 0, 0, UB_E_SIZE, "reply: length 0" },
        { SYS_UB_REPLY, UB_H_PROBE, ok, 264, 0, 0, UB_E_SIZE, "reply: length over the limit" },
        { SYS_UB_REPLY, UB_H_PROBE, kva, 8, 0, 0, UB_E_PTR, "reply: kernel pointer" },
        { SYS_UB_REPLY, UB_H_PROBE, end - 8, 16, 0, 0, UB_E_PTR, "reply: straddles the end" },
        { SYS_UB_RECEIVE, UB_H_CLIENT, ok, 8, 0, 0, UB_E_RIGHT, "receive: no receive right" },
        { SYS_UB_RECEIVE, UB_H_STREAM, ok, 8, 0, 0, UB_E_TYPE, "receive: stream as a channel" },
        { SYS_UB_RECEIVE, UB_HANDLE(5, gen - 1), ok, 8, 0, 0, UB_E_STALE, "receive: stale handle" },
        { SYS_UB_RECEIVE, UB_H_PROBE, kva, 8, 0, 0, UB_E_PTR, "receive: kernel buffer" },
        { SYS_UB_RECEIVE, UB_H_PROBE, end - 8, 16, 0, 0, UB_E_PTR, "receive: straddles the end" },
        /* Inside the window, so only the copy itself can refuse them: the
         * fault fixup of copy_from_user() and copy_to_user() (uaccess.h). */
        { SYS_UB_PLANNED, UB_H_STREAM, unmapped, 16, 0, 0, UB_E_PTR, "unmapped page" },
        { SYS_UB_PLANNED, UB_H_STREAM, ok_end - 8, 16, 0, 0, UB_E_PTR, "runs off the mapped page" },
        { SYS_UB_REPLY, UB_H_PROBE, unmapped, 8, 0, 0, UB_E_PTR, "reply: unmapped page" },
        { SYS_UB_CALL, UB_H_CLIENT, unmapped, 8, ok, 8, UB_E_PTR, "call: unmapped request" },
    };
    enum { N = sizeof(c) / sizeof(c[0]) };
    static struct bench_user_probe p[N];
    for (uint32_t i = 0; i < N; i++) {
        p[i] = (struct bench_user_probe){
            .nr = c[i].nr, .arg = { c[i].a0, c[i].a1, c[i].a2, c[i].a3, c[i].a4 },
            .ret = INT64_MIN };
    }
    const int rc = bench_user_probe_run(p, N, TIMEOUT_MS);
    for (uint32_t i = 0; i < N; i++) {
        if (p[i].ret != c[i].want) {    /* INT64_MIN: the call never returned */
            uart_printf("[ubench] %s: %ld, expected %ld\n", c[i].what,
                        (long)p[i].ret, (long)c[i].want);
        }
    }
    TEST_ASSERT_EQUAL_INT(BENCH_OK, rc);
    for (uint32_t i = 0; i < N; i++) {
        TEST_ASSERT_EQUAL_INT64(c[i].want, p[i].ret);
    }
}

static void test_ubench_calls_refuse_other_tasks(void)
{
    check_refuses_this_task();
    /* The numbers around the range are still invalid system calls. */
    TEST_ASSERT_EQUAL_INT64(-1, dispatch_here(SYS_UB_BASE - 1));
    TEST_ASSERT_EQUAL_INT64(-1, dispatch_here(SYS_UB_LIMIT));
    TEST_ASSERT_EQUAL_INT64(-1, dispatch_here(SYS_MAX));
}

/* ---- Runs that must fail ---- */

/* One of 15 calls returns a wrong value. */
static void check_wrong_result_is_an_error(void)
{
    struct bench_user_sys_result s;
    bench_user_test_faults = BENCH_USER_T_BAD_REQUEST;
    const int rc = bench_user_syscall_run(bench_cpu(), BENCH_USER_PLANNED_256, 5, 3,
                                          TIMEOUT_MS, &s);
    bench_user_test_faults = 0;
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_SHORT, rc);
    TEST_ASSERT_EQUAL_UINT64(1, s.bad_returns);
}

static void test_ubench_changed_payload_is_an_error(void)
{
    check_wrong_result_is_an_error();
    struct bench_user_ipc_result r;
    for (uint32_t m = 0; m < BENCH_USER_IPC_MODES; m++) {
        const enum bench_user_ipc_mode mode = (enum bench_user_ipc_mode)m;
        int rc = ipc_run_with_fault(BENCH_USER_T_BAD_REQUEST, mode, TIMEOUT_MS, &r);
        TEST_ASSERT_EQUAL_INT(BENCH_ERR_SHORT, rc);
        TEST_ASSERT_EQUAL_INT64(UB_E_PAYLOAD, r.status[1]);
        rc = ipc_run_with_fault(BENCH_USER_T_BAD_REPLY, mode, TIMEOUT_MS, &r);
        TEST_ASSERT_EQUAL_INT(BENCH_ERR_SHORT, rc);
        TEST_ASSERT_EQUAL_INT64(UB_E_PAYLOAD, r.status[0]);
    }
}

/* Both tasks blocked for good: a timed-out run wakes them, or ends them. */
static void test_ubench_timeout_ends_both_tasks(void)
{
    struct bench_user_ipc_result r;
    struct bench_user_sys_result s;
    struct usage before = usage_now();

    int rc = ipc_run_with_fault(BENCH_USER_T_DROP_REPLY, PLANNED, 100, &r);
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_TIMEOUT, rc);
    TEST_ASSERT_EQUAL_UINT32(1, r.requests);
    TEST_ASSERT_EQUAL_UINT32(0, bench_user_test_killed);
    check_nothing_left(&before);

    rc = ipc_run_with_fault(BENCH_USER_T_DROP_REPLY | BENCH_USER_T_NO_STOP, PLANNED,
                            100, &r);
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_TIMEOUT, rc);
    TEST_ASSERT_EQUAL_UINT32(2, bench_user_test_killed);
    check_nothing_left(&before);

    /* A task that is running, not blocked. */
    rc = bench_user_syscall_run(bench_cpu(), BENCH_USER_PLANNED_256,
                                BENCH_USER_MAX_CALLS, BENCH_USER_MAX_BATCHES, 20, &s);
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_TIMEOUT, rc);
    check_nothing_left(&before);

    rc = ipc_run(bench_cpu(), 8, PLANNED, 5, TIMEOUT_MS, &r);
    TEST_ASSERT_EQUAL_INT(BENCH_OK, rc);
}

static volatile uint32_t busy_done;
static volatile int busy_rc;

static void busy_task(void *arg)
{
    (void)arg;
    static struct bench_user_ipc_result r;
    busy_rc = ipc_run(bench_cpu(), 8, PLANNED, 5, 500, &r);
    __atomic_store_n(&busy_done, 1, __ATOMIC_RELEASE);
}

static bool run_is_active(void *ctx)
{
    (void)ctx;
    return bench_user_active();
}

static void test_ubench_second_run_is_busy(void)
{
    struct bench_user_ipc_result r = { .bytes = 77 };
    struct bench_user_sys_result s = { .cpu = 77 };
    busy_done = 0;
    bench_user_test_faults = BENCH_USER_T_DROP_REPLY;   /* lasts its 500 ms */
    struct task *t = task_create("ubench_busy", busy_task, NULL);
    TEST_ASSERT_NOT_NULL(t);
    scheduler_add_task(t);
    long long us = test_wait_until("ubench run active", run_is_active, NULL,
                                   TEST_WAIT_S(5));
    int rc_ipc = ipc_run(bench_cpu(), 8, PLANNED, 5, 100, &r);
    int rc_sys = bench_user_syscall_run(0, BENCH_USER_NULL, 1, 1, 100, &s);
    check_refuses_this_task();      /* also while a run is active */
    long long done = test_wait_u32_nonzero("ubench busy run", &busy_done,
                                           TEST_WAIT_S(20));
    bench_user_test_faults = 0;
    TEST_ASSERT_TRUE(us >= 0);
    TEST_ASSERT_TRUE(done >= 0);
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_BUSY, rc_ipc);
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_BUSY, rc_sys);
    TEST_ASSERT_EQUAL_UINT32(77, r.bytes);      /* the active run's caller may share it */
    TEST_ASSERT_EQUAL_UINT32(77, s.cpu);
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_TIMEOUT, busy_rc);
    TEST_ASSERT_FALSE(bench_user_active());
}

static void killed_task(void *arg)
{
    (void)arg;
    static struct bench_user_ipc_result r;
    (void)ipc_run(bench_cpu(), 8, PLANNED, 5, TIMEOUT_MS, &r);
    __atomic_store_n(&busy_done, 1, __ATOMIC_RELEASE);  /* not reached */
}

/* The `kill` of a task in the middle of a run, with both its EL0 tasks
 * blocked: the run cleans up, then the task ends. */
static void test_ubench_killed_caller_cleans_up(void)
{
    struct usage before = usage_now();
    busy_done = 0;
    bench_user_test_faults = BENCH_USER_T_DROP_REPLY;
    struct task *t = task_create("ubench_killed", killed_task, NULL);
    TEST_ASSERT_NOT_NULL(t);
    const uint32_t gen = t->generation;
    scheduler_add_task(t);
    long long us = test_wait_until("ubench run active", run_is_active, NULL,
                                   TEST_WAIT_S(5));
    task_sleep_ms(20);              /* the tasks are created and blocked */
    const int rc = task_kill_deferring(t, gen);
    bench_user_test_faults = 0;
    TEST_ASSERT_TRUE(us >= 0);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, rc);
    TEST_ASSERT_EQUAL_UINT32(0, busy_done);
    TEST_ASSERT_FALSE_MESSAGE(bench_user_active(), "the killed task's run is still active");
    check_nothing_left(&before);
    struct bench_user_ipc_result r;
    const int again = ipc_run(bench_cpu(), 8, PLANNED, 5, TIMEOUT_MS, &r);
    TEST_ASSERT_EQUAL_INT(BENCH_OK, again);
}

/* More runs than there are address-space ids (VMM_USER_ASID_MAX), so a leaked
 * id fails too: no task can be created without one. */
static void test_ubench_repeated_runs_leak_nothing(void)
{
    struct bench_user_ipc_result r;
    struct bench_user_sys_result s;
    int rc = ipc_run(bench_cpu(), 8, PLANNED, 1, TIMEOUT_MS, &r);
    TEST_ASSERT_EQUAL_INT(BENCH_OK, rc);
    struct usage before = usage_now();
    const uint32_t rounds = VMM_USER_ASID_MAX / 3u + 5u;    /* 3 tasks a round */
    for (uint32_t i = 0; i < rounds; i++) {
        rc = ipc_run(bench_cpu(), 8, PLANNED, 1, TIMEOUT_MS, &r);
        TEST_ASSERT_EQUAL_INT(BENCH_OK, rc);
        rc = bench_user_syscall_run(bench_cpu(), BENCH_USER_PLANNED_16, 1, 1,
                                    TIMEOUT_MS, &s);
        TEST_ASSERT_EQUAL_INT(BENCH_OK, rc);
    }
    check_nothing_left(&before);
}

/* ---- Shell command ---- */

static int run_verb(int argc, const char *a1, const char *a2, const char *a3,
                    const char *a4)
{
    char *argv[5] = { (char *)"ubench", (char *)a1, (char *)a2, (char *)a3,
                      (char *)a4 };
    return cmd_ubench(argc, argv);
}

static void check_verb_refuses(void)
{
    TEST_ASSERT_EQUAL_INT(1, run_verb(2, "nonsense", NULL, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(1, run_verb(3, "syscall", "99", NULL, NULL));
    TEST_ASSERT_EQUAL_INT(1, run_verb(4, "syscall", "0", "0", NULL));
    TEST_ASSERT_EQUAL_INT(1, run_verb(3, "ipc", "sideways", NULL, NULL));
    TEST_ASSERT_EQUAL_INT(1, run_verb(5, "ipc", "same", "20", "0"));
    TEST_ASSERT_EQUAL_INT(1, run_verb(5, "ipc", "same", "20", "264"));
}

/* ---- What the command prints ---- */

static struct {
    char   buf[8192];
    size_t len;
    char  *next;        /* the first line not compared yet */
} out;

static int out_read(struct shell_io *io)
{
    (void)io;
    return -1;
}

static void out_write(struct shell_io *io, const char *buf, size_t len)
{
    (void)io;
    for (size_t i = 0; i < len && out.len + 1u < sizeof(out.buf); i++) {
        out.buf[out.len++] = buf[i];
    }
    out.buf[out.len] = '\0';
}

static void out_nothing(struct shell_io *io)
{
    (void)io;
}

static bool out_is_open(struct shell_io *io)
{
    (void)io;
    return true;
}

/* From here to capture_end(), what this task prints goes to `out`. */
static struct shell_session *capture_begin(void)
{
    static struct shell_io io;
    memset(&io, 0, sizeof(io));
    io.read_char = out_read;
    io.try_read_char = out_read;
    io.write = out_write;
    io.flush = out_nothing;
    io.close = out_nothing;
    io.is_open = out_is_open;
    memset(&out, 0, sizeof(out));
    out.next = out.buf;
    struct shell_session *s = shell_session_alloc();
    if (s) {
        s->io = &io;
        shell_session_bind(task_current(), s);
    }
    return s;
}

static void capture_end(struct shell_session *s)
{
    shell_session_unbind(task_current());
    s->io = NULL;
    shell_session_free(s);
}

/* The rest of the next line of `out`, without its "\r\n", if it begins with
 * `start`. Otherwise shows both and returns NULL. */
static const char *line_after(const char *start)
{
    char *line = out.next;
    char *end = line;
    while (*end != '\0' && *end != '\n') {
        end++;
    }
    if (*end == '\n' && end > line && end[-1] == '\r') {
        out.next = end + 1;
        end[-1] = '\0';
        if (strncmp(line, start, strlen(start)) == 0) {
            return line + strlen(start);
        }
    }
    uart_printf("[ubench] printed:  \"%s\"\n         expected: \"%s\"\n", line, start);
    return NULL;
}

/* The next line begins with this; *rest is what follows. */
#define EXPECT_START(rest, ...) \
    do { \
        static char want_[256]; \
        (void)uart_snprintf(want_, sizeof(want_), __VA_ARGS__); \
        (rest) = line_after(want_); \
        TEST_ASSERT_NOT_NULL(rest); \
    } while (0)

/* The next line is this. */
#define EXPECT_LINE(...) \
    do { \
        const char *rest_; \
        EXPECT_START(rest_, __VA_ARGS__); \
        TEST_ASSERT_EQUAL_STRING("", rest_); \
    } while (0)

/* The unsigned number at p, and where it ends. */
static uint64_t number_at(const char *p, const char **end)
{
    uint64_t v = 0;
    for (; *p >= '0' && *p <= '9'; p++) {
        v = v * 10u + (uint64_t)(*p - '0');
    }
    *end = p;
    return v;
}

/* The runs a command has to make, one for each line with a figure, in the
 * order of the lines. Each run is checked against its entry as it ends, and
 * leaves the figures that its line has to show. */
struct want_run {
    bool     ipc;
    uint32_t which;             /* enum bench_user_variant or bench_user_ipc_mode */
    uint32_t bytes;             /* round trips */
    uint32_t cpu, server_cpu;
    uint32_t count;             /* calls per batch, or timed round trips */
    struct figures f;
    uint32_t switched_in[2];
};

static struct {
    struct want_run run[24];
    uint32_t n;
    uint32_t made;              /* runs that have ended */
    uint32_t shown;             /* lines compared */
} verb;

static void note_run(void)
{
    TEST_ASSERT_TRUE_MESSAGE(verb.made < verb.n, "more runs than expected");
    struct want_run *w = &verb.run[verb.made++];
    w->switched_in[0] = bench_user_switches_seen(0);
    w->switched_in[1] = bench_user_switches_seen(1);
    if (w->ipc) {
        check_ipc_run((enum bench_user_ipc_mode)w->which, w->bytes, w->cpu,
                      w->server_cpu, w->count, &w->f);
    } else {
        check_syscall_run(w->which, w->cpu, w->count, 200, &w->f);
    }
}

/* A verdict is on the run just made: all its time, and all its figures. */
static void note_verdict(uint64_t total_ns, uint64_t n)
{
    TEST_ASSERT_TRUE(verb.made > 0);
    const struct want_run *w = &verb.run[verb.made - 1u];
    TEST_ASSERT_EQUAL_UINT64(w->f.total_ns, total_ns);
    TEST_ASSERT_EQUAL_UINT64(w->ipc ? w->count : w->count * 200u, n);
}

static void want_syscalls(uint32_t cpu, uint32_t calls)
{
    static const uint32_t order[] = {
        BENCH_USER_NULL, BENCH_USER_PLANNED_16,
        BENCH_USER_PLANNED_256, BENCH_USER_YIELD,
    };
    for (uint32_t i = 0; i < 4; i++) {
        verb.run[verb.n++] = (struct want_run){
            .which = order[i], .cpu = cpu, .count = calls };
    }
}

static void want_trips(uint32_t client, uint32_t server, uint32_t trips, uint32_t bytes)
{
    static const uint32_t order[] = {
        BENCH_USER_IPC_SEPARATE, BENCH_USER_IPC_COMBINED,
    };
    for (uint32_t i = 0; i < 2; i++) {
        verb.run[verb.n++] = (struct want_run){
            .ipc = true, .which = order[i], .bytes = bytes, .cpu = client,
            .server_cpu = server, .count = trips };
    }
}

/* A number of tenths as "%lu.%lu" takes it. */
#define TENTHS(x10)     (unsigned long)((x10) / 10u), (unsigned long)((x10) % 10u)

static void expect_rule(void)
{
    const char *rest;
    EXPECT_LINE("Lines marked [stop rule] decide ADR 0019's stage 1: every mean must be"
                " within its limit.");
#if defined(PLATFORM_JETSON_ORIN_NANO)
    EXPECT_START(rest, "They count only under `clocks fixed` ");
#elif defined(PLATFORM_RASPI5)
    EXPECT_START(rest, "They count at the Pi 5's idle clock, 1500 MHz");
#else
    EXPECT_START(rest, "On this platform they decide nothing");
#endif
}

/* The speed is bench_cpu_mhz()'s, which test_bench_kernel.c tests. */
static void expect_cpu(uint32_t cpu)
{
    const char *rest;
    char period[64];
    EXPECT_START(rest, "  CPU %lu runs at ", (unsigned long)cpu);
    (void)number_at(rest, &rest);
    (void)uart_snprintf(period, sizeof(period), " MHz; counter period %lu ns",
                        (unsigned long)(1000000000u / counter_hz()));
    TEST_ASSERT_EQUAL_STRING(period, rest);
}

static void expect_ssb(uint32_t cpu)
{
    const char *rest;
    EXPECT_START(rest, "  CPU %lu speculative store bypass: ", (unsigned long)cpu);
#if !defined(PLATFORM_JETSON_ORIN_NANO) && !defined(PLATFORM_RASPI5)
    TEST_ASSERT_EQUAL_STRING("off (SSBS=0) in the kernel, off (SSBS=0) at EL0", rest);
#endif
}

static void expect_verdict(const struct want_run *w, uint64_t figures, uint64_t limit)
{
    EXPECT_LINE("    [stop rule] limit %lu ns: %s", (unsigned long)limit,
                w->f.total_ns <= figures * limit ? "within" : "OVER");
}

/* ADR 0019's stop rule: 0.6 us for each of the two calls with a handle. */
static void expect_syscalls(uint32_t cpu, uint32_t calls)
{
    EXPECT_LINE("System call from EL0 and back, %lu calls per batch, 200 batches,"
                " ns per call:", (unsigned long)calls);
    expect_cpu(cpu);
    for (uint32_t i = 0; i < 4; i++) {
        const struct want_run *w = &verb.run[verb.shown++];
        const struct figures *f = &w->f;
        const uint64_t all = calls * 200u;
        EXPECT_LINE("%s%lu.%lu  min %lu.%lu  p50 %lu.%lu  p99 %lu.%lu  max %lu.%lu"
                    "  stamping +%lu.%lu  (%lu calls)", sys_want[w->which].line,
                    TENTHS(f->total_ns * 10u / all), TENTHS(f->min_ns * 10u / calls),
                    TENTHS(f->p50_ns * 10u / calls), TENTHS(f->p99_ns * 10u / calls),
                    TENTHS(f->max_ns * 10u / calls),
                    TENTHS((f->stamp_ns * 10u + calls - 1u) / calls), (unsigned long)all);
        if (i == 0) {
            EXPECT_LINE("    (history loop on entry from EL0: %lu rounds, dsb nsh, isb;"
                        " in every line)", (unsigned long)ROUNDS);
            expect_ssb(cpu);
        } else if (i == 1 || i == 2) {
            expect_verdict(w, all, 600);
        }
    }
}

/* And 4 us for a round trip on one CPU with `receive` and `reply`, at every
 * size. */
static void expect_trips(uint32_t client, uint32_t server, uint32_t trips, uint32_t lines)
{
    static const char *const how[] = {
        "receive + reply   mean ", "reply_wait        mean ",
    };
    EXPECT_LINE("Round trip between two EL0 tasks, client CPU %lu, server CPU %lu, %lu"
                " round trips, ns:", (unsigned long)client, (unsigned long)server,
                (unsigned long)trips);
    expect_cpu(client);
    if (server != client) {
        expect_cpu(server);
    }
    EXPECT_LINE("  receive + reply: the server's calls as planned, three system calls a"
                " trip.");
    EXPECT_LINE("  reply_wait: both in one, two a trip. To compare.");
    for (uint32_t i = 0; i < lines; i++) {
        const struct want_run *w = &verb.run[verb.shown++];
        const struct figures *f = &w->f;
        const char *rest;
        EXPECT_START(rest, "  %3lu bytes, %s%lu.%lu  min %lu  p50 %lu  p99 %lu  max %lu"
                     "  (n=%lu, switched in ", (unsigned long)w->bytes, how[i % 2u],
                     TENTHS(f->total_ns * 10u / trips), (unsigned long)f->min_ns,
                     (unsigned long)f->p50_ns, (unsigned long)f->p99_ns,
                     (unsigned long)f->max_ns, (unsigned long)trips);
        const uint64_t client_in = number_at(rest, &rest);
        TEST_ASSERT_EQUAL_INT('/', *rest);
        const uint64_t server_in = number_at(rest + 1, &rest);
        TEST_ASSERT_EQUAL_STRING(")", rest);
        /* One more if the task lost the CPU inside its last call. */
        TEST_ASSERT_TRUE(client_in - w->switched_in[0] <= 1u);
        TEST_ASSERT_TRUE(server_in - w->switched_in[1] <= 1u);
        if (server == client) {
            TEST_ASSERT_TRUE(client_in >= 32u + trips + 1u);
            TEST_ASSERT_TRUE(server_in >= 32u + trips + 1u);
            if (i % 2u == 0) {
                expect_verdict(w, trips, 4000);
            }
        }
    }
    expect_ssb(client);
    if (server != client) {
        expect_ssb(server);
    }
}

/* Runs the command, which has to make exactly the runs in `verb`. */
static void run_wanted(int argc, const char *a1, const char *a2, const char *a3,
                       const char *a4)
{
    struct shell_session *s = capture_begin();
    TEST_ASSERT_NOT_NULL(s);
    bench_user_test_run_done = note_run;
    bench_user_test_on_verdict = note_verdict;
    const int rc = run_verb(argc, a1, a2, a3, a4);
    bench_user_test_run_done = NULL;
    bench_user_test_on_verdict = NULL;
    capture_end(s);
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_UINT32(verb.n, verb.made);
}

static void expect_end(void)
{
    TEST_ASSERT_EQUAL_STRING("", out.next);
    TEST_ASSERT_EQUAL_UINT32(verb.n, verb.shown);
}

/* Every line of `ubench`, against what the run under it did. */
static void test_ubench_prints_what_ran(void)
{
    if (cpu_count < 3) {
        TEST_IGNORE_MESSAGE("needs 3 CPUs");
    }
    static const uint32_t sizes[] = { 8, 64, 256 };
    memset(&verb, 0, sizeof(verb));
    want_syscalls(1, 150);
    for (uint32_t i = 0; i < 3; i++) {
        want_trips(1, 1, 150, sizes[i]);
    }
    for (uint32_t i = 0; i < 3; i++) {
        want_trips(1, 2, 150, sizes[i]);
    }
    bench_user_test_default = 150;
    run_wanted(1, NULL, NULL, NULL, NULL);
    bench_user_test_default = 0;
    expect_rule();
    expect_syscalls(1, 150);
    expect_trips(1, 1, 150, 6);
    expect_trips(1, 2, 150, 6);
    expect_end();
}

static void test_ubench_arguments_choose_what_runs(void)
{
    check_verb_refuses();

    memset(&verb, 0, sizeof(verb));
    want_syscalls(0, 20);
    run_wanted(4, "syscall", "0", "20", NULL);
    expect_rule();
    expect_syscalls(0, 20);
    expect_end();

    memset(&verb, 0, sizeof(verb));
    want_trips(bench_cpu(), bench_cpu(), 30, 40);
    run_wanted(5, "ipc", "same", "30", "40");
    expect_rule();
    expect_trips(bench_cpu(), bench_cpu(), 30, 2);
    expect_end();

    if (cpu_count > 2) {
        memset(&verb, 0, sizeof(verb));
        want_trips(1, 2, 30, 256);
        run_wanted(5, "ipc", "cross", "30", "256");
        expect_trips(1, 2, 30, 2);
        expect_end();
    }
}

/* A run that failed prints why, and neither a figure nor a verdict. */
static void check_failures_print_no_figure(void)
{
    static const char why[] = "FAILED: a task did not run on its stated CPU";
    static const char *const how[] = {
        "receive + reply   ", "reply_wait        ",
    };
    const uint32_t cpu = bench_cpu();
    const char *rest;
    struct shell_session *s = capture_begin();
    TEST_ASSERT_NOT_NULL(s);
    bench_user_test_faults = BENCH_USER_T_WRONG_CPU;
    const int rc_calls = run_verb(4, "syscall", "0", "20", NULL);
    const int rc_trips = run_verb(5, "ipc", "same", "20", "64");
    bench_user_test_faults = 0;
    capture_end(s);
    TEST_ASSERT_EQUAL_INT(1, rc_calls);
    TEST_ASSERT_EQUAL_INT(1, rc_trips);

    expect_rule();
    EXPECT_START(rest, "System call from EL0 and back, 20 calls per batch");
    expect_cpu(0);
    for (uint32_t v = 0; v < BENCH_USER_VARIANTS; v++) {
        EXPECT_LINE("%.28s%s", sys_want[v].line, why);
    }
    expect_rule();
    EXPECT_START(rest, "Round trip between two EL0 tasks, client CPU ");
    expect_cpu(cpu);
    EXPECT_START(rest, "  receive + reply: ");
    EXPECT_START(rest, "  reply_wait: ");
    for (uint32_t m = 0; m < BENCH_USER_IPC_MODES; m++) {
        EXPECT_LINE("   64 bytes, %s%s", how[m], why);
        EXPECT_START(rest, "    requests 53, received 53, switched in ");
    }
    expect_ssb(cpu);
    TEST_ASSERT_EQUAL_STRING("", out.next);
}

/* A CPU that is not running (#1692): the reason on every line, and nothing
 * that only a run could have told. */
static void check_offline_prints_why(void)
{
    static const char why[] = "FAILED: CPU is not running";
    const char *rest;
    struct shell_session *s = capture_begin();
    TEST_ASSERT_NOT_NULL(s);
    smp_set_cpu_online(1, false);
    const int rc_calls = run_verb(4, "syscall", "1", "20", NULL);
    const int rc_trips = run_verb(5, "ipc", "same", "20", "64");
    smp_set_cpu_online(1, true);
    capture_end(s);
    TEST_ASSERT_EQUAL_INT(1, rc_calls);
    TEST_ASSERT_EQUAL_INT(1, rc_trips);

    expect_rule();
    EXPECT_START(rest, "System call from EL0 and back, 20 calls per batch");
    EXPECT_START(rest, "  CPU 1 runs at 0 MHz");
    for (uint32_t v = 0; v < BENCH_USER_VARIANTS; v++) {
        EXPECT_LINE("%.28s%s", sys_want[v].line, why);
    }
    expect_rule();
    EXPECT_START(rest, "Round trip between two EL0 tasks, client CPU 1");
    EXPECT_START(rest, "  CPU 1 runs at 0 MHz");
    EXPECT_START(rest, "  receive + reply: ");
    EXPECT_START(rest, "  reply_wait: ");
    EXPECT_LINE("   64 bytes, receive + reply   %s", why);
    EXPECT_LINE("   64 bytes, reply_wait        %s", why);
    TEST_ASSERT_EQUAL_STRING("", out.next);
}

/* Tasks really pinned to the next CPU: a figure for the stated one is wrong. */
static void test_ubench_wrong_cpu_is_an_error(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2 CPUs");
    }
    struct bench_user_ipc_result r;
    struct bench_user_sys_result s;
    for (uint32_t m = 0; m < BENCH_USER_IPC_MODES; m++) {
        int rc = ipc_run_with_fault(BENCH_USER_T_WRONG_CPU,
                                    (enum bench_user_ipc_mode)m, TIMEOUT_MS, &r);
        TEST_ASSERT_EQUAL_INT(BENCH_USER_ERR_CPU, rc);
        /* Every call of both, the two that end them included. */
        TEST_ASSERT_TRUE(r.wrong_cpu[0] >= r.requests);
        TEST_ASSERT_TRUE(r.wrong_cpu[1] >= r.server_received);
    }
    bench_user_test_faults = BENCH_USER_T_WRONG_CPU;
    int rc = bench_user_syscall_run(bench_cpu(), BENCH_USER_NULL, 5, 3, TIMEOUT_MS, &s);
    bench_user_test_faults = 0;
    TEST_ASSERT_EQUAL_INT(BENCH_USER_ERR_CPU, rc);
    check_failures_print_no_figure();
    check_offline_prints_why();
}

/* Just below, at and just above each limit, for one figure and for the mean
 * of many: 600.000005 ns prints as 600.0 and is over a limit of 600. */
static void test_ubench_verdict_at_the_limit(void)
{
    static const struct {
        uint64_t total_ns, n;
        uint32_t limit;
        const char *line;
    } c[] = {
        {       599,      1,  600, "    [stop rule] limit 600 ns: within" },
        {       600,      1,  600, "    [stop rule] limit 600 ns: within" },
        {       601,      1,  600, "    [stop rule] limit 600 ns: OVER" },
        { 119999999, 200000,  600, "    [stop rule] limit 600 ns: within" },
        { 120000000, 200000,  600, "    [stop rule] limit 600 ns: within" },
        { 120000001, 200000,  600, "    [stop rule] limit 600 ns: OVER" },
        {      3999,      1, 4000, "    [stop rule] limit 4000 ns: within" },
        {      4000,      1, 4000, "    [stop rule] limit 4000 ns: within" },
        {      4001,      1, 4000, "    [stop rule] limit 4000 ns: OVER" },
        {   3999999,   1000, 4000, "    [stop rule] limit 4000 ns: within" },
        {   4000000,   1000, 4000, "    [stop rule] limit 4000 ns: within" },
        {   4000001,   1000, 4000, "    [stop rule] limit 4000 ns: OVER" },
    };
    struct shell_session *s = capture_begin();
    TEST_ASSERT_NOT_NULL(s);
    for (uint32_t i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
        bench_user_test_verdict(c[i].total_ns, c[i].n, c[i].limit);
    }
    capture_end(s);
    for (uint32_t i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
        EXPECT_LINE("%s", c[i].line);
    }
    TEST_ASSERT_EQUAL_STRING("", out.next);
}

int test_suite_bench_user(void)
{
    UnityBegin("EL0 system call and round trip bench (#1673)");

    RUN_TEST(test_ubench_hardened_call_before_any_run);     /* first */
    RUN_TEST(test_ubench_syscall_makes_every_call);
    RUN_TEST(test_ubench_ipc_same_cpu);
    RUN_TEST(test_ubench_ipc_cross_cpu);
    RUN_TEST(test_ubench_rejects_bad_args);
    RUN_TEST(test_ubench_calls_refuse_bad_arguments);
    RUN_TEST(test_ubench_calls_refuse_other_tasks);
    RUN_TEST(test_ubench_changed_payload_is_an_error);
    RUN_TEST(test_ubench_wrong_cpu_is_an_error);
    RUN_TEST(test_ubench_timeout_ends_both_tasks);
    RUN_TEST(test_ubench_second_run_is_busy);
    RUN_TEST(test_ubench_killed_caller_cleans_up);
    RUN_TEST(test_ubench_repeated_runs_leak_nothing);
    RUN_TEST(test_ubench_prints_what_ran);
    RUN_TEST(test_ubench_arguments_choose_what_runs);
    RUN_TEST(test_ubench_verdict_at_the_limit);

    return UnityEnd();
}
