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
        SYS_UB_MARK, SYS_UB_DONE, SYS_UB_CALL_PLAIN, SYS_UB_REPLY_WAIT_PLAIN,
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
 * filtered on its own it makes hardened calls that no run has prepared. The
 * history loop counts down from the number of rounds: from 0 it would run
 * 2^64 times, so that is checked before the calls are made. */
static void test_ubench_hardened_call_before_any_run(void)
{
    if (bench_user_runs_started() != 0) {
        uart_printf("[ubench] a run was made before this test (a rerun?)\n");
    }
    const uint32_t rounds = bench_user_history_rounds();
    TEST_ASSERT_TRUE_MESSAGE(rounds == 24u || rounds == 32u,
                             "a hardened call would not end: wrong number of rounds");
    const int64_t r = dispatch_here(SYS_UB_NULL_BHB);
    TEST_ASSERT_EQUAL_INT64(0, r);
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

/*
 * The printed mean (total time / n) against the samples (lat, each cut to a
 * whole ns, their mean cut again), where one sample holds per_sample figures.
 * lat->mean_ns is therefore low by less than 2 ns, and the mean by less than a
 * tenth of a ns.
 */
static void check_mean(uint64_t mean_ns_x10, uint64_t per_sample,
                       const struct bench_lat_stats *lat)
{
    const uint64_t low = mean_ns_x10 * per_sample;
    const uint64_t high = low + per_sample;
    TEST_ASSERT_TRUE_MESSAGE(high > lat->min_ns * 10u, "mean below the minimum");
    TEST_ASSERT_TRUE_MESSAGE(low < (lat->max_ns + 1u) * 10u, "mean above the maximum");
    TEST_ASSERT_TRUE_MESSAGE(high > lat->mean_ns * 10u &&
                             low < (lat->mean_ns + 2u) * 10u,
                             "mean is not that of the samples");
}

/* Rounds of Linux's branch-history loop per hardened call, written out here
 * and not read from the bench. */
#if defined(PLATFORM_JETSON_ORIN_NANO)
#define ROUNDS  32u     /* Cortex-A78AE */
#else
#define ROUNDS  24u     /* Cortex-A76: the Pi 5 and QEMU */
#endif

static void check_work(uint64_t hardened_calls, uint64_t lookups,
                       uint64_t ldtr_in, uint64_t sttr_out, uint64_t plain_each_way)
{
    const struct bench_user_work w = bench_user_work_done();
    TEST_ASSERT_EQUAL_UINT64(ROUNDS * hardened_calls, w.rounds);
    TEST_ASSERT_EQUAL_UINT64(lookups, w.lookups);
    TEST_ASSERT_EQUAL_UINT64(ldtr_in, w.ldtr_in);
    TEST_ASSERT_EQUAL_UINT64(sttr_out, w.sttr_out);
    TEST_ASSERT_EQUAL_UINT64(plain_each_way, w.plain_in);
    TEST_ASSERT_EQUAL_UINT64(plain_each_way, w.plain_out);
}

/* The server's and the client's system calls, warm-up included: each trip
 * takes one `call` and the server's one or two; the server's last wait ends
 * the run. Every trip copies the payload in twice (request, reply) and out
 * twice. */
static void check_calls_per_trip(enum bench_user_ipc_mode mode, uint32_t trips,
                                 uint32_t bytes)
{
    const bool separate = mode == BENCH_USER_IPC_SEPARATE;
    const bool combined = mode == BENCH_USER_IPC_COMBINED;
    const bool plain = mode == BENCH_USER_IPC_PLAIN;
    const struct { uint32_t nr, want; } c[] = {
        { SYS_UB_CALL,             plain ? 0u : trips },
        { SYS_UB_RECEIVE,          separate ? trips + 1u : 0u },
        { SYS_UB_REPLY,            separate ? trips : 0u },
        { SYS_UB_REPLY_WAIT,       combined ? trips + 1u : 0u },
        { SYS_UB_CALL_PLAIN,       plain ? trips : 0u },
        { SYS_UB_REPLY_WAIT_PLAIN, plain ? trips + 1u : 0u },
    };
    uint32_t all = 0;
    for (uint32_t i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
        const uint32_t made = bench_user_calls_made(c[i].nr);
        TEST_ASSERT_EQUAL_UINT32(c[i].want, made);
        all += made;
    }
    TEST_ASSERT_EQUAL_UINT32((separate ? 3u : 2u) * trips + 1u, all);
    const uint64_t copied = 2ull * trips * bytes;
    if (plain) {
        check_work(0, 0, 0, 0, copied);
    } else {
        check_work(all, all, copied, copied, 0);
    }
}

/* What each line of `ubench syscall` stands for. Written out here: the
 * bench's own table is what is checked. */
static const struct {
    uint32_t nr;        /* 0: SYS_YIELD, which is no bench number */
    uint32_t hardened;  /* 1: clears the history */
    uint32_t bytes;     /* copied in, after a handle lookup */
} sys_want[] = {
    [BENCH_USER_NULL]        = { SYS_UB_NULL,     0, 0 },
    [BENCH_USER_NULL_BHB]    = { SYS_UB_NULL_BHB, 1, 0 },
    [BENCH_USER_PLANNED_16]  = { SYS_UB_PLANNED,  1, 16 },
    [BENCH_USER_PLANNED_256] = { SYS_UB_PLANNED,  1, 256 },
    [BENCH_USER_YIELD]       = { 0,               0, 0 },
};
_Static_assert(sizeof(sys_want) / sizeof(sys_want[0]) == BENCH_USER_VARIANTS,
               "a variant without an expectation");

/* The run made `made` calls of this variant's number, each with all its
 * steps, and no other call than the time stamps and the one that ends it. */
static void check_syscalls_made(uint32_t v, uint32_t made, uint32_t batches)
{
    for (uint32_t nr = SYS_UB_BASE; nr < SYS_UB_LIMIT; nr++) {
        const uint32_t want = nr == sys_want[v].nr ? made :
                              nr == SYS_UB_MARK ? 2u * (16u + batches) :
                              nr == SYS_UB_DONE ? 1u : 0u;
        TEST_ASSERT_EQUAL_UINT32(want, bench_user_calls_made(nr));
    }
    check_work((uint64_t)sys_want[v].hardened * made, sys_want[v].bytes ? made : 0u,
               (uint64_t)sys_want[v].bytes * made, 0, 0);
}

static void test_ubench_limit_is_on_the_whole_mean(void)
{
    /* 600.000005 ns prints as 600.0 and is over a limit of 600. */
    TEST_ASSERT_TRUE(bench_user_mean_within(600u * 200000ull, 200000, 600));
    TEST_ASSERT_FALSE(bench_user_mean_within(600u * 200000ull + 1u, 200000, 600));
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
        TEST_ASSERT_TRUE(r.mean_ns_x10 > 0);
        TEST_ASSERT_TRUE(r.stamp_ns > 0);
        TEST_ASSERT_TRUE(r.batch.min_ns <= r.batch.p50_ns);
        TEST_ASSERT_TRUE(r.batch.p50_ns <= r.batch.max_ns);
        check_mean(r.mean_ns_x10, calls, &r.batch);
        TEST_ASSERT_EQUAL_UINT32(ROUNDS, r.bhb_rounds);     /* as printed */
        check_syscalls_made(v, 500u, batches);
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
        TEST_ASSERT_EQUAL_UINT32(mode == BENCH_USER_IPC_PLAIN, r.bhb_rounds == 0);
        TEST_ASSERT_EQUAL_UINT32(0, r.wrong_cpu[0] + r.wrong_cpu[1]);
        check_ssb(r.ssb_kernel[0], r.ssb_el0[0]);
        check_ssb(r.ssb_kernel[1], r.ssb_el0[1]);
        TEST_ASSERT_EQUAL_UINT32(trips, r.round_trips);
        TEST_ASSERT_EQUAL_UINT32(trips, r.lat.n);
        TEST_ASSERT_EQUAL_UINT32(calls, r.requests);
        TEST_ASSERT_EQUAL_UINT32(calls, r.server_received);
        TEST_ASSERT_EQUAL_INT64(0, r.status[0]);
        TEST_ASSERT_EQUAL_INT64(0, r.status[1]);
        TEST_ASSERT_TRUE(r.mean_ns_x10 > 0);
        TEST_ASSERT_TRUE(r.lat.min_ns <= r.lat.p50_ns);
        TEST_ASSERT_TRUE(r.lat.p50_ns <= r.lat.max_ns);
        check_mean(r.mean_ns_x10, 1, &r.lat);
        check_calls_per_trip(mode, calls, sizes[i / modes]);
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
        { SYS_UB_CALL_PLAIN, 0, kva, 8, ok, 8, UB_E_PTR, "plain call: kernel request" },
        { SYS_UB_CALL_PLAIN, 0, ok, 264, ok, 8, UB_E_SIZE, "plain call: length over the limit" },
        { SYS_UB_REPLY_WAIT_PLAIN, 0, ok, 8, kva, 8, UB_E_PTR, "plain reply_wait: kernel buffer" },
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

static void test_ubench_ipc_changed_payload_is_an_error(void)
{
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

static void test_ubench_verb(void)
{
    TEST_ASSERT_EQUAL_INT(0, run_verb(4, "syscall", "0", "20", NULL));
    TEST_ASSERT_EQUAL_INT(0, run_verb(5, "ipc", "same", "20", "64"));
    TEST_ASSERT_EQUAL_INT(1, run_verb(2, "nonsense", NULL, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(1, run_verb(3, "syscall", "99", NULL, NULL));
    TEST_ASSERT_EQUAL_INT(1, run_verb(4, "syscall", "0", "0", NULL));
    TEST_ASSERT_EQUAL_INT(1, run_verb(3, "ipc", "sideways", NULL, NULL));
    TEST_ASSERT_EQUAL_INT(1, run_verb(5, "ipc", "same", "20", "0"));
    TEST_ASSERT_EQUAL_INT(1, run_verb(5, "ipc", "same", "20", "264"));
}

/* ---- Verdict lines ---- */

static struct {
    char   buf[6144];
    size_t len;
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

/* run_verb() with its output in `out`. */
static int run_verb_captured(int argc, const char *a1, const char *a2, const char *a3)
{
    struct shell_io io;
    memset(&io, 0, sizeof(io));
    io.read_char = out_read;
    io.try_read_char = out_read;
    io.write = out_write;
    io.flush = out_nothing;
    io.close = out_nothing;
    io.is_open = out_is_open;
    memset(&out, 0, sizeof(out));
    struct shell_session *s = shell_session_alloc();
    if (!s) {
        return -1;
    }
    s->io = &io;
    shell_session_bind(task_current(), s);
    const int rc = run_verb(argc, a1, a2, a3, NULL);
    shell_session_unbind(task_current());
    s->io = NULL;
    shell_session_free(s);
    return rc;
}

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

/* The figure lines `labels`, in this order and no others, are each followed
 * by a verdict with this limit that agrees with the mean printed above it. */
static void check_verdicts(const char *const *labels, uint32_t n, uint64_t limit)
{
    static const char rule[] = "    [stop rule] limit ";
    const char *figure = NULL;
    uint32_t seen = 0;
    for (char *line = out.buf; *line != '\0';) {
        char *next = line;
        while (*next != '\0' && *next != '\n') {
            next++;
        }
        if (*next == '\n') {
            *next++ = '\0';
        }
        if (strncmp(line, rule, sizeof(rule) - 1u) != 0) {
            figure = line;
            line = next;
            continue;
        }
        TEST_ASSERT_TRUE_MESSAGE(seen < n, "more [stop rule] lines than expected");
        TEST_ASSERT_NOT_NULL(figure);
        TEST_ASSERT_TRUE_MESSAGE(strncmp(figure, labels[seen], strlen(labels[seen])) == 0,
                                 figure);
        const char *p;
        TEST_ASSERT_EQUAL_UINT64(limit, number_at(line + sizeof(rule) - 1u, &p));
        const bool within = strncmp(p, " ns: within", 11) == 0;
        TEST_ASSERT_TRUE_MESSAGE(within || strncmp(p, " ns: OVER", 9) == 0, line);
        const char *mean = strstr(figure, "mean ");
        TEST_ASSERT_NOT_NULL(mean);
        const uint64_t whole = number_at(mean + 5, &p);
        TEST_ASSERT_TRUE_MESSAGE(within ? whole <= limit : whole >= limit, line);
        seen++;
        line = next;
    }
    TEST_ASSERT_EQUAL_UINT32(n, seen);
}

/* ADR 0019's stop rule: 0.6 us for the two calls with a handle, 4 us for a
 * same-CPU round trip with `receive` and `reply` at every size. */
static void test_ubench_stop_rule_lines(void)
{
    static const char *const calls[] = {
        "  + handle, 16 bytes in ", "  + handle, 256 bytes in ",
    };
    static const char *const trips[] = {
        "    8 bytes, receive + reply ", "   64 bytes, receive + reply ",
        "  256 bytes, receive + reply ",
    };
    TEST_ASSERT_EQUAL_INT(0, run_verb_captured(4, "syscall", "0", "20"));
    check_verdicts(calls, 2, 600);
    TEST_ASSERT_EQUAL_INT(0, run_verb_captured(4, "ipc", "same", "20"));
    check_verdicts(trips, 3, 4000);
    if (cpu_count > 1) {
        TEST_ASSERT_EQUAL_INT(0, run_verb_captured(4, "ipc", "cross", "20"));
        check_verdicts(NULL, 0, 0);
    }
}

int test_suite_bench_user(void)
{
    UnityBegin("EL0 system call and round trip bench (#1673)");

    RUN_TEST(test_ubench_hardened_call_before_any_run);     /* first */
    RUN_TEST(test_ubench_syscall_makes_every_call);
    RUN_TEST(test_ubench_ipc_same_cpu);
    RUN_TEST(test_ubench_ipc_cross_cpu);
    RUN_TEST(test_ubench_limit_is_on_the_whole_mean);
    RUN_TEST(test_ubench_rejects_bad_args);
    RUN_TEST(test_ubench_calls_refuse_bad_arguments);
    RUN_TEST(test_ubench_calls_refuse_other_tasks);
    RUN_TEST(test_ubench_ipc_changed_payload_is_an_error);
    RUN_TEST(test_ubench_wrong_cpu_is_an_error);
    RUN_TEST(test_ubench_timeout_ends_both_tasks);
    RUN_TEST(test_ubench_second_run_is_busy);
    RUN_TEST(test_ubench_killed_caller_cleans_up);
    RUN_TEST(test_ubench_repeated_runs_leak_nothing);
    RUN_TEST(test_ubench_verb);
    RUN_TEST(test_ubench_stop_rule_lines);

    return UnityEnd();
}
