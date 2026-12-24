/*
 * test_coherency.c - Cache-coherency litmus suite (#1193)
 *
 * Runs P1-P6, S1 and S2 from docs/archive/coherency-gauntlet/litmus-spec.md
 * (revision 2) through the same driver as the `coherency litmus` shell
 * verb, at a reduced scale, and asserts zero forbidden outcomes, zero
 * timeouts and P4 coverage on every P row. S1, S2 and the negative
 * controls are report-only: QEMU TCG models no caches, so it cannot make
 * them fail.
 *
 * The suite can fail: the self-checks feed the forbidden-outcome
 * predicates and the real pattern readers synthetic forbidden
 * observations, and the fault-injection runs replace a role with a fake
 * (P3 stale partner, P4 descending writer, P4 writer with no writes) or
 * corrupt the start state (P6 sum offset). Each injected run must count
 * the fault in the right row and end in `coherency: FAIL (n rows)` with
 * return code 1, so the path from a failing row to the verdict is covered.
 *
 * Revision 3 (row-tagged values): the tag rules are checked one
 * observation at a time, a flag preloaded with another row's final value
 * must time out instead of finishing the reader, and the MP-stale-flag
 * injection (another row's final values, silent writer) must fail every
 * row it touches.
 */

#include "unity.h"
#include "test_harness.h"
#include "../include/coherency.h"
#include "../include/coherency_litmus.h"
#include "../include/smp.h"
#include "../include/uart.h"
#include "../include/timer.h"
#include "../include/vmm.h"
#include "../include/string.h"
#include "../include/task.h"
#include "../include/sched.h"
#include "../include/sched_diag.h"
#include "test_wait.h"
#include <stdarg.h>
#include <stdint.h>
#include <stdbool.h>

/* #1230: only the QEMU build accepts held MP rows; pin it, so a change to
 * COH_MP_ACCEPT_HELD cannot pass unnoticed on any build. */
#if defined(PLATFORM_QEMU_VIRT)
_Static_assert(COH_MP_ACCEPT_HELD == 1, "QEMU accepts held MP rows (#1230)");
#else
_Static_assert(COH_MP_ACCEPT_HELD == 0, "hardware builds judge held MP rows weak (#1230)");
#endif

/*
 * Divisor on the spec counts for `make test`: P1/P2/S1 run 10^5 per pair,
 * P3/P5/S2 10^4 rounds per pair, P6 10^5 per CPU, P4 at least 10^5 writes
 * and on until each reader has 10^4 straddles (or 2 s).
 */
#define TEST_COH_SCALE      10u

/*
 * P4 straddle target for the `make test` litmus run. QEMU TCG runs the
 * reader's two back-to-back loads in one translation block, so a write
 * lands between them in only about 0.1% of pairs (revision 3 build); the
 * scaled target of 10^4 would make every P4 row run its full 2 s budget.
 */
#define TEST_COH_P4_TARGET  500u

/*
 * The negative controls are report-only on QEMU (TCG models no caches),
 * so `make test` runs them at a larger divisor: P2 100 per pair, P4 at
 * least 1000 writes and 100 straddles per reader. Their time-budgeted P4
 * rows on the alias mappings are the slowest part of the suite.
 */
#define TEST_COH_NEG_SCALE  1000u

/* Fault-injection runs: the largest scale (16 iterations, P4 straddle
 * target 1) keeps each one short. */
#define TEST_COH_INJECT_SCALE   COH_MAX_SCALE

/* ------------------------------------------------------------------------
 * Output capture: forwards to the UART and counts the lines the checks
 * need (the driver prints each row with one out() call).
 * ------------------------------------------------------------------------ */

static struct {
    uint32_t sens;              /* SENS lines */
    uint32_t sens_bad;          /* SENS lines that do not parse as expected */
    uint32_t s2_rows;
    uint32_t p4_rows;           /* rows carrying coverage= */
    uint32_t p4_weak;           /* ... with coverage=weak */
    uint32_t mp_rows;           /* P1/P2/S1 rows carrying observed= */
    uint32_t mp_held_col;       /* ... that also carry held= (#1230 hold on) */
    uint32_t mp_held;           /* ... with held=1 and a held_us= */
    uint32_t held_lines;        /* "# MP held rows (...): N, ..." lines */
    uint32_t held_line_n;       /* N of the last such line */
    uint32_t pass_lines;        /* "coherency: PASS" */
    uint32_t fail_lines;        /* "coherency: FAIL (...)" */
    uint32_t rowt;              /* "ROWT " or "# rowtime:" lines (#1204; none by default) */
    char verdict[48];           /* last verdict line, without CR/LF */
} cap;

static void cap_reset(void)
{
    memset(&cap, 0, sizeof(cap));
}

static int cap_out(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = uart_vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    uart_puts(buf);

    if (strncmp(buf, "ROWT ", 5) == 0 || strncmp(buf, "# rowtime:", 10) == 0) {
        cap.rowt++;
    }
    if (strncmp(buf, "SENS cpus=", 10) == 0) {
        cap.sens++;
        if (strstr(buf, " S1=") == NULL || strstr(buf, " S2=") == NULL ||
            strstr(buf, " P2_sensitive=") == NULL || strstr(buf, " P3_sensitive=") == NULL) {
            cap.sens_bad++;
        }
    } else if (strncmp(buf, "S2 ", 3) == 0) {
        cap.s2_rows++;
    } else if ((strncmp(buf, "P1 ", 3) == 0 || strncmp(buf, "P2 ", 3) == 0 ||
                strncmp(buf, "S1 ", 3) == 0) && strstr(buf, " observed=") != NULL) {
        cap.mp_rows++;
        if (strstr(buf, " held=") != NULL) {
            cap.mp_held_col++;
        }
        if (strstr(buf, " held=1 held_us=") != NULL) {
            cap.mp_held++;
        }
    } else if (strncmp(buf, "# MP held rows (", 16) == 0) {
        const char *c = strstr(buf, "): ");
        cap.held_lines++;
        cap.held_line_n = 0;
        for (c = (c != NULL) ? c + 3 : buf; *c >= '0' && *c <= '9'; c++) {
            cap.held_line_n = cap.held_line_n * 10u + (uint32_t)(*c - '0');
        }
    } else if (strncmp(buf, "P4 ", 3) == 0 && strstr(buf, " pairs=") != NULL &&
               strstr(buf, " straddles=") != NULL) {
        if (strstr(buf, " coverage=weak") != NULL) {
            cap.p4_rows++;
            cap.p4_weak++;
        } else if (strstr(buf, " coverage=ok") != NULL) {
            cap.p4_rows++;
        }
    } else if (strncmp(buf, "coherency: ", 11) == 0) {
        if (strncmp(buf, "coherency: PASS", 15) == 0) {
            cap.pass_lines++;
        } else if (strncmp(buf, "coherency: FAIL (", 17) == 0) {
            cap.fail_lines++;
        }
        size_t k = 0;
        while (buf[k] != '\0' && buf[k] != '\r' && buf[k] != '\n' &&
               k + 1 < sizeof(cap.verdict)) {
            cap.verdict[k] = buf[k];
            k++;
        }
        cap.verdict[k] = '\0';
    }
    return n;
}

/* Scratch shared state for the single-CPU self-checks. */
static struct coh_vars test_vars;

static struct coh_env test_env(void)
{
    struct coh_env env = {
        .abort = &test_vars.abort.v,
        .timeout_ticks = coh_cntfrq() / 20u,    /* 50 ms */
    };
    return env;
}

/* ------------------------------------------------------------------------
 * Self-checks: the checker can see a forbidden outcome
 * ------------------------------------------------------------------------ */

static void test_predicates_flag_forbidden_outcomes(void)
{
    TEST_ASSERT_TRUE(coh_mp_is_forbidden(5, 4));        /* d < f */
    TEST_ASSERT_FALSE(coh_mp_is_forbidden(5, 5));
    TEST_ASSERT_FALSE(coh_mp_is_forbidden(4, 5));

    TEST_ASSERT_TRUE(coh_sb_is_forbidden(7, 6, 6));     /* both stale */
    TEST_ASSERT_FALSE(coh_sb_is_forbidden(7, 7, 6));
    TEST_ASSERT_FALSE(coh_sb_is_forbidden(7, 6, 7));

    TEST_ASSERT_TRUE(coh_corr_is_forbidden(9, 8));      /* second < first */
    TEST_ASSERT_FALSE(coh_corr_is_forbidden(8, 9));
    TEST_ASSERT_FALSE(coh_corr_is_forbidden(8, 8));

    TEST_ASSERT_TRUE(coh_final_is_forbidden(199, 200));
    TEST_ASSERT_FALSE(coh_final_is_forbidden(200, 200));
}

/* Row tags for the single-CPU checks: this row's, and another row's. */
#define TEST_TAG        5ull
#define TEST_TAG_OTHER  6ull
#define T(i)            coh_tagged(TEST_TAG, (i))
#define TO(i)           coh_tagged(TEST_TAG_OTHER, (i))

/* Revision 3 tag helpers: round trip, reserved tag never given to a row. */
static void test_row_tags(void)
{
    TEST_ASSERT_EQUAL_UINT64(TEST_TAG, coh_tag_of(T(1234)));
    TEST_ASSERT_EQUAL_UINT64(1234, coh_idx_of(T(1234)));
    TEST_ASSERT_EQUAL_UINT64(COH_TAG_RESERVED, coh_tag_of(COH_TAGGED_INIT));
    TEST_ASSERT_EQUAL_UINT64(COH_IDX_MASK, coh_idx_of(COH_TAGGED_INIT));
    static const uint64_t nonces[] = { 1, 2, COH_TAG_RESERVED - 1u, COH_TAG_RESERVED,
                                       COH_TAG_RESERVED + 1u, 0x123456789ull };
    for (unsigned i = 0; i < sizeof(nonces) / sizeof(nonces[0]); i++) {
        uint64_t t = coh_row_tag(nonces[i]);
        TEST_ASSERT_TRUE(t != 0);
        TEST_ASSERT_TRUE(t != COH_TAG_RESERVED);
    }
    TEST_ASSERT_TRUE(coh_row_tag(7) != coh_row_tag(8));
}

/* The revision 3 MP judgement, one observation at a time. */
static void test_mp_check_rules(void)
{
    struct coh_mp_state st = { .seen = false, .done = false, .observed = 0 };
    /* Foreign flag before the row's tag: not started, not judged. */
    TEST_ASSERT_EQUAL_UINT32(0, coh_mp_check(TEST_TAG, 100, TO(100), TO(100), &st));
    TEST_ASSERT_EQUAL_UINT32(0, coh_mp_check(TEST_TAG, 100, COH_TAGGED_INIT, 0, &st));
    TEST_ASSERT_FALSE(st.seen);
    TEST_ASSERT_FALSE(st.done);
    TEST_ASSERT_EQUAL_UINT64(0, st.observed);
    /* Own flag, data at or past it: fine, observed. */
    TEST_ASSERT_EQUAL_UINT32(0, coh_mp_check(TEST_TAG, 100, T(10), T(10), &st));
    TEST_ASSERT_EQUAL_UINT32(0, coh_mp_check(TEST_TAG, 100, T(10), T(11), &st));
    TEST_ASSERT_EQUAL_UINT64(2, st.observed);
    /* d < f, and data from before the row under an own flag. */
    TEST_ASSERT_EQUAL_UINT32(1, coh_mp_check(TEST_TAG, 100, T(12), T(11), &st));
    TEST_ASSERT_EQUAL_UINT32(1, coh_mp_check(TEST_TAG, 100, T(12), TO(99), &st));
    TEST_ASSERT_EQUAL_UINT32(1, coh_mp_check(TEST_TAG, 100, T(12), COH_TAGGED_INIT, &st));
    /* Data index above n. */
    TEST_ASSERT_EQUAL_UINT32(1, coh_mp_check(TEST_TAG, 100, T(12), T(101), &st));
    /* Foreign flag after the row's tag was seen. */
    TEST_ASSERT_EQUAL_UINT32(1, coh_mp_check(TEST_TAG, 100, TO(100), T(12), &st));
    TEST_ASSERT_FALSE(st.done);
    /* Own flag index above n: forbidden, and the reader stops. */
    TEST_ASSERT_EQUAL_UINT32(1, coh_mp_check(TEST_TAG, 100, T(101), T(101), &st));
    TEST_ASSERT_TRUE(st.done);
    /* Own flag at exactly n: done, not counted as observed. */
    struct coh_mp_state st2 = { .seen = false, .done = false, .observed = 0 };
    TEST_ASSERT_EQUAL_UINT32(0, coh_mp_check(TEST_TAG, 100, T(100), T(100), &st2));
    TEST_ASSERT_TRUE(st2.done);
    TEST_ASSERT_EQUAL_UINT64(0, st2.observed);
}

/* The revision 3 P4 judgement, one read pair at a time. */
static void test_corr_check_rules(void)
{
    struct coh_corr_state st = { .seen = false, .straddles = 0 };
    TEST_ASSERT_EQUAL_UINT32(0, coh_corr_check(TEST_TAG, COH_TAGGED_INIT, COH_TAGGED_INIT, &st));
    TEST_ASSERT_EQUAL_UINT32(0, coh_corr_check(TEST_TAG, TO(9), TO(9), &st));
    TEST_ASSERT_FALSE(st.seen);
    TEST_ASSERT_EQUAL_UINT64(0, st.straddles);
    /* The row's first write lands between the two reads: a straddle. */
    TEST_ASSERT_EQUAL_UINT32(0, coh_corr_check(TEST_TAG, COH_TAGGED_INIT, T(1), &st));
    TEST_ASSERT_TRUE(st.seen);
    TEST_ASSERT_EQUAL_UINT64(1, st.straddles);
    TEST_ASSERT_EQUAL_UINT32(0, coh_corr_check(TEST_TAG, T(3), T(3), &st));
    TEST_ASSERT_EQUAL_UINT32(0, coh_corr_check(TEST_TAG, T(3), T(5), &st));
    TEST_ASSERT_EQUAL_UINT64(2, st.straddles);
    /* b < a. */
    TEST_ASSERT_EQUAL_UINT32(1, coh_corr_check(TEST_TAG, T(9), T(8), &st));
    TEST_ASSERT_EQUAL_UINT64(3, st.straddles);
    /* Own then foreign within a pair, and foreign after own was seen. */
    TEST_ASSERT_EQUAL_UINT32(1, coh_corr_check(TEST_TAG, T(9), TO(9), &st));
    TEST_ASSERT_EQUAL_UINT32(1, coh_corr_check(TEST_TAG, TO(9), T(10), &st));
    TEST_ASSERT_EQUAL_UINT32(1, coh_corr_check(TEST_TAG, COH_TAGGED_INIT, COH_TAGGED_INIT, &st));
}

/* A synthetic stale observation through the real P1, P2 and S1 readers:
 * flag already at N of this row while data still holds an older index. */
static void test_mp_reader_counts_synthetic_forbidden(void)
{
    static const enum coh_mp_kind kinds[] = { COH_MP_REL_ACQ, COH_MP_DMB, COH_MP_NONE };
    for (unsigned i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
        test_vars.abort.v = 0;
        test_vars.flag.v = T(100);
        test_vars.data.v = T(37);
        struct coh_env env = test_env();
        struct coh_result res = {0};
        coh_mp_reader(kinds[i], &test_vars.data.v, &test_vars.flag.v, TEST_TAG, 100, NULL, &env,
                      &res);
        TEST_ASSERT_EQUAL_UINT64(1, res.forbidden);
        TEST_ASSERT_EQUAL_UINT64(0, res.timeouts);
        TEST_ASSERT_EQUAL_UINT64(0, res.observed);
    }
}

/* A flag of this row that never moves is a timeout, and it raises the
 * abort flag; every look at it counted as observed. */
static void test_mp_reader_times_out_without_progress(void)
{
    test_vars.abort.v = 0;
    test_vars.flag.v = T(3);
    test_vars.data.v = T(3);
    struct coh_env env = test_env();
    struct coh_result res = {0};
    coh_mp_reader(COH_MP_DMB, &test_vars.data.v, &test_vars.flag.v, TEST_TAG, 100, NULL, &env,
                  &res);
    TEST_ASSERT_EQUAL_UINT64(0, res.forbidden);
    TEST_ASSERT_EQUAL_UINT64(1, res.timeouts);
    TEST_ASSERT_TRUE(res.observed > 0);
    TEST_ASSERT_EQUAL_UINT64(1, test_vars.abort.v);

    /* With abort already raised, a second reader leaves without counting. */
    struct coh_result res2 = {0};
    coh_mp_reader(COH_MP_DMB, &test_vars.data.v, &test_vars.flag.v, TEST_TAG, 100, NULL, &env,
                  &res2);
    TEST_ASSERT_EQUAL_UINT64(0, res2.timeouts);
    test_vars.abort.v = 0;
}

/*
 * Revision 3 regression: a flag preloaded with another row's final value
 * (what a stale line or old DRAM behind an alias holds) must not finish
 * the reader. Before revision 3 the reader returned at once on f >= n with
 * zero forbidden outcomes. Now it waits for its own tag and times out.
 */
static void test_mp_reader_foreign_final_value_does_not_finish(void)
{
    const uint64_t stale[] = { TO(100), TO(1000000), COH_TAGGED_INIT };
    for (unsigned i = 0; i < sizeof(stale) / sizeof(stale[0]); i++) {
        test_vars.abort.v = 0;
        test_vars.flag.v = stale[i];
        test_vars.data.v = stale[i];
        struct coh_env env = test_env();
        struct coh_result res = {0};
        coh_mp_reader(COH_MP_DMB, &test_vars.data.v, &test_vars.flag.v, TEST_TAG, 100, NULL, &env,
                      &res);
        TEST_ASSERT_EQUAL_UINT64(1, res.timeouts);
        TEST_ASSERT_EQUAL_UINT64(0, res.forbidden);
        TEST_ASSERT_EQUAL_UINT64(0, res.observed);
        /* ...and the row it would print does not pass. */
        TEST_ASSERT_TRUE(coherency_row_fails(COH_P2, res.forbidden, res.timeouts,
                                             res.observed == 0));
    }
    test_vars.abort.v = 0;
}

/*
 * #1230 hold, reader side: the first observation of the row in progress
 * stores the row tag in the hold word; a reader that only ever sees the
 * final value never stores it.
 */
static void test_mp_reader_publishes_seen_on_progress(void)
{
    test_vars.abort.v = 0;
    test_vars.mp_seen.v = 0;
    test_vars.flag.v = T(3);
    test_vars.data.v = T(3);
    struct coh_env env = test_env();
    struct coh_result res = {0};
    coh_mp_reader(COH_MP_REL_ACQ, &test_vars.data.v, &test_vars.flag.v, TEST_TAG, 100,
                  &test_vars.mp_seen.v, &env, &res);
    TEST_ASSERT_TRUE(res.observed > 0);
    TEST_ASSERT_EQUAL_UINT64(1, res.timeouts);      /* the flag never moved */
    TEST_ASSERT_EQUAL_UINT64(TEST_TAG, test_vars.mp_seen.v);

    /* Final value only: done at once, nothing observed, nothing published. */
    test_vars.abort.v = 0;
    test_vars.mp_seen.v = 0;
    test_vars.flag.v = T(100);
    test_vars.data.v = T(100);
    struct coh_result res2 = {0};
    coh_mp_reader(COH_MP_REL_ACQ, &test_vars.data.v, &test_vars.flag.v, TEST_TAG, 100,
                  &test_vars.mp_seen.v, &env, &res2);
    TEST_ASSERT_EQUAL_UINT64(0, res2.observed);
    TEST_ASSERT_EQUAL_UINT64(0, res2.timeouts);
    TEST_ASSERT_EQUAL_UINT64(0, test_vars.mp_seen.v);
    test_vars.abort.v = 0;
}

/*
 * #1230 hold, writer side, on one CPU (no reader running):
 *   - hold word already holds the row tag: all n stores, no wait, held 0;
 *   - hold word holds another row's tag (never this one): the writer waits
 *     about half the no-progress budget, then still stores index n, counts
 *     nothing and raises no abort (the row is then judged on observed, as
 *     without the hold), and records held 1 with the time it waited;
 *   - abort raised: the writer stops at index n - 1 (held 1);
 *   - no hold word: all n stores, held 0.
 */
static void test_mp_writer_hold(void)
{
    static const enum coh_mp_kind kinds[] = { COH_MP_REL_ACQ, COH_MP_DMB, COH_MP_NONE };
    struct coh_env env = test_env();
    uint64_t half = env.timeout_ticks / 2u;
    for (unsigned i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
        test_vars.abort.v = 0;
        test_vars.mp_seen.v = TEST_TAG;
        struct coh_result r1 = {0};
        /* held == 0 says the writer did not wait. How long the call took says
         * nothing: under QEMU the host can stop the vCPU for longer than
         * `half` (#1603). */
        coh_mp_writer(kinds[i], &test_vars.data.v, &test_vars.flag.v, TEST_TAG, 100,
                      &test_vars.mp_seen.v, &env, &r1);
        TEST_ASSERT_EQUAL_HEX64(T(100), test_vars.flag.v);
        TEST_ASSERT_EQUAL_HEX64(T(100), test_vars.data.v);
        TEST_ASSERT_EQUAL_UINT64(0, r1.held);
        TEST_ASSERT_EQUAL_UINT64(0, r1.held_ticks);

        test_vars.mp_seen.v = TEST_TAG_OTHER;
        struct coh_result r2 = {0};
        uint64_t t0 = coh_cntpct();
        coh_mp_writer(kinds[i], &test_vars.data.v, &test_vars.flag.v, TEST_TAG, 100,
                      &test_vars.mp_seen.v, &env, &r2);
        TEST_ASSERT_TRUE(coh_cntpct() - t0 >= half);
        TEST_ASSERT_EQUAL_HEX64(T(100), test_vars.flag.v);
        TEST_ASSERT_EQUAL_UINT64(0, test_vars.abort.v);
        TEST_ASSERT_EQUAL_UINT64(1, r2.held);
        TEST_ASSERT_TRUE(r2.held_ticks >= half);
        TEST_ASSERT_EQUAL_UINT64(0, r2.forbidden);
        TEST_ASSERT_EQUAL_UINT64(0, r2.timeouts);

        test_vars.mp_seen.v = 0;
        test_vars.abort.v = 1;
        struct coh_result r3 = {0};
        coh_mp_writer(kinds[i], &test_vars.data.v, &test_vars.flag.v, TEST_TAG, 100,
                      &test_vars.mp_seen.v, &env, &r3);
        TEST_ASSERT_EQUAL_HEX64(T(99), test_vars.flag.v);
        TEST_ASSERT_EQUAL_HEX64(T(99), test_vars.data.v);
        TEST_ASSERT_EQUAL_UINT64(1, r3.held);
        test_vars.abort.v = 0;

        struct coh_result r4 = {0};
        coh_mp_writer(kinds[i], &test_vars.data.v, &test_vars.flag.v, TEST_TAG, 100, NULL,
                      &env, &r4);
        TEST_ASSERT_EQUAL_HEX64(T(100), test_vars.flag.v);
        TEST_ASSERT_EQUAL_UINT64(0, r4.held);
    }
    test_vars.mp_seen.v = 0;
}

/* CoRR reader with this row's writer already done: it stops at its first
 * done check, with pairs counted, no straddle and the count published. */
static void test_corr_reader_stops_on_done(void)
{
    test_vars.abort.v = 0;
    test_vars.x.v = T(50);
    test_vars.p4_done.v = T(1);
    test_vars.strad[0].v = 77;
    struct coh_env env = test_env();
    struct coh_result res = {0};
    coh_corr_reader(&test_vars.x.v, &test_vars.p4_done.v, &test_vars.strad[0].v, TEST_TAG,
                    &env, &res);
    TEST_ASSERT_EQUAL_UINT64(0, res.forbidden);
    TEST_ASSERT_EQUAL_UINT64(0, res.timeouts);
    TEST_ASSERT_EQUAL_UINT64(COH_CORR_DONE_MASK + 1u, res.pairs);
    TEST_ASSERT_EQUAL_UINT64(0, res.straddles);
    TEST_ASSERT_EQUAL_HEX64(T(0), test_vars.strad[0].v);
    test_vars.p4_done.v = 0;
}

/* A done flag left by another row does not stop the reader: with x never
 * changing, it times out instead. */
static void test_corr_reader_ignores_foreign_done(void)
{
    test_vars.abort.v = 0;
    test_vars.x.v = TO(50);
    test_vars.p4_done.v = TO(1);
    struct coh_env env = test_env();
    struct coh_result res = {0};
    coh_corr_reader(&test_vars.x.v, &test_vars.p4_done.v, &test_vars.strad[0].v, TEST_TAG,
                    &env, &res);
    TEST_ASSERT_EQUAL_UINT64(1, res.timeouts);
    TEST_ASSERT_EQUAL_UINT64(0, res.straddles);
    TEST_ASSERT_TRUE(res.pairs > COH_CORR_DONE_MASK + 1u);
    test_vars.abort.v = 0;
    test_vars.p4_done.v = 0;
}

/* CoRR reader whose writer never finishes and never writes: a timeout. */
static void test_corr_reader_times_out_without_writes(void)
{
    test_vars.abort.v = 0;
    test_vars.x.v = COH_TAGGED_INIT;
    test_vars.p4_done.v = COH_TAGGED_INIT;
    struct coh_env env = test_env();
    struct coh_result res = {0};
    coh_corr_reader(&test_vars.x.v, &test_vars.p4_done.v, &test_vars.strad[0].v, TEST_TAG,
                    &env, &res);
    TEST_ASSERT_EQUAL_UINT64(1, res.timeouts);
    TEST_ASSERT_EQUAL_UINT64(0, res.straddles);
    TEST_ASSERT_TRUE(res.pairs > 0);
    test_vars.abort.v = 0;
    test_vars.p4_done.v = 0;
}

/*
 * CoRR writer stop rule: at least n writes (rounded up to the stop-check
 * period), then on until every reader's published straddles (tagged with
 * this row) reach the target or the budget runs out, then done. The
 * descending variant (the self-test's fake writer) counts down.
 */
static void test_corr_writer_stop_rule(void)
{
    struct coh_env env = test_env();
    const uint64_t period = COH_WRITER_ABORT_MASK + 1u;

    /* Readers already at the target: stops at the first check >= n. */
    test_vars.abort.v = 0;
    test_vars.x.v = 0;
    test_vars.p4_done.v = 0;
    test_vars.strad[0].v = T(10);
    test_vars.strad[1].v = T(10);
    uint64_t w = coh_corr_writer(&test_vars.x.v, &test_vars.p4_done.v, test_vars.strad, 2,
                                 TEST_TAG, period + 1u, 10, coh_cntfrq(), &env);
    TEST_ASSERT_EQUAL_UINT64(2u * period, w);
    TEST_ASSERT_EQUAL_HEX64(T(2u * period), test_vars.x.v);
    TEST_ASSERT_EQUAL_HEX64(T(1), test_vars.p4_done.v);

    /* One reader short of the target, or with another row's count:
     * runs until the budget (20 ms). */
    const uint64_t short_counts[] = { T(9), TO(1000) };
    for (unsigned k = 0; k < 2; k++) {
        test_vars.x.v = 0;
        test_vars.p4_done.v = 0;
        test_vars.strad[1].v = short_counts[k];
        uint64_t budget = coh_cntfrq() / 50u;
        uint64_t t0 = coh_cntpct();
        w = coh_corr_writer(&test_vars.x.v, &test_vars.p4_done.v, test_vars.strad, 2,
                            TEST_TAG, 16, 10, budget, &env);
        uint64_t took = coh_cntpct() - t0;
        TEST_ASSERT_TRUE(took >= budget);
        TEST_ASSERT_TRUE(w >= period);
        TEST_ASSERT_EQUAL_UINT64(0, w % period);
        TEST_ASSERT_EQUAL_HEX64(T(w), test_vars.x.v);
        TEST_ASSERT_EQUAL_HEX64(T(1), test_vars.p4_done.v);
    }

    /* No writes and no budget (the weak-row fault): done at once. */
    test_vars.x.v = COH_TAGGED_INIT;
    test_vars.p4_done.v = 0;
    w = coh_corr_writer(&test_vars.x.v, &test_vars.p4_done.v, test_vars.strad, 2,
                        TEST_TAG, 0, 10, 0, &env);
    TEST_ASSERT_EQUAL_UINT64(0, w);
    TEST_ASSERT_EQUAL_HEX64(COH_TAGGED_INIT, test_vars.x.v);
    TEST_ASSERT_EQUAL_HEX64(T(1), test_vars.p4_done.v);

    /* Descending: indices go down from the start index. */
    test_vars.x.v = 0;
    test_vars.p4_done.v = 0;
    w = coh_corr_writer_ex(&test_vars.x.v, &test_vars.p4_done.v, test_vars.strad, 0,
                           TEST_TAG, 1, 1, coh_cntfrq(), 1000000, true, &env);
    TEST_ASSERT_EQUAL_UINT64(period, w);
    TEST_ASSERT_EQUAL_HEX64(T(1000000 - period), test_vars.x.v);

    /* Abort raised: stops at once and still sets done. */
    test_vars.abort.v = 1;
    test_vars.x.v = 0;
    test_vars.p4_done.v = 0;
    w = coh_corr_writer(&test_vars.x.v, &test_vars.p4_done.v, test_vars.strad, 2,
                        TEST_TAG, 1000, 10, coh_cntfrq(), &env);
    TEST_ASSERT_EQUAL_UINT64(0, w);
    TEST_ASSERT_EQUAL_HEX64(T(1), test_vars.p4_done.v);
    test_vars.abort.v = 0;
    test_vars.p4_done.v = 0;
    test_vars.strad[0].v = 0;
    test_vars.strad[1].v = 0;
}

/* P5: an even value ahead of what CPU A expects is a lost step. */
static void test_pingpong_counts_lost_step(void)
{
    test_vars.abort.v = 0;
    test_vars.ctr.v = 4;            /* A expects 0 first */
    struct coh_env env = test_env();
    struct coh_result res = {0};
    coh_pingpong(0, &test_vars.ctr.v, 3, &env, &res);   /* A acts on 0, 2, 4 */
    TEST_ASSERT_EQUAL_UINT64(1, res.forbidden);
    /* A resynced on 4 and wrote 5; nobody answers, so it stops on 5 or
     * leaves after its last value. */
    TEST_ASSERT_EQUAL_UINT64(5, test_vars.ctr.v);
    test_vars.abort.v = 0;
}

/* The single-participant barrier passes straight through, twice. */
static void test_barrier_single_participant(void)
{
    test_vars.abort.v = 0;
    test_vars.bar_count.v = 0;
    test_vars.bar_sense.v = 0;
    struct coh_env env = test_env();
    struct coh_result res = {0};
    uint64_t sense = 0;
    TEST_ASSERT_EQUAL_INT(COH_WAIT_OK, coh_barrier_wait(&test_vars.bar_count.v,
                          &test_vars.bar_sense.v, 1, &sense, &env, &res));
    TEST_ASSERT_EQUAL_INT(COH_WAIT_OK, coh_barrier_wait(&test_vars.bar_count.v,
                          &test_vars.bar_sense.v, 1, &sense, &env, &res));
    TEST_ASSERT_EQUAL_UINT64(0, test_vars.bar_count.v);
    TEST_ASSERT_EQUAL_UINT64(0, test_vars.bar_sense.v);
    TEST_ASSERT_EQUAL_UINT64(0, res.timeouts);
}

/* A waiter whose partner never arrives times out instead of hanging. */
static void test_barrier_times_out_alone(void)
{
    test_vars.abort.v = 0;
    test_vars.bar_count.v = 0;
    test_vars.bar_sense.v = 0;
    struct coh_env env = test_env();
    struct coh_result res = {0};
    uint64_t sense = 0;
    TEST_ASSERT_EQUAL_INT(COH_WAIT_TIMEOUT, coh_barrier_wait(&test_vars.bar_count.v,
                          &test_vars.bar_sense.v, 2, &sense, &env, &res));
    TEST_ASSERT_EQUAL_UINT64(1, res.timeouts);
    test_vars.abort.v = 0;
}

static void test_row_judgement(void)
{
    TEST_ASSERT_FALSE(coherency_row_fails(COH_P1, 0, 0, false));
    TEST_ASSERT_TRUE(coherency_row_fails(COH_P1, 1, 0, false));
    TEST_ASSERT_TRUE(coherency_row_fails(COH_P3, 1, 0, false));
    TEST_ASSERT_TRUE(coherency_row_fails(COH_P5, 0, 1, false));
    TEST_ASSERT_TRUE(coherency_row_fails(COH_P6, 2, 3, false));
    /* A weak P4 row fails even when clean; weak means nothing elsewhere. */
    TEST_ASSERT_FALSE(coherency_row_fails(COH_P4, 0, 0, false));
    TEST_ASSERT_TRUE(coherency_row_fails(COH_P4, 0, 0, true));
    TEST_ASSERT_TRUE(coherency_row_fails(COH_P4, 1, 0, false));
    /* Revision 3: an MP row whose reader observed nothing fails too. */
    TEST_ASSERT_TRUE(coherency_row_fails(COH_P1, 0, 0, true));
    TEST_ASSERT_TRUE(coherency_row_fails(COH_P2, 0, 0, true));
    TEST_ASSERT_FALSE(coherency_row_fails(COH_P3, 0, 0, true));
    /* S1 and S2 are sensitivity only. */
    TEST_ASSERT_FALSE(coherency_row_fails(COH_S1, 12345, 0, false));
    TEST_ASSERT_FALSE(coherency_row_fails(COH_S1, 0, 7, false));
    TEST_ASSERT_FALSE(coherency_row_fails(COH_S2, 999, 0, false));
    TEST_ASSERT_FALSE(coherency_row_fails(COH_S2, 0, 3, true));
}

static void test_iteration_counts(void)
{
    TEST_ASSERT_EQUAL_UINT64(1000000, coherency_iters(COH_P1, 1));
    TEST_ASSERT_EQUAL_UINT64(1000000, coherency_iters(COH_S1, 1));
    TEST_ASSERT_EQUAL_UINT64(100000, coherency_iters(COH_P3, 1));
    TEST_ASSERT_EQUAL_UINT64(100000, coherency_iters(COH_P5, 1));
    TEST_ASSERT_EQUAL_UINT64(1000000, coherency_iters(COH_P6, 1));
    TEST_ASSERT_EQUAL_UINT64(100000, coherency_iters(COH_S2, 1));
    TEST_ASSERT_EQUAL_UINT64(1000000, coherency_iters(COH_P4, 1));
    TEST_ASSERT_EQUAL_UINT64(100000, coherency_p4_target(1));
    TEST_ASSERT_EQUAL_UINT64(10000, coherency_p4_target(10));
    TEST_ASSERT_EQUAL_UINT64(1, coherency_p4_target(COH_MAX_SCALE));
    TEST_ASSERT_EQUAL_STRING("S2", coherency_pattern_name(COH_S2));
    TEST_ASSERT_EQUAL_UINT64(10000, coherency_iters(COH_P2, 100));
    TEST_ASSERT_EQUAL_UINT64(COH_MIN_ITERS, coherency_iters(COH_P3, COH_MAX_SCALE));
}

/* ------------------------------------------------------------------------
 * Multi-CPU runs
 * ------------------------------------------------------------------------ */

/*
 * Bounded wait for test_regs_every_cpu_reports (#1260).
 *
 * coherency_regs_collect() starts a task pinned to each other CPU and waits
 * for each with a 120 s cap (COH_CAP_SECONDS), which is longer than what is
 * left of the suite's QEMU timeout. One WORK_STEALING=ON suite run stopped
 * in this test with no output until that timeout (#1260), so nothing showed
 * which task had not run, or why.
 *
 * The test therefore runs the collect in its own task ("regs_col", pinned
 * to the test's CPU, the CPU the old test collected from) and waits for it
 * with a bound of REGS_BOUND_MS. If the collect returns in time the checks
 * are exactly the old ones, on the same result. Past the bound the test:
 *
 *  1. prints every CPU's state (current task, tick, schedule() and
 *     idle-loop counts, time since its last tick), the collector's state
 *     (state, assigned CPU, on_cpu, switches, and its sleep deadline
 *     relative to now if it is sleeping), every live task, and each run
 *     queue (scheduler_dump);
 *  2. ends each coh_r worker that is READY and has never run (switches ==
 *     0) with scheduler_terminate_task(), the same call coh_remote_abandon()
 *     makes for such a worker; coh_wait_done() treats a TERMINATED worker
 *     as finished and returns after its 1 s grace;
 *  3. waits up to REGS_RECLAIM_WAIT_MS more for the collect to return;
 *  4. fails: on "did not return within the bound" if it returned, and
 *     otherwise on "abandoned", leaving the collector running (it exits
 *     when coh_wait_done's own 120 s cap or the worker lets it).
 *
 * The test task waits with yield() and the hardware counter
 * (regs_wait_done), never with task_sleep_ms(): a sleep is the primitive
 * whose lost wake-up is one of the stalls being bounded (mutation C, the
 * collector never woken from its 1 ms sleep), and the waiter must not
 * depend on it. A yield needs only that the test's CPU keeps scheduling.
 *
 * So the test fails within REGS_BOUND_MS + REGS_RECLAIM_WAIT_MS (about
 * 24 s) whatever stalled (a worker that never ran, a worker stuck running,
 * a collector never woken from its 1 ms sleep, a lost wake-up of any
 * sleeper on the test's CPU), as long as the test's own CPU still
 * schedules the test task; if that CPU stops scheduling, the test stops
 * with it, as before. A worker that is running, or that has run and was
 * preempted, is reported but never ended.
 *
 * Run tags: each run of the test takes a new run id (regs_run) and passes
 * it to its collector. The collector collects into its own stack buffer
 * and publishes the result (copy, count and regs_col_done = its run id)
 * under regs_lock only if regs_run still equals its id; the test sets
 * regs_run under the same lock before it starts the collector, and waits
 * for regs_col_done == its own id. So a collector abandoned by an earlier
 * run (or iteration, under TEST_REPEAT) that returns late finds a newer
 * regs_run and publishes nothing: it cannot satisfy a later run's wait or
 * overwrite its result.
 *
 * What an abandoned collector leaves behind: it is still inside
 * coherency_regs_collect(), so the coherency module's g_busy stays set
 * until it returns, and when its own 120 s cap abandons a worker that is
 * still running it sets g_dirty, which refuses every later coherency run
 * ("reboot first"). Coherency tests that run after an abandon can
 * therefore fail on "another run is in progress" or on g_dirty; the
 * abandon line says so. Those later failures follow from the first one.
 */
#define REGS_BOUND_MS         20000u
#define REGS_RECLAIM_WAIT_MS  4000u

static struct coh_cpu_regs regs_col_regs[MAX_CPUS];  /* under regs_lock */
static int regs_col_n;                                  /* under regs_lock */
static volatile uint32_t regs_col_done;  /* run id of the published result */
static uint32_t regs_run;                /* current run id, under regs_lock */
static DEFINE_SPINLOCK(regs_lock);
static uint32_t regs_nvictim;
static struct task *regs_victim[MAX_CPUS];
static uint32_t regs_victim_gen[MAX_CPUS];

static void regs_col_entry(void *arg)
{
    uint32_t run = (uint32_t)(uintptr_t)arg;
    struct coh_cpu_regs mine[MAX_CPUS];
    memset(mine, 0, sizeof(mine));
    int n = coherency_regs_collect(mine, false);
    irq_flags_t f = spin_lock_irqsave(&regs_lock);
    uint32_t current = regs_run;
    bool published = current == run;
    if (published) {
        memcpy(regs_col_regs, mine, sizeof(regs_col_regs));
        regs_col_n = n;
        __atomic_store_n(&regs_col_done, run, __ATOMIC_RELEASE);
    }
    spin_unlock_irqrestore(&regs_lock, f);
    /* Print after the unlock: no UART output with regs_lock held and IRQs
     * masked. `current` is the run id read under the lock. */
    if (!published) {
        uart_printf("[regs_bound] collector of run %u returned after run %u "
                    "began; result dropped\r\n", (unsigned)run,
                    (unsigned)current);
    }
    task_exit();
}

static bool regs_is_worker(const struct task *t)
{
    return t->id != 0 && strncmp(t->name, "coh_r", 5) == 0;
}

static void regs_print_task(const char *when, const char *what,
                            const struct task *t, uint64_t now)
{
    uint64_t wake = t->wake_time_ns;   /* CNTPCT deadline while sleeping */
    long long wake_us = 0;
    if (wake != 0) {
        wake_us = wake >= now ? test_wait_us_between(now, wake)
                              : -test_wait_us_between(wake, now);
    }
    uart_printf("[regs_bound] %s: %s %s id=%u state=%u prio=%u eff=%u "
                "assigned_cpu=%u affinity=%u on_cpu=%u switches=%llu "
                "sleeping=%u wake_in_us=%lld\r\n", when, what, t->name,
                (unsigned)t->id, (unsigned)t->state, (unsigned)t->priority,
                (unsigned)t->effective_priority, (unsigned)t->assigned_cpu,
                (unsigned)t->cpu_affinity, (unsigned)t->on_cpu,
                (unsigned long long)t->switches, wake != 0 ? 1u : 0u,
                wake_us);
}

static void regs_dump(const char *when, const struct task *col)
{
    uint64_t now = timer_get_count();
    for (uint32_t c = 0; c < cpu_count && c < MAX_CPUS; c++) {
        struct task *cur = task_current_on_cpu(c);
        uint64_t last = sched_last_tick_cntpct(c);
        uart_printf("[regs_bound] %s: cpu%u current=%s tick=%u schedule=%u "
                    "idle_loops=%u last_tick_age_us=%lld\r\n", when,
                    (unsigned)c, cur ? cur->name : "(none)",
                    (unsigned)sched_diag[c].tick, (unsigned)sched_diag[c].schedule,
                    (unsigned)sched_diag[c].idle_loops,
                    last ? test_wait_us_between(last, now) : -1ll);
    }
    regs_print_task(when, "collector", col, now);
    for (uint32_t i = 0; i < MAX_TASKS; i++) {
        struct task *t = task_slot(i);
        if (t && t->id != 0 && t != col) {
            regs_print_task(when, regs_is_worker(t) ? "worker" : "task", t,
                            now);
        }
    }
    scheduler_dump();
}

/* READY, never run, and not the current task of the CPU it is queued on:
 * the case coh_remote_abandon() reclaims. A worker that ran and was
 * preempted (switches > 0) is not ended. */
static bool regs_worker_never_ran(const struct task *t)
{
    if (__atomic_load_n(&t->state, __ATOMIC_ACQUIRE) != TASK_READY ||
        t->switches != 0) {
        return false;
    }
    uint32_t c = t->assigned_cpu;
    return c < cpu_count && task_current_on_cpu(c) != t;
}

/* Wait for the collector of run `run` to publish, for at most `ms`.
 * yield() and the hardware counter only: no sleep queue (see above). */
static bool regs_wait_done(uint32_t run, uint32_t ms)
{
    uint64_t start = timer_get_count();
    uint64_t limit = timer_get_frequency() / 1000u * ms;
    while (__atomic_load_n(&regs_col_done, __ATOMIC_ACQUIRE) != run) {
        if (timer_get_count() - start >= limit) {
            return false;
        }
        yield();
    }
    return true;
}

static void test_regs_every_cpu_reports(void)
{
    struct coh_cpu_regs *regs = regs_col_regs;

    irq_flags_t lf = spin_lock_irqsave(&regs_lock);
    uint32_t run = regs_run + 1u;
    if (run == 0u) {
        run = 1u;   /* 0 means "nothing published" */
    }
    regs_run = run;
    regs_col_n = -1;
    __atomic_store_n(&regs_col_done, 0u, __ATOMIC_RELEASE);
    spin_unlock_irqrestore(&regs_lock, lf);
    regs_nvictim = 0;
    uint32_t here = cpu_id();
    struct task *col = task_create("regs_col", regs_col_entry,
                                   (void *)(uintptr_t)run);
    TEST_ASSERT_NOT_NULL(col);
    task_set_affinity(col, here);
    scheduler_add_task_to_cpu(col, here);

    bool in_time = regs_wait_done(run, REGS_BOUND_MS);
    bool returned = in_time;
    if (!in_time) {
        uart_printf("[regs_bound] coherency_regs_collect has not returned "
                    "after %u ms\r\n", (unsigned)REGS_BOUND_MS);
        regs_dump("at bound", col);
        for (uint32_t i = 0; i < MAX_TASKS && regs_nvictim < MAX_CPUS; i++) {
            struct task *t = task_slot(i);
            if (t && regs_is_worker(t) && regs_worker_never_ran(t)) {
                uart_printf("[regs_bound] ending %s (READY on cpu%u, never "
                            "ran)\r\n", t->name, (unsigned)t->assigned_cpu);
                regs_victim[regs_nvictim] = t;
                regs_victim_gen[regs_nvictim] = t->generation;
                regs_nvictim++;
                scheduler_terminate_task(t);
            }
        }
        returned = regs_wait_done(run, REGS_RECLAIM_WAIT_MS);
        if (!returned) {
            regs_dump("abandoned", col);
            uart_printf("[regs_bound] collect abandoned after %u ms more; "
                        "regs_col (run %u) left running. It keeps the "
                        "coherency module busy (g_busy) until it returns and "
                        "sets g_dirty if its own cap abandons a running "
                        "worker, so later coherency tests may fail on "
                        "\"another run is in progress\" or \"reboot "
                        "first\"\r\n",
                        (unsigned)REGS_RECLAIM_WAIT_MS, (unsigned)run);
        }
    }
    if (returned) {
        if (test_wait_task_terminated("regs_col exit", col,
                                      TEST_WAIT_S(1)) >= 0) {
            task_destroy(col);
        }
        for (uint32_t i = 0; i < regs_nvictim; i++) {
            (void)task_destroy_gen(regs_victim[i], regs_victim_gen[i]);
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(returned,
        "coherency_regs_collect abandoned: no return within the bound plus "
        "the reclaim wait (state above, [regs_bound])");
    TEST_ASSERT_TRUE_MESSAGE(in_time,
        "coherency_regs_collect did not return within the bound "
        "(state above, [regs_bound])");
    int n = regs_col_n;
    TEST_ASSERT_EQUAL_INT((int)cpu_count, n);
    coherency_regs_print(uart_printf, regs, cpu_count);

    uint64_t midr;
    uint64_t el;
    __asm__ volatile("mrs %0, midr_el1" : "=r"(midr));
    __asm__ volatile("mrs %0, CurrentEL" : "=r"(el));
    for (uint32_t c = 0; c < cpu_count; c++) {
        TEST_ASSERT_TRUE(regs[c].valid);
        TEST_ASSERT_EQUAL_UINT32(c, regs[c].ran_on);
        TEST_ASSERT_EQUAL_HEX64(midr, regs[c].midr);
        TEST_ASSERT_EQUAL_UINT64((el >> 2) & 3u, regs[c].current_el);
        TEST_ASSERT_TRUE(regs[c].sctlr_el1 != 0 || regs[c].current_el == 2);
        TEST_ASSERT_TRUE(regs[c].ncache >= 1);
#if defined(PLATFORM_QEMU_VIRT)
        /* The IMPLEMENTATION DEFINED reads are compiled out for QEMU. */
        TEST_ASSERT_FALSE(regs[c].impdef_read);
#endif
        for (uint32_t d = 0; d < c; d++) {
            TEST_ASSERT_TRUE((regs[c].mpidr & 0xFFFFFFull) != (regs[d].mpidr & 0xFFFFFFull));
        }
    }
}

#if COH_MP_ACCEPT_HELD
/* *in_time: after one of up to `passes` passes of the MP rows, fewer than half
 * of all rows so far were held. `held` is the count of the first pass, already
 * made, of `rows`. A busy host holds back the virtual CPUs in one pass and not
 * in the next (#1775). Judging the sum, not each pass alone, keeps a fault that
 * holds a little over half of the rows from passing by one lucky pass. */
static void check_readers_start(const struct coh_run_opts *opts, uint32_t rows,
                                uint32_t held, uint32_t passes, bool *in_time)
{
    static struct coh_summary again;
    *in_time = 2u * held < rows;
    for (uint32_t i = 1; i < passes && !*in_time; i++) {
        cap_reset();
        int rc = coherency_litmus_run_opts(opts, cap_out, &again);
        TEST_ASSERT_EQUAL_INT(0, rc);
        TEST_ASSERT_EQUAL_UINT32(rows, again.rows);
        held += again.mp_held_rows;
        *in_time = 2u * held < (i + 1u) * rows;
        uart_printf("[INFO] coherency litmus: pass %u, MP held rows %u of %u, "
                    "%u of %u so far\r\n",
                    (unsigned)(i + 1u), (unsigned)again.mp_held_rows, (unsigned)rows,
                    (unsigned)held, (unsigned)((i + 1u) * rows));
    }
}
#endif

static void test_litmus_patterns_pass(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2+ CPUs");
    }
    static struct coh_summary sum;
    cap_reset();
    uint64_t t0 = timer_get_count();
    struct coh_run_opts opts = {
        .scale = TEST_COH_SCALE,
        .patterns = COH_PAT_ALL,
        .inject = COH_INJECT_NONE,
        .timeout_ms = 0,
        .p4_target = TEST_COH_P4_TARGET,
    };
    int rc = coherency_litmus_run_opts(&opts, cap_out, &sum);
    uint64_t ms = (timer_get_count() - t0) * 1000u / timer_get_frequency();
    uart_printf("[INFO] coherency litmus scale %u: %u rows in %llu ms\r\n",
                (unsigned)TEST_COH_SCALE, (unsigned)sum.rows, (unsigned long long)ms);

    uint32_t pairs = cpu_count * (cpu_count - 1);
    /* P1 P2 P3 P5 S1 S2 per pair, P4 per writer, one P6. */
    TEST_ASSERT_EQUAL_UINT32(6u * pairs + cpu_count + 1u, sum.rows);
    for (int p = COH_P1; p <= COH_P6; p++) {
        TEST_ASSERT_MESSAGE(sum.forbidden[p] == 0, coherency_pattern_name(p));
        TEST_ASSERT_MESSAGE(sum.timeouts[p] == 0, coherency_pattern_name(p));
    }
    /* P4 coverage: every reader of every row saw writes land. */
    TEST_ASSERT_EQUAL_UINT32(0, sum.p4_weak_rows);
    TEST_ASSERT_TRUE(sum.p4_min_straddles > 0);
    /* MP progress: every P1/P2/S1 reader observed its row in progress. */
    TEST_ASSERT_EQUAL_UINT32(0, sum.mp_weak_rows);
    TEST_ASSERT_EQUAL_UINT32(3u * pairs, cap.mp_rows);
    /* #1230 hold: every MP row says whether its writer waited, and the run
     * counts held rows. Only the QEMU build accepts one; on hardware a held
     * row is weak (so the line above already fails), and none is expected. */
    TEST_ASSERT_EQUAL_UINT32(3u * pairs, cap.mp_held_col);
    TEST_ASSERT_EQUAL_UINT32(1, cap.held_lines);
    TEST_ASSERT_EQUAL_UINT32(sum.mp_held_rows, cap.held_line_n);
    TEST_ASSERT_EQUAL_UINT32(sum.mp_held_rows, cap.mp_held);
#if !COH_MP_ACCEPT_HELD
    TEST_ASSERT_EQUAL_UINT32(0, sum.mp_held_rows);
#else
    /* QEMU: held rows are the #1230 stall, up to 23 of 36 on a loaded host.
     * Readers that start late as a rule are something else, which the hold
     * must not hide: over several passes they hold half of the rows or more.
     * Judged at the end. */
#endif
    uart_printf("[INFO] coherency litmus: MP held rows %u of %u (%s)\r\n",
                (unsigned)sum.mp_held_rows, (unsigned)(3u * pairs),
                COH_MP_ACCEPT_HELD ? "accepted on this build" : "weak on this build");
    TEST_ASSERT_EQUAL_UINT64(TEST_COH_P4_TARGET, sum.p4_target);
    TEST_ASSERT_EQUAL_UINT32(0, sum.failed_rows);
    TEST_ASSERT_EQUAL_INT(0, rc);
    /* Output shape shared with the C1 harness. */
    TEST_ASSERT_EQUAL_UINT32(pairs, cap.s2_rows);
    TEST_ASSERT_EQUAL_UINT32(cpu_count, cap.p4_rows);
    TEST_ASSERT_EQUAL_UINT32(0, cap.p4_weak);
    TEST_ASSERT_EQUAL_UINT32(pairs, cap.sens);
    TEST_ASSERT_EQUAL_UINT32(0, cap.sens_bad);
    TEST_ASSERT_EQUAL_UINT32(1, cap.pass_lines);
    TEST_ASSERT_EQUAL_UINT32(0, cap.fail_lines);
    /* #1204: per-row timing is off unless asked for. */
    TEST_ASSERT_EQUAL_UINT32(0, cap.rowt);
    /* S1 / S2 per-pair counts add up to the pattern totals. */
    uint64_t s1 = 0;
    uint64_t s2 = 0;
    for (uint32_t a = 0; a < cpu_count; a++) {
        for (uint32_t b = 0; b < cpu_count; b++) {
            s1 += sum.s1_pair[a][b];
            s2 += sum.s2_pair[a][b];
        }
    }
    TEST_ASSERT_EQUAL_UINT64(sum.forbidden[COH_S1], s1);
    TEST_ASSERT_EQUAL_UINT64(sum.forbidden[COH_S2], s2);
    /* S1 and S2: reported only. */
    uart_printf("[INFO] coherency S1 relaxed outcomes: %llu, timeouts %llu; "
                "S2 relaxed outcomes: %llu, timeouts %llu (not judged)\r\n",
                (unsigned long long)sum.forbidden[COH_S1],
                (unsigned long long)sum.timeouts[COH_S1],
                (unsigned long long)sum.forbidden[COH_S2],
                (unsigned long long)sum.timeouts[COH_S2]);
#if COH_MP_ACCEPT_HELD
    opts.patterns = COH_PAT_BIT(COH_P1) | COH_PAT_BIT(COH_P2) | COH_PAT_BIT(COH_S1);
    bool in_time;
    check_readers_start(&opts, 3u * pairs, sum.mp_held_rows, 10u, &in_time);
    TEST_ASSERT_TRUE_MESSAGE(in_time, "readers start late as a rule");
#endif
}

#if COH_MP_ACCEPT_HELD
/* The other side of the check above (#1775): every reader late, every pass. */
static void test_litmus_late_readers_stay_late(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2+ CPUs");
    }
    const struct coh_run_opts opts = {
        .scale = TEST_COH_INJECT_SCALE,
        .patterns = COH_PAT_BIT(COH_P1),
        .inject = COH_INJECT_MP_LATE_READER,
    };
    const uint32_t rows = cpu_count * (cpu_count - 1);
    bool in_time;
    check_readers_start(&opts, rows, rows, 3u, &in_time);
    TEST_ASSERT_FALSE(in_time);
}
#endif

/* ------------------------------------------------------------------------
 * #1204 per-row timing (`coherency litmus [scale] rowtime`)
 * ------------------------------------------------------------------------ */

/* Jetson Orin: CPUs 0-3 are Aff2 0, CPUs 4-5 (0x10200, 0x10300) Aff2 1.
 * Pi 5 (one cluster, MT bit set) is Aff2 0 throughout. */
static void test_rowtime_cluster_from_mpidr(void)
{
    static const uint64_t jetson[6] = { 0x000, 0x100, 0x200, 0x300, 0x10200, 0x10300 };
    static const uint32_t want[6] = { 0, 0, 0, 0, 1, 1 };
    for (int i = 0; i < 6; i++) {
        TEST_ASSERT_EQUAL_UINT32(want[i], coherency_cpu_cluster(jetson[i]));
    }
    TEST_ASSERT_EQUAL_UINT32(0, coherency_cpu_cluster(0x81000300ull));
    TEST_ASSERT_EQUAL_UINT32(0, coherency_cpu_cluster(0x80000100ull));
}

static void test_rowtime_row_class(void)
{
    uint32_t self[2] = { 0, 0 };
    uint32_t bad[2] = { 0, MAX_CPUS };
    uint32_t three[3] = { 0, 1, 2 };
    TEST_ASSERT_EQUAL_STRING("same", coherency_row_class(self, 2));
    TEST_ASSERT_EQUAL_STRING("unknown", coherency_row_class(bad, 2));
    TEST_ASSERT_EQUAL_STRING("all", coherency_row_class(three, 3));
    if (cpu_count >= 2) {
        uint32_t pair[2] = { 0, 1 };
        bool same = coherency_cpu_cluster(cpu_logical_map[0]) ==
                    coherency_cpu_cluster(cpu_logical_map[1]);
        TEST_ASSERT_EQUAL_STRING(same ? "same" : "cross", coherency_row_class(pair, 2));
    }
}

/* Quiet sink for the rowtime run: counts, prints nothing, so the default
 * suite output gains only this test's result line. */
static struct {
    uint32_t header;
    uint32_t rows;              /* ROWT lines */
    uint32_t same, cross, all;
    uint32_t bad;               /* ROWT lines missing a field */
    uint32_t p3, p6;
} rt;

static int rt_out(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = uart_vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (strncmp(buf, "# rowtime:", 10) == 0) {
        rt.header++;
    } else if (strncmp(buf, "ROWT ", 5) == 0) {
        rt.rows++;
        if (strstr(buf, " cpus=") == NULL || strstr(buf, " us=") == NULL) {
            rt.bad++;
        }
        if (strstr(buf, " class=same ") != NULL) {
            rt.same++;
        } else if (strstr(buf, " class=cross ") != NULL) {
            rt.cross++;
        } else if (strstr(buf, " class=all ") != NULL) {
            rt.all++;
        } else {
            rt.bad++;
        }
        if (strncmp(buf, "ROWT pat=P3 ", 12) == 0) {
            rt.p3++;
        } else if (strncmp(buf, "ROWT pat=P6 ", 12) == 0) {
            rt.p6++;
        }
    }
    return n;
}

static void test_rowtime_one_line_per_row(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2+ CPUs");
    }
    static struct coh_summary sum;
    memset(&rt, 0, sizeof(rt));
    struct coh_run_opts opts = {
        .scale = TEST_COH_INJECT_SCALE,
        .patterns = COH_PAT_BIT(COH_P3) | COH_PAT_BIT(COH_P6),
        .inject = COH_INJECT_NONE,
        .row_timing = true,
    };
    int rc = coherency_litmus_run_opts(&opts, rt_out, &sum);
    uint32_t pairs = cpu_count * (cpu_count - 1);
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_UINT32(1, rt.header);
    TEST_ASSERT_EQUAL_UINT32(sum.rows, rt.rows);
    TEST_ASSERT_EQUAL_UINT32(pairs + 1u, rt.rows);
    TEST_ASSERT_EQUAL_UINT32(0, rt.bad);
    TEST_ASSERT_EQUAL_UINT32(pairs, rt.p3);
    TEST_ASSERT_EQUAL_UINT32(1, rt.p6);
    TEST_ASSERT_EQUAL_UINT32(pairs, rt.same + rt.cross);
    TEST_ASSERT_EQUAL_UINT32(1, rt.all);
    /* Expected cross-cluster pair count from the MPIDRs. */
    uint32_t cross = 0;
    for (uint32_t a = 0; a < cpu_count; a++) {
        for (uint32_t b = 0; b < cpu_count; b++) {
            if (a != b && coherency_cpu_cluster(cpu_logical_map[a]) !=
                              coherency_cpu_cluster(cpu_logical_map[b])) {
                cross++;
            }
        }
    }
    TEST_ASSERT_EQUAL_UINT32(cross, rt.cross);
}

/* ------------------------------------------------------------------------
 * Fault injection: a failing row reaches the FAIL verdict
 * ------------------------------------------------------------------------ */

/* Runs @patterns with @inject and checks the shared end of every injected
 * run: return code 1, @failed_rows failed rows and the matching verdict. */
static void run_injected(uint32_t patterns, enum coh_inject inject, uint32_t failed_rows,
                         struct coh_summary *sum)
{
    struct coh_run_opts opts = {
        .scale = TEST_COH_INJECT_SCALE,
        .patterns = patterns,
        .inject = inject,
    };
    cap_reset();
    uint64_t t0 = timer_get_count();
    int rc = coherency_litmus_run_opts(&opts, cap_out, sum);
    uart_printf("[INFO] coherency inject %d: %u rows, %u failed, %llu ms\r\n", (int)inject,
                (unsigned)sum->rows, (unsigned)sum->failed_rows,
                (unsigned long long)((timer_get_count() - t0) * 1000u / timer_get_frequency()));

    char want[48];
    uart_snprintf(want, sizeof(want), "coherency: FAIL (%u rows)", (unsigned)failed_rows);
    TEST_ASSERT_EQUAL_INT(1, rc);
    TEST_ASSERT_EQUAL_UINT32(failed_rows, sum->failed_rows);
    TEST_ASSERT_EQUAL_UINT32(1, cap.fail_lines);
    TEST_ASSERT_EQUAL_UINT32(0, cap.pass_lines);
    TEST_ASSERT_EQUAL_STRING(want, cap.verdict);
    TEST_ASSERT_EQUAL_UINT32(0, cap.sens);      /* S1/S2 did not run */
}

/* P3 predicate through the real T0: a partner that never stores y and
 * reports x as r - 1 makes every round forbidden on every pair. */
static void test_inject_p3_stale_partner_fails(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2+ CPUs");
    }
    static struct coh_summary sum;
    uint32_t pairs = cpu_count * (cpu_count - 1);
    run_injected(COH_PAT_BIT(COH_P3), COH_INJECT_P3_STALE_PARTNER, pairs, &sum);
    TEST_ASSERT_EQUAL_UINT32(pairs, sum.rows);
    TEST_ASSERT_EQUAL_UINT64((uint64_t)pairs * coherency_iters(COH_P3, TEST_COH_INJECT_SCALE),
                             sum.forbidden[COH_P3]);
    TEST_ASSERT_EQUAL_UINT64(0, sum.timeouts[COH_P3]);
}

/* P4 b < a predicate through the real readers: a descending writer. */
static void test_inject_p4_descending_writer_fails(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2+ CPUs");
    }
    static struct coh_summary sum;
    run_injected(COH_PAT_BIT(COH_P4), COH_INJECT_P4_DESCENDING, cpu_count, &sum);
    TEST_ASSERT_EQUAL_UINT32(cpu_count, sum.rows);
    /* Every reader straddled the target, and with values going down every
     * straddle is b < a. */
    TEST_ASSERT_EQUAL_UINT32(0, sum.p4_weak_rows);
    TEST_ASSERT_TRUE(sum.forbidden[COH_P4] >= (uint64_t)cpu_count * (cpu_count - 1u));
    TEST_ASSERT_EQUAL_UINT64(0, sum.timeouts[COH_P4]);
    TEST_ASSERT_EQUAL_UINT32(cpu_count, cap.p4_rows);
}

/* A P4 row with a reader that saw no straddle is weak, and weak fails. */
static void test_inject_p4_weak_row_fails(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2+ CPUs");
    }
    static struct coh_summary sum;
    run_injected(COH_PAT_BIT(COH_P4), COH_INJECT_P4_NO_WRITES, cpu_count, &sum);
    TEST_ASSERT_EQUAL_UINT32(cpu_count, sum.rows);
    TEST_ASSERT_EQUAL_UINT32(cpu_count, sum.p4_weak_rows);
    TEST_ASSERT_EQUAL_UINT64(0, sum.p4_min_straddles);
    /* Weak alone fails the row: nothing forbidden, nothing timed out. */
    TEST_ASSERT_EQUAL_UINT64(0, sum.forbidden[COH_P4]);
    TEST_ASSERT_EQUAL_UINT64(0, sum.timeouts[COH_P4]);
    TEST_ASSERT_EQUAL_UINT32(cpu_count, cap.p4_rows);
    TEST_ASSERT_EQUAL_UINT32(cpu_count, cap.p4_weak);
}

/* P6 final-sum check: a sum that starts one too high is one forbidden. */
static void test_inject_p6_sum_offset_fails(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2+ CPUs");
    }
    static struct coh_summary sum;
    run_injected(COH_PAT_BIT(COH_P6), COH_INJECT_P6_SUM_OFFSET, 1, &sum);
    TEST_ASSERT_EQUAL_UINT32(1, sum.rows);
    TEST_ASSERT_EQUAL_UINT64(1, sum.forbidden[COH_P6]);
    TEST_ASSERT_EQUAL_UINT64(0, sum.timeouts[COH_P6]);
}

/*
 * Revision 3 end to end: flag and data preloaded with another row's final
 * values and a silent writer (a stale line that never updates). Before
 * revision 3 every such P2 row passed at 0 ms; now each one times out and
 * is weak, and the run fails. A 50 ms no-progress budget keeps it short.
 */
static void test_inject_mp_stale_flag_fails(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2+ CPUs");
    }
    static struct coh_summary sum;
    uint32_t pairs = cpu_count * (cpu_count - 1);
    struct coh_run_opts opts = {
        .scale = TEST_COH_INJECT_SCALE,
        .patterns = COH_PAT_BIT(COH_P2),
        .inject = COH_INJECT_MP_STALE_FLAG,
        .timeout_ms = 50,
    };
    cap_reset();
    uint64_t t0 = timer_get_count();
    int rc = coherency_litmus_run_opts(&opts, cap_out, &sum);
    uart_printf("[INFO] coherency inject %d: %u rows, %u failed, %llu ms\r\n",
                (int)COH_INJECT_MP_STALE_FLAG, (unsigned)sum.rows, (unsigned)sum.failed_rows,
                (unsigned long long)((timer_get_count() - t0) * 1000u / timer_get_frequency()));
    char want[48];
    uart_snprintf(want, sizeof(want), "coherency: FAIL (%u rows)", (unsigned)pairs);
    TEST_ASSERT_EQUAL_INT(1, rc);
    TEST_ASSERT_EQUAL_UINT32(pairs, sum.rows);
    TEST_ASSERT_EQUAL_UINT32(pairs, sum.failed_rows);
    TEST_ASSERT_EQUAL_UINT64(pairs, sum.timeouts[COH_P2]);
    TEST_ASSERT_EQUAL_UINT64(0, sum.forbidden[COH_P2]);
    TEST_ASSERT_EQUAL_UINT32(pairs, sum.mp_weak_rows);
    TEST_ASSERT_EQUAL_UINT32(pairs, cap.mp_rows);
    TEST_ASSERT_EQUAL_STRING(want, cap.verdict);
}

/*
 * #1230 regression. COH_INJECT_MP_LATE_READER keeps every P1/P2/S1 reader
 * away for COH_LATE_READER_MS after the start barrier, far longer than a
 * whole row at this scale: what a stalled reader vCPU looks like to the
 * litmus. Without the hold (the pre-fix writer) the
 * reader sees only the final value and its row is weak, the signature of
 * the QEMU failures (forbidden 0, timeouts 0, observed=0).
 */
static void test_inject_mp_late_reader_without_hold_is_weak(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2+ CPUs");
    }
    static struct coh_summary sum;
    uint32_t pairs = cpu_count * (cpu_count - 1);
    struct coh_run_opts opts = {
        .scale = TEST_COH_INJECT_SCALE,
        .patterns = COH_PAT_BIT(COH_P1),
        .inject = COH_INJECT_MP_LATE_READER,
        .mp_no_hold = true,
    };
    cap_reset();
    int rc = coherency_litmus_run_opts(&opts, cap_out, &sum);
    TEST_ASSERT_EQUAL_INT(1, rc);
    TEST_ASSERT_EQUAL_UINT32(pairs, sum.rows);
    TEST_ASSERT_EQUAL_UINT64(0, sum.forbidden[COH_P1]);
    TEST_ASSERT_EQUAL_UINT64(0, sum.timeouts[COH_P1]);
    /* A writer stalled for the whole delay can let a row through;
     * most rows must still be weak. */
    TEST_ASSERT_TRUE(sum.mp_weak_rows * 2u > pairs);
    TEST_ASSERT_EQUAL_UINT32(sum.mp_weak_rows, sum.failed_rows);
    TEST_ASSERT_EQUAL_UINT32(1, cap.fail_lines);
    /* No hold, so no held column and no held-rows line. */
    TEST_ASSERT_EQUAL_UINT32(0, sum.mp_held_rows);
    TEST_ASSERT_EQUAL_UINT32(0, cap.mp_held_col);
    TEST_ASSERT_EQUAL_UINT32(0, cap.held_lines);
}

/*
 * The same late readers with the hold (the default): the writers wait at
 * index n - 1 and every reader observes the row in progress, so no row is
 * weak for want of an observation, but the rows are held: the writer
 * records that it waited, the row prints held=1 and the run counts it.
 * @accept is the judgement in force: accepted (the QEMU build, or forced),
 * the run passes; not accepted (every hardware build, or forced), every
 * held row is weak and the run fails, as the same reader did before the
 * hold. A writer the vCPU host stalls for the whole delay can let a row go
 * unheld; most rows must be held.
 * P1 only, like the run above (each row costs COH_LATE_READER_MS, and the
 * suite runs close to TEST_TIMEOUT, #1446): the hold is the same code after
 * all three store loops, test_mp_writer_hold covers each kind, and
 * test_litmus_patterns_pass runs P1, P2 and S1 with the hold.
 */
static void late_reader_held_run(enum coh_mp_held policy, bool accept)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2+ CPUs");
    }
    static struct coh_summary sum;
    uint32_t pairs = cpu_count * (cpu_count - 1);
    struct coh_run_opts opts = {
        .scale = TEST_COH_INJECT_SCALE,
        .patterns = COH_PAT_BIT(COH_P1),
        .inject = COH_INJECT_MP_LATE_READER,
        .mp_held = policy,
    };
    cap_reset();
    int rc = coherency_litmus_run_opts(&opts, cap_out, &sum);
    TEST_ASSERT_EQUAL_UINT32(pairs, sum.rows);
    TEST_ASSERT_EQUAL_UINT32(pairs, cap.mp_rows);
    TEST_ASSERT_EQUAL_UINT32(pairs, cap.mp_held_col);
    TEST_ASSERT_TRUE(sum.mp_held_rows * 2u > pairs);
    TEST_ASSERT_EQUAL_UINT32(sum.mp_held_rows, cap.mp_held);
    TEST_ASSERT_EQUAL_UINT32(1, cap.held_lines);
    TEST_ASSERT_EQUAL_UINT32(sum.mp_held_rows, cap.held_line_n);
    for (int p = COH_P1; p <= COH_P6; p++) {
        TEST_ASSERT_MESSAGE(sum.forbidden[p] == 0, coherency_pattern_name(p));
        TEST_ASSERT_MESSAGE(sum.timeouts[p] == 0, coherency_pattern_name(p));
    }
    if (accept) {
        TEST_ASSERT_EQUAL_INT(0, rc);
        TEST_ASSERT_EQUAL_UINT32(0, sum.mp_weak_rows);
        TEST_ASSERT_EQUAL_UINT32(0, sum.failed_rows);
        TEST_ASSERT_EQUAL_UINT32(1, cap.pass_lines);
    } else {
        TEST_ASSERT_EQUAL_INT(1, rc);
        TEST_ASSERT_EQUAL_UINT32(sum.mp_held_rows, sum.mp_weak_rows);
        TEST_ASSERT_EQUAL_UINT32(sum.mp_held_rows, sum.failed_rows);
        TEST_ASSERT_EQUAL_UINT32(1, cap.fail_lines);
    }
}

/* The build's own judgement: QEMU accepts held rows, hardware does not. */
static void test_inject_mp_late_reader_held_platform(void)
{
    late_reader_held_run(COH_MP_HELD_PLATFORM, COH_MP_ACCEPT_HELD != 0);
}

/* The other build's judgement, forced, so each build runs both. */
static void test_inject_mp_late_reader_held_other(void)
{
    if (COH_MP_ACCEPT_HELD != 0) {
        late_reader_held_run(COH_MP_HELD_WEAK, false);
    } else {
        late_reader_held_run(COH_MP_HELD_ACCEPT, true);
    }
}

/*
 * The hold does not let a reader that never observes the row in progress
 * through: COH_INJECT_MP_BLIND_READER never publishes the hold word, every
 * writer gives up after half the budget and stores index n, and every row
 * is weak and fails with no timeout and no forbidden outcome.
 */
static void test_inject_mp_blind_reader_fails(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2+ CPUs");
    }
    static struct coh_summary sum;
    uint32_t pairs = cpu_count * (cpu_count - 1);
    struct coh_run_opts opts = {
        .scale = TEST_COH_INJECT_SCALE,
        .patterns = COH_PAT_BIT(COH_P2),
        .inject = COH_INJECT_MP_BLIND_READER,
        .timeout_ms = 200,
    };
    cap_reset();
    int rc = coherency_litmus_run_opts(&opts, cap_out, &sum);
    char want[48];
    uart_snprintf(want, sizeof(want), "coherency: FAIL (%u rows)", (unsigned)pairs);
    TEST_ASSERT_EQUAL_INT(1, rc);
    TEST_ASSERT_EQUAL_UINT32(pairs, sum.rows);
    TEST_ASSERT_EQUAL_UINT32(pairs, sum.mp_weak_rows);
    TEST_ASSERT_EQUAL_UINT32(pairs, sum.failed_rows);
    TEST_ASSERT_EQUAL_UINT64(0, sum.forbidden[COH_P2]);
    TEST_ASSERT_EQUAL_UINT64(0, sum.timeouts[COH_P2]);
    TEST_ASSERT_EQUAL_STRING(want, cap.verdict);
    /* Every writer waited out the hold and the row says so. */
    TEST_ASSERT_EQUAL_UINT32(pairs, sum.mp_held_rows);
    TEST_ASSERT_EQUAL_UINT32(pairs, cap.mp_held);
}

/* Control for the injection runs: the same subsets with no fault pass. */
static void test_subset_without_injection_passes(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2+ CPUs");
    }
    static struct coh_summary sum;
    struct coh_run_opts opts = {
        .scale = TEST_COH_INJECT_SCALE,
        .patterns = COH_PAT_BIT(COH_P3) | COH_PAT_BIT(COH_P4) | COH_PAT_BIT(COH_P6),
        .inject = COH_INJECT_NONE,
    };
    cap_reset();
    int rc = coherency_litmus_run_opts(&opts, cap_out, &sum);
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_UINT32(0, sum.failed_rows);
    TEST_ASSERT_EQUAL_UINT32(cpu_count * (cpu_count - 1u) + cpu_count + 1u, sum.rows);
    TEST_ASSERT_EQUAL_UINT32(1, cap.pass_lines);
    TEST_ASSERT_EQUAL_STRING("coherency: PASS", cap.verdict);
}

static void test_negative_controls_report(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2+ CPUs");
    }
    struct coh_neg_summary sum;
    uint64_t t0 = timer_get_count();
    int rc = coherency_neg_run(TEST_COH_NEG_SCALE, uart_printf, &sum);
    uart_printf("[INFO] coherency neg scale %u: %llu ms\r\n", (unsigned)TEST_COH_NEG_SCALE,
                (unsigned long long)((timer_get_count() - t0) * 1000u / timer_get_frequency()));
    TEST_ASSERT_EQUAL_INT(0, rc);
    for (int c = 0; c < COH_NEG_COUNT; c++) {
        TEST_ASSERT_TRUE(sum.ran[c]);
    }
    for (int c = 0; c < COH_NEG_DCACHE_OFF; c++) {
        uart_printf("[INFO] coherency neg %c: P2 forbidden %llu timeouts %llu, "
                    "P4 forbidden %llu timeouts %llu (report only)\r\n", 'a' + c,
                    (unsigned long long)sum.forbidden[c][0],
                    (unsigned long long)sum.timeouts[c][0],
                    (unsigned long long)sum.forbidden[c][1],
                    (unsigned long long)sum.timeouts[c][1]);
    }
    uart_printf("[INFO] coherency neg c: loads/phase %llu, phase 1 stale %llu fresh %llu, "
                "phase 2 stale %llu fresh %llu, timeouts %llu (report only)\r\n",
                (unsigned long long)sum.dcoff_loads, (unsigned long long)sum.dcoff_p1_stale,
                (unsigned long long)sum.dcoff_p1_fresh, (unsigned long long)sum.dcoff_p2_stale,
                (unsigned long long)sum.dcoff_p2_fresh, (unsigned long long)sum.dcoff_timeouts);
    /* Mechanism check, not an outcome check: every C=0 load returned P0
     * or P1 (the line holds nothing else once phase 1 starts). */
    if (sum.dcoff_timeouts == 0) {
        TEST_ASSERT_EQUAL_UINT64(sum.dcoff_loads, sum.dcoff_p1_stale + sum.dcoff_p1_fresh);
        TEST_ASSERT_EQUAL_UINT64(sum.dcoff_loads, sum.dcoff_p2_stale + sum.dcoff_p2_fresh);
    }
    TEST_ASSERT_EQUAL_UINT64((uint64_t)cpu_count * (cpu_count - 1) * COH_DCOFF_LOADS,
                             sum.dcoff_loads);
    /* The aliases were installed with the requested attributes. */
    TEST_ASSERT_EQUAL_HEX64(0UL << 8, sum.alias_pte[COH_NEG_NONSHARE] & (3UL << 8));
    TEST_ASSERT_EQUAL_HEX64(3UL << 2, sum.alias_pte[COH_NEG_NONSHARE] & (7UL << 2));
    TEST_ASSERT_EQUAL_HEX64(2UL << 2, sum.alias_pte[COH_NEG_NONCACHE] & (7UL << 2));
    /* ...and torn down afterwards. */
    TEST_ASSERT_FALSE(vmm_is_mapped(COH_ALIAS_VA));
}

/*
 * A second `coherency neg` in the same boot takes new slots (rows never
 * reuse a line an earlier alias read touched) and still runs every control.
 */
static void test_negative_controls_rerun_uses_fresh_slots(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2+ CPUs");
    }
    struct coh_neg_summary sum;
    TEST_ASSERT_EQUAL_INT(0, coherency_neg_run(1000u, NULL, &sum));
    for (int c = 0; c < COH_NEG_COUNT; c++) {
        TEST_ASSERT_TRUE(sum.ran[c]);
    }
    TEST_ASSERT_FALSE(vmm_is_mapped(COH_ALIAS_VA));
}

int test_suite_coherency(void)
{
    uint64_t t0 = timer_get_count();
    UnityBegin("test_coherency.c");
    RUN_TEST(test_predicates_flag_forbidden_outcomes);
    RUN_TEST(test_row_tags);
    RUN_TEST(test_mp_check_rules);
    RUN_TEST(test_corr_check_rules);
    RUN_TEST(test_mp_reader_counts_synthetic_forbidden);
    RUN_TEST(test_mp_reader_times_out_without_progress);
    RUN_TEST(test_mp_reader_foreign_final_value_does_not_finish);
    RUN_TEST(test_mp_reader_publishes_seen_on_progress);
    RUN_TEST(test_mp_writer_hold);
    RUN_TEST(test_corr_reader_stops_on_done);
    RUN_TEST(test_corr_reader_ignores_foreign_done);
    RUN_TEST(test_corr_reader_times_out_without_writes);
    RUN_TEST(test_corr_writer_stop_rule);
    RUN_TEST(test_pingpong_counts_lost_step);
    RUN_TEST(test_barrier_single_participant);
    RUN_TEST(test_barrier_times_out_alone);
    RUN_TEST(test_row_judgement);
    RUN_TEST(test_iteration_counts);
    RUN_TEST(test_regs_every_cpu_reports);
    RUN_TEST(test_litmus_patterns_pass);
#if COH_MP_ACCEPT_HELD
    RUN_TEST(test_litmus_late_readers_stay_late);
#endif
    RUN_TEST(test_subset_without_injection_passes);
    RUN_TEST(test_rowtime_cluster_from_mpidr);
    RUN_TEST(test_rowtime_row_class);
    RUN_TEST(test_rowtime_one_line_per_row);
    RUN_TEST(test_inject_p3_stale_partner_fails);
    RUN_TEST(test_inject_p4_descending_writer_fails);
    RUN_TEST(test_inject_p4_weak_row_fails);
    RUN_TEST(test_inject_p6_sum_offset_fails);
    RUN_TEST(test_inject_mp_stale_flag_fails);
    RUN_TEST(test_inject_mp_late_reader_without_hold_is_weak);
    RUN_TEST(test_inject_mp_late_reader_held_platform);
    RUN_TEST(test_inject_mp_late_reader_held_other);
    RUN_TEST(test_inject_mp_blind_reader_fails);
    RUN_TEST(test_negative_controls_report);
    RUN_TEST(test_negative_controls_rerun_uses_fresh_slots);
    uart_printf("[INFO] test_coherency.c: %llu ms\r\n",
                (unsigned long long)((timer_get_count() - t0) * 1000u / timer_get_frequency()));
    return UnityEnd();
}
