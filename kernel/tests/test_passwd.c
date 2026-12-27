/*
 * test_passwd.c — /mnt/files/etc/passwd database + scrypt verify
 *                 regression coverage (#199d / #896).
 *
 * Targets:
 *
 *   - passwd_any_users on empty / missing file → false.
 *   - passwd_adduser + passwd_verify round-trip (exercises the full
 *     scrypt path via the wolf_heap-backed wolfssl XMALLOC).
 *   - passwd_verify rejects unknown user with PASSWD_E_NOT_FOUND.
 *   - passwd_verify rejects wrong password with PASSWD_E_WRONG.
 *   - passwd_adduser refuses duplicate username (PASSWD_E_EXISTS).
 *   - passwd_deluser refuses removal of the last remaining user
 *     (PASSWD_E_LAST_USER).
 *   - passwd_set rejects over-long username — regression for the
 *     stack-overflow defect addressed in the second review pass.
 *   - passwd_set / passwd_adduser reject NULL inputs cleanly.
 *
 * Each test resets the database by removing the file via littlefs
 * directly (the public API has no "wipe" operation by design — we
 * don't want a shell verb that nukes the password DB). Tests skip
 * cleanly if /mnt/files isn't mounted in this build target.
 *
 * Gated on NET_SSHD so the TU only compiles when the daemon (and
 * therefore passwd.c) is built. Placeholder typedef keeps the file
 * non-empty under -Wpedantic when the gate is off.
 */

#if defined(NET_SSHD)

#include "passwd.h"
#include "kill_defer.h"
#include "littlefs_slm.h"
#include "kbuf.h"
#include "sched.h"
#include "session_reap.h"
#include "shell_session.h"
#include "smp.h"
#include "sshd.h"
#include "sshd_test.h"
#include "task.h"
#include "test_wait.h"
#include "timer.h"
#include "uart.h"
#include "unity.h"
#include "vfs.h"
#include "wolf_heap.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * This file's waits sleep between looks. test_wait_until() yields, and a
 * test task that only yields on CPU 0 never lets the daemon's session
 * tasks run: they have idle priority and are pinned to CPU 0, as on a
 * board. Returns the time waited in microseconds, or -1 after the timeout.
 */
[[maybe_unused]]   /* the tests that wait are built only with NET_SSHD */
static long long wait_sleeping(const char *what, test_wait_cond_t cond,
                               void *ctx, uint64_t timeout_us)
{
    uint64_t freq = timer_get_frequency();
    uint64_t start = timer_get_count();
    for (;;) {
        uint64_t waited_us = (timer_get_count() - start) / (freq / 1000000u);
        if (cond(ctx)) {
            return (long long)waited_us;
        }
        if (waited_us >= timeout_us) {
            uart_printf("[wait] %s: TIMEOUT after %u ms\n", what,
                        (unsigned)(waited_us / 1000u));
            return -1;
        }
        task_sleep_ms(5);
    }
}

#define PASSWD_LFS_PATH   "/etc/passwd"

static struct lfs_mount *resolve_passwd_mount(void)
{
    const char *subpath = NULL;
    return (struct lfs_mount *)vfs_get_mount_ctx("/mnt/files", &subpath);
}

/* Single setup helper: wipe any /etc/passwd left over from a prior
 * test, skip the calling test if /mnt/files isn't mounted on this
 * build target. The implicit-skip variant means a future test author
 * who forgets the reset stays on the supported path instead of
 * inheriting prior-test state. */
static void prepare_fs_or_skip(void)
{
    struct lfs_mount *mnt = resolve_passwd_mount();
    if (!mnt) {
        TEST_IGNORE_MESSAGE("/mnt/files not mounted on this target");
        return;   /* unreachable — TEST_IGNORE_MESSAGE longjmps */
    }
    (void)littlefs_remove(mnt, PASSWD_LFS_PATH);
}

static void test_any_users_false_when_file_missing(void)
{
    prepare_fs_or_skip();
    TEST_ASSERT_FALSE(passwd_any_users());
}

static void test_adduser_verify_roundtrip(void)
{
    prepare_fs_or_skip();

    /* Add a user — exercises rng_get_bytes for the salt, derive_hash
     * over scrypt at N=2^15, the PHC-formatted line write, and the
     * atomic rename. */
    TEST_ASSERT_EQUAL_INT(PASSWD_OK,
        passwd_adduser("alice", "correct-horse-battery-staple"));

    /* File now has one entry. */
    TEST_ASSERT_TRUE(passwd_any_users());

    /* Right password verifies. */
    TEST_ASSERT_EQUAL_INT(PASSWD_OK,
        passwd_verify("alice", "correct-horse-battery-staple"));
}

static void test_verify_wrong_password_returns_E_WRONG(void)
{
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK,
        passwd_adduser("bob", "hunter2"));
    TEST_ASSERT_EQUAL_INT(PASSWD_E_WRONG,
        passwd_verify("bob", "wrong-guess"));
}

static void test_verify_unknown_user_returns_E_NOT_FOUND(void)
{
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK,
        passwd_adduser("carol", "secret"));
    TEST_ASSERT_EQUAL_INT(PASSWD_E_NOT_FOUND,
        passwd_verify("nonexistent", "anything"));
}

static void test_adduser_refuses_duplicate(void)
{
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK,    passwd_adduser("dave", "first"));
    TEST_ASSERT_EQUAL_INT(PASSWD_E_EXISTS, passwd_adduser("dave", "second"));
}

static void test_deluser_refuses_last_user(void)
{
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_adduser("eve", "onlyone"));
    /* The bootstrap-safety promise: refuse to delete the only
     * remaining user so the daemon can't lock the operator out. */
    TEST_ASSERT_EQUAL_INT(PASSWD_E_LAST_USER, passwd_deluser("eve"));
    /* User is still there. */
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_verify("eve", "onlyone"));
}

static void test_set_rejects_overlong_username(void)
{
    /* Regression test for the second-pass Critical: passwd_set on a
     * 200-char username would overflow e.username[33] and corrupt
     * kernel stack. Length-check at the top now rejects it cleanly. */
    char long_name[PASSWD_MAX_USERNAME_LEN + 64u + 1u];
    for (size_t i = 0; i < sizeof(long_name) - 1u; i++) {
        long_name[i] = 'A';
    }
    long_name[sizeof(long_name) - 1u] = '\0';

    int rc = passwd_set(long_name, "anything");
    TEST_ASSERT_EQUAL_INT(PASSWD_E_BAD_ARG, rc);
}

static void test_set_rejects_overlong_password(void)
{
    char long_pw[PASSWD_MAX_PASSWORD_LEN + 16u + 1u];
    for (size_t i = 0; i < sizeof(long_pw) - 1u; i++) {
        long_pw[i] = 'B';
    }
    long_pw[sizeof(long_pw) - 1u] = '\0';

    int rc = passwd_set("name", long_pw);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_BAD_ARG, rc);
}

static void test_adduser_rejects_overlong_username(void)
{
    char long_name[PASSWD_MAX_USERNAME_LEN + 64u + 1u];
    for (size_t i = 0; i < sizeof(long_name) - 1u; i++) {
        long_name[i] = 'A';
    }
    long_name[sizeof(long_name) - 1u] = '\0';
    TEST_ASSERT_EQUAL_INT(PASSWD_E_BAD_ARG,
        passwd_adduser(long_name, "anything"));
}

static void test_null_inputs_return_BAD_ARG(void)
{
    TEST_ASSERT_EQUAL_INT(PASSWD_E_BAD_ARG, passwd_verify(NULL, "x"));
    TEST_ASSERT_EQUAL_INT(PASSWD_E_BAD_ARG, passwd_verify("x", NULL));
    TEST_ASSERT_EQUAL_INT(PASSWD_E_BAD_ARG, passwd_adduser(NULL, "x"));
    TEST_ASSERT_EQUAL_INT(PASSWD_E_BAD_ARG, passwd_adduser("x", NULL));
    TEST_ASSERT_EQUAL_INT(PASSWD_E_BAD_ARG, passwd_set(NULL, "x"));
    TEST_ASSERT_EQUAL_INT(PASSWD_E_BAD_ARG, passwd_set("x", NULL));
    TEST_ASSERT_EQUAL_INT(PASSWD_E_BAD_ARG, passwd_deluser(NULL));
}

/* ---------------------------------------------------------------- */
/* One scrypt derivation at a time (#1838)                           */
/* ---------------------------------------------------------------- */

#if defined(ENABLE_BOOT_TESTS)  /* the hooks exist only there */

struct kdf_check {
    const char *user, *pw;
    uint32_t wait_ms;
    bool loop;                  /* repeat until kdf.stop */
    volatile bool done;
    volatile int rc;
    volatile uint32_t calls;    /* verify calls returned */
    volatile uint32_t not_wrong;/* of those: any result but PASSWD_E_WRONG */
    struct task *task;
    uint32_t generation;
};

static struct {
    volatile int      in_flight;    /* tasks inside the hook now */
    volatile int      max_in_flight;
    volatile uint32_t runs;         /* hook calls */
    volatile bool     hold;         /* the hook waits while set */
    volatile bool     holding;      /* a task waits in the hook */
    volatile uint32_t dwell_ms;     /* else the hook sleeps this long */
    volatile bool     stop;
    struct task *volatile mark;     /* record the run index of this task */
    volatile uint32_t mark_run;
} kdf;

/* Runs in the task whose turn it is, with the turn held. */
static void kdf_hook(void)
{
    int n = __atomic_add_fetch(&kdf.in_flight, 1, __ATOMIC_SEQ_CST);
    if (n > kdf.max_in_flight) {
        kdf.max_in_flight = n;
    }
    uint32_t run = __atomic_add_fetch(&kdf.runs, 1u, __ATOMIC_SEQ_CST);
    if (task_current() == kdf.mark) {
        kdf.mark_run = run;
    }
    if (kdf.hold) {
        kdf.holding = true;
        for (int i = 0; i < 60000 && kdf.hold; i++) {
            task_sleep_ms(1);
        }
        kdf.holding = false;
    } else if (kdf.dwell_ms != 0u) {
        task_sleep_ms(kdf.dwell_ms);
    }
    (void)__atomic_sub_fetch(&kdf.in_flight, 1, __ATOMIC_SEQ_CST);
}

static void kdf_reset(void)
{
    passwd_test_kdf_hook = NULL;
    memset((void *)&kdf, 0, sizeof(kdf));
}

static void kdf_check_entry(void *arg)
{
    struct kdf_check *c = arg;
    do {
        int rc = passwd_verify_wait(c->user, c->pw, c->wait_ms);
        c->rc = rc;
        if (rc != PASSWD_E_WRONG) {
            c->not_wrong++;
        }
        c->calls++;
    } while (c->loop && !kdf.stop);
    c->done = true;
}

static bool kdf_check_start(struct kdf_check *c, uint32_t cpu)
{
    c->done = false;
    c->rc = -99;
    c->calls = 0;
    c->not_wrong = 0;
    c->task = task_create("kdf_check", kdf_check_entry, c);
    if (!c->task) {
        return false;
    }
    c->generation = c->task->generation;
    task_set_affinity(c->task, cpu % cpu_count);
    scheduler_add_task(c->task);
    return true;
}

static bool kdf_check_gone(void *ctx)
{
    const struct kdf_check *c = ctx;
    return c->done || c->task->generation != c->generation;
}

static bool kdf_is_holding(void *ctx)
{
    (void)ctx;
    return kdf.holding;
}

static bool kdf_one_queued(void *ctx)
{
    (void)ctx;
    struct passwd_kdf_stats st;
    passwd_kdf_get_stats(&st);
    return st.queued >= 1u;
}

/* Stop every task of a test, whatever it asserted so far. */
static void kdf_finish(struct kdf_check *c, unsigned n)
{
    kdf.stop = true;
    kdf.hold = false;
    for (unsigned i = 0; i < n; i++) {
        if (c[i].task) {
            (void)wait_sleeping("password check task gone", kdf_check_gone,
                                  &c[i], TEST_WAIT_S(120));
        }
    }
    kdf_reset();
}

/*
 * The defect of #1838 at the real cost: two checks of a right password at
 * the same time, each needing 32 MB of the 48 MB heap. Both succeed, and
 * they ran one after the other. Without the queue one of them got MEMORY_E.
 */
static void test_two_checks_at_once_both_succeed(void)
{
    static struct kdf_check c[2] = {
        { .user = "carol", .pw = "right-pw", .wait_ms = PASSWD_KDF_WAIT_MS },
        { .user = "carol", .pw = "right-pw", .wait_ms = PASSWD_KDF_WAIT_MS },
    };
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_adduser("carol", "right-pw"));

    struct passwd_kdf_stats before, after;
    passwd_kdf_get_stats(&before);
    kdf_reset();
    passwd_test_kdf_hook = kdf_hook;
    bool started = kdf_check_start(&c[0], 1u) && kdf_check_start(&c[1], 2u);
    bool gone = started &&
        wait_sleeping("first check", kdf_check_gone, &c[0], TEST_WAIT_S(240)) >= 0 &&
        wait_sleeping("second check", kdf_check_gone, &c[1], TEST_WAIT_S(240)) >= 0;
    int max_in_flight = kdf.max_in_flight;
    kdf_finish(c, 2);
    passwd_kdf_get_stats(&after);

    uart_printf("  two checks at once (N=2^%d): rc %d and %d, at most %d at a "
                "time, %u waited\n", PASSWD_SCRYPT_LOG2_N, c[0].rc, c[1].rc,
                max_in_flight, (unsigned)(after.waited - before.waited));
    TEST_ASSERT_TRUE(started);
    TEST_ASSERT_TRUE(gone);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, c[0].rc);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, c[1].rc);
    TEST_ASSERT_TRUE_MESSAGE(max_in_flight == 1,
                             "two scrypt derivations ran at the same time");
    TEST_ASSERT_TRUE_MESSAGE(after.waited - before.waited >= 1u,
                             "neither check waited for the other");
}

/*
 * A check that gets no turn within its wait reports PASSWD_E_BUSY, not a
 * wrong password, and leaves the queue; the next check runs.
 */
static void test_check_without_turn_reports_busy(void)
{
    static struct kdf_check holder =
        { .user = "dave", .pw = "right-pw", .wait_ms = PASSWD_KDF_WAIT_MS };
    prepare_fs_or_skip();
    passwd_test_log2_n = 10;
    int add = passwd_adduser("dave", "right-pw");
    passwd_test_log2_n = PASSWD_SCRYPT_LOG2_N;
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add);

    struct passwd_kdf_stats before, after;
    passwd_kdf_get_stats(&before);
    kdf_reset();
    kdf.hold = true;
    passwd_test_kdf_hook = kdf_hook;
    bool held = kdf_check_start(&holder, 1u) &&
        wait_sleeping("holder has the turn", kdf_is_holding, NULL,
                        TEST_WAIT_S(60)) >= 0;
    /* A right and a wrong password: neither was looked at. */
    int right = held ? passwd_verify_wait("dave", "right-pw", 100u) : -99;
    int wrong = held ? passwd_verify_wait("dave", "wrong-pw", 0u) : -99;
    passwd_kdf_get_stats(&after);
    uint32_t queued = after.queued;
    kdf_finish(&holder, 1);
    int later = passwd_verify_wait("dave", "right-pw", 1000u);

    uart_printf("  no turn: rc %d (100 ms wait) and %d (no wait), %u left in "
                "the queue, holder rc %d, later rc %d\n", right, wrong,
                (unsigned)queued, holder.rc, later);
    TEST_ASSERT_TRUE(held);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_BUSY, right);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_BUSY, wrong);
    TEST_ASSERT_TRUE(passwd_result_not_checked(right));
    TEST_ASSERT_EQUAL_UINT32(0u, queued);
    TEST_ASSERT_EQUAL_UINT32(2u, after.busy - before.busy);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, holder.rc);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, later);
}

/*
 * scrypt without memory reports PASSWD_E_NOMEM, for a right and for a wrong
 * password, and the check works again once there is memory.
 */
static void test_check_without_memory_reports_nomem(void)
{
    static void *held[96];
    unsigned n = 0;
    prepare_fs_or_skip();
    passwd_test_log2_n = 10;
    int add = passwd_adduser("erin", "right-pw");
    passwd_test_log2_n = PASSWD_SCRYPT_LOG2_N;
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add);

    /* Take the whole wolfssl heap, largest pieces first, down to 4 KB:
     * N=2^10 needs about 1 MB in one piece. */
    for (size_t size = 32u * 1024u * 1024u; size >= 4096u; size /= 2u) {
        void *p;
        while (n < 96u && (p = wolf_heap_alloc(size)) != NULL) {
            held[n++] = p;
        }
    }
    struct passwd_kdf_stats before, after;
    passwd_kdf_get_stats(&before);
    int right = passwd_verify("erin", "right-pw");
    int wrong = passwd_verify("erin", "wrong-pw");
    passwd_kdf_get_stats(&after);
    for (unsigned i = 0; i < n; i++) {
        wolf_heap_free(held[i]);
    }
    int later = passwd_verify("erin", "right-pw");

    uart_printf("  no memory: rc %d (right password) and %d (wrong), later %d\n",
                right, wrong, later);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_NOMEM, right);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_NOMEM, wrong);
    TEST_ASSERT_TRUE(passwd_result_not_checked(right));
    TEST_ASSERT_EQUAL_UINT32(2u, after.nomem - before.nomem);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, later);
}

/*
 * The bound of docs/security.md "Password checks run one at a time": with
 * SSHD_MAX_SESSIONS - 1 clients that keep sending wrong passwords, a check
 * of the right password waits for at most that many derivations, because a
 * client that comes back queues behind it. (A lock that the releasing task
 * could take again at once would keep it out much longer.)
 */
static void test_guessing_checks_do_not_keep_right_password_out(void)
{
    enum { GUESSERS = SSHD_MAX_SESSIONS - 1, DWELL_MS = 30 };
    static struct kdf_check g[GUESSERS];
    prepare_fs_or_skip();
    passwd_test_log2_n = 10;
    int add = passwd_adduser("frank", "right-pw");
    passwd_test_log2_n = PASSWD_SCRYPT_LOG2_N;
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add);

    kdf_reset();
    kdf.dwell_ms = DWELL_MS;
    passwd_test_kdf_hook = kdf_hook;
    bool started = true;
    for (unsigned i = 0; i < GUESSERS; i++) {
        g[i] = (struct kdf_check){ .user = "frank", .pw = "wrong-pw",
                                   .wait_ms = PASSWD_KDF_WAIT_MS, .loop = true };
        started = started && kdf_check_start(&g[i], i + 1u);
    }
    /* Let every guesser get into the queue. */
    task_sleep_ms(4u * DWELL_MS);

    int rc[5];
    uint32_t ahead[5] = { 0 }, ms[5] = { 0 };
    uint64_t freq = timer_get_frequency();
    for (unsigned round = 0; round < 5u; round++) {
        kdf.mark = task_current();
        kdf.mark_run = 0;
        uint32_t runs_before = kdf.runs;
        uint64_t t0 = timer_get_count();
        rc[round] = passwd_verify_wait("frank", "right-pw", 30000u);
        ms[round] = (uint32_t)((timer_get_count() - t0) * 1000u / freq);
        ahead[round] = kdf.mark_run - runs_before - 1u;
    }
    int max_in_flight = kdf.max_in_flight;
    uint32_t guesses = 0, guesses_not_wrong = 0;
    kdf_finish(g, GUESSERS);
    for (unsigned i = 0; i < GUESSERS; i++) {
        guesses += g[i].calls;
        guesses_not_wrong += g[i].not_wrong;
    }

    uart_printf("  %d guessing tasks (%u wrong-password checks): right password "
                "rc %d %d %d %d %d, checks ahead %u %u %u %u %u, %u %u %u %u %u ms; "
                "at most %d at a time\n", (int)GUESSERS, (unsigned)guesses,
                rc[0], rc[1], rc[2], rc[3], rc[4],
                (unsigned)ahead[0], (unsigned)ahead[1], (unsigned)ahead[2],
                (unsigned)ahead[3], (unsigned)ahead[4],
                (unsigned)ms[0], (unsigned)ms[1], (unsigned)ms[2],
                (unsigned)ms[3], (unsigned)ms[4], max_in_flight);
    TEST_ASSERT_TRUE(started);
    TEST_ASSERT_TRUE_MESSAGE(guesses >= 5u, "the guessing tasks did not run");
    TEST_ASSERT_TRUE_MESSAGE(guesses_not_wrong == 0u,
        "a wrong password got another result than PASSWD_E_WRONG");
    TEST_ASSERT_EQUAL_INT(1, max_in_flight);
    for (unsigned round = 0; round < 5u; round++) {
        TEST_ASSERT_EQUAL_INT(PASSWD_OK, rc[round]);
        TEST_ASSERT_TRUE_MESSAGE(ahead[round] <= (uint32_t)GUESSERS,
            "more derivations ran before the right password's than there "
            "were other clients");
    }
}

/*
 * A task killed while it waits for its turn leaves its place in the queue
 * behind; the next check finds that the place's task is gone, drops it and
 * runs.
 */
static void test_killed_waiter_does_not_block_the_queue(void)
{
    static struct kdf_check c[2] = {
        { .user = "gina", .pw = "right-pw", .wait_ms = PASSWD_KDF_WAIT_MS },
        { .user = "gina", .pw = "right-pw", .wait_ms = PASSWD_KDF_WAIT_MS },
    };
    prepare_fs_or_skip();
    passwd_test_log2_n = 10;
    int add = passwd_adduser("gina", "right-pw");
    passwd_test_log2_n = PASSWD_SCRYPT_LOG2_N;
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add);

    struct passwd_kdf_stats before, after;
    passwd_kdf_get_stats(&before);
    kdf_reset();
    kdf.hold = true;
    passwd_test_kdf_hook = kdf_hook;
    bool held = kdf_check_start(&c[0], 1u) &&
        wait_sleeping("holder has the turn", kdf_is_holding, NULL,
                        TEST_WAIT_S(60)) >= 0;
    bool queued = held && kdf_check_start(&c[1], 2u) &&
        wait_sleeping("waiter queued", kdf_one_queued, NULL,
                        TEST_WAIT_S(60)) >= 0;
    /* The holder cannot be killed (it would keep scrypt's memory); the
     * waiter can. */
    int kill_holder = held ? task_kill(c[0].task, c[0].generation) : -99;
    int kill_waiter = queued ? task_kill(c[1].task, c[1].generation) : -99;
    kdf.hold = false;
    uint64_t t0 = timer_get_count();
    int rc = passwd_verify_wait("gina", "right-pw", 20000u);
    uint32_t ms = (uint32_t)((timer_get_count() - t0) * 1000u /
                             timer_get_frequency());
    passwd_kdf_get_stats(&after);
    kdf_finish(c, 1);

    uart_printf("  killed waiter: kill of the holder rc %d, of the waiter rc %d; "
                "next check rc %d after %u ms, %u dropped from the queue, "
                "holder rc %d\n", kill_holder, kill_waiter, rc, (unsigned)ms,
                (unsigned)(after.evicted - before.evicted), c[0].rc);
    TEST_ASSERT_TRUE(held);
    TEST_ASSERT_TRUE(queued);
    TEST_ASSERT_NOT_EQUAL(TASK_KILL_OK, kill_holder);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, kill_waiter);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, rc);
    TEST_ASSERT_EQUAL_UINT32(1u, after.evicted - before.evicted);
    TEST_ASSERT_EQUAL_UINT32(0u, after.queued);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, c[0].rc);
}

/* ---- the limit on a check (review round 1, C1) ---- */

/* A user with a cheap hash (N=2^10), so that a derivation takes a fraction
 * of a second under emulation. */
static int add_cheap_user(const char *name)
{
    passwd_test_log2_n = 10;
    int add = passwd_adduser(name, "right-pw");
    passwd_test_log2_n = PASSWD_SCRYPT_LOG2_N;
    return add;
}

static uint64_t ms_to_ticks(uint32_t ms)
{
    return timer_get_frequency() / 1000u * ms;
}

/* The before-turn hook: the task named here sleeps, as if it had been off
 * its CPU between finding its limit not run out and taking the turn. */
static struct {
    struct task *volatile task;     /* this task sleeps; or, if NULL, ... */
    struct task *volatile not_task; /* ... every task but this one */
    volatile uint32_t sleep_ms;
    volatile bool entered;
} bt;

static void before_turn_hook(void)
{
    struct task *self = task_current();
    bool mine = (bt.task != NULL) ? (self == bt.task) : (self != bt.not_task);
    if (mine && !bt.entered) {
        bt.entered = true;
        task_sleep_ms(bt.sleep_ms);
    }
}

static void bt_reset(void)
{
    passwd_test_before_turn_hook = NULL;
    bt.task = NULL;
    bt.not_task = NULL;
    bt.sleep_ms = 0;
    bt.entered = false;
}

/*
 * A limit that has run out before the call takes no turn although the queue
 * is empty and the turn free; the probe (0 ms) is another thing and does
 * take a free turn. Before the fix an expired SSH deadline was handed over
 * as "0 ms", which meant one try.
 */
static void test_expired_limit_takes_no_turn(void)
{
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add_cheap_user("hugo"));

    kdf_reset();
    passwd_test_kdf_hook = kdf_hook;
    struct passwd_kdf_stats before, after;
    passwd_kdf_get_stats(&before);
    /* A 200 ms limit that began 300 ms ago. */
    struct passwd_wait over = {
        .start       = timer_get_count() - ms_to_ticks(300u),
        .limit_ticks = ms_to_ticks(200u),
    };
    int expired = passwd_verify_until("hugo", "right-pw", &over);
    uint32_t runs_expired = kdf.runs;
    int unknown = passwd_verify_until("nobody-here", "right-pw", &over);
    int probe = passwd_verify_wait("hugo", "right-pw", 0u);
    uint32_t runs_probe = kdf.runs;
    passwd_kdf_get_stats(&after);
    kdf_reset();

    uart_printf("  expired limit: rc %d (known user) and %d (unknown), %u "
                "derivations; probe rc %d, %u derivation\n", expired, unknown,
                (unsigned)runs_expired, probe,
                (unsigned)(runs_probe - runs_expired));
    TEST_ASSERT_EQUAL_INT(PASSWD_E_BUSY, expired);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_BUSY, unknown);
    TEST_ASSERT_TRUE_MESSAGE(runs_expired == 0u,
        "a derivation started after the limit had run out");
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, probe);
    TEST_ASSERT_EQUAL_UINT32(1u, runs_probe - runs_expired);
    TEST_ASSERT_EQUAL_UINT32(2u, after.busy - before.busy);
    TEST_ASSERT_EQUAL_UINT32(0u, after.queued);
}

/*
 * The turn is free, but the caller gets to it only after its limit has run
 * out (it was off its CPU in between; the same as a waiter that wakes from
 * its sleep past the limit while the holder has just let go). It must not
 * derive, and must leave the turn free for the next caller.
 */
static void test_turn_reached_after_limit_is_not_taken(void)
{
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add_cheap_user("ivan"));

    kdf_reset();
    bt_reset();
    passwd_test_kdf_hook = kdf_hook;
    bt.task = task_current();
    bt.sleep_ms = 400u;
    passwd_test_before_turn_hook = before_turn_hook;
    struct passwd_wait w = {
        .start       = timer_get_count(),
        .limit_ticks = ms_to_ticks(150u),
    };
    int late = passwd_verify_until("ivan", "right-pw", &w);
    bool entered = bt.entered;
    uint32_t runs_late = kdf.runs;
    bt_reset();
    int next = passwd_verify_wait("ivan", "right-pw", 2000u);
    struct passwd_kdf_stats after;
    passwd_kdf_get_stats(&after);
    kdf_reset();

    uart_printf("  turn reached 250 ms after a 150 ms limit: rc %d, %u "
                "derivations; the next check rc %d\n", late,
                (unsigned)runs_late, next);
    TEST_ASSERT_TRUE(entered);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_BUSY, late);
    TEST_ASSERT_TRUE_MESSAGE(runs_late == 0u,
        "a derivation started after the limit had run out");
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, next);
    TEST_ASSERT_EQUAL_UINT32(0u, after.queued);
}

/* ---- liveness of the queue's places (C2, C5) ---- */

static volatile uint64_t dead_token;

static void token_entry(void *arg)
{
    (void)arg;
    dead_token = kill_defer_task_token();
}

static bool token_task_gone(void *ctx)
{
    (void)ctx;
    return dead_token != 0u && kill_defer_task_gone(dead_token);
}

/*
 * A queue whose every place belongs to a task that is gone must not refuse
 * new callers: the places are dropped before the capacity is tested. Before
 * the fix dead places were only dropped by a caller already in the queue,
 * so a full queue of them stayed full.
 */
static void test_queue_full_of_dead_places_recovers(void)
{
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add_cheap_user("judy"));

    dead_token = 0u;
    struct task *t = task_create("kdf_token", token_entry, NULL);
    TEST_ASSERT_NOT_NULL(t);
    scheduler_add_task(t);
    bool gone = wait_sleeping("token task gone", token_task_gone, NULL,
                                TEST_WAIT_S(30)) >= 0;
    TEST_ASSERT_TRUE(gone);

    kdf_reset();
    struct passwd_kdf_stats before, after;
    passwd_kdf_get_stats(&before);
    uint32_t cap = passwd_test_queue_cap();
    uint32_t filled = passwd_test_queue_fill(cap, dead_token);
    int rc = passwd_verify_wait("judy", "right-pw", 1000u);
    passwd_kdf_get_stats(&after);
    /* Whatever happened, leave no test place behind: a probe drops them. */
    (void)passwd_verify_wait("judy", "right-pw", 0u);

    uart_printf("  queue of %u places, all of a task that is gone: check rc "
                "%d, %u dropped, %u left\n", (unsigned)filled, rc,
                (unsigned)(after.evicted - before.evicted),
                (unsigned)after.queued);
    TEST_ASSERT_EQUAL_UINT32(cap, filled);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, rc);
    TEST_ASSERT_EQUAL_UINT32(cap, after.evicted - before.evicted);
    TEST_ASSERT_EQUAL_UINT32(0u, after.queued);
}

/*
 * A waiter that is alive is never dropped, however long it does not run:
 * the head of the queue stays off its CPU for 3 s (longer than the 2 s
 * after which the first version took a waiter for dead), a second check
 * waits behind it and must still be behind it at the end. In the first
 * version the second check dropped the head, ran, and the dropped head ran
 * as well.
 */
static void test_live_waiter_is_not_dropped(void)
{
    static struct kdf_check head =
        { .user = "kate", .pw = "right-pw", .wait_ms = PASSWD_KDF_WAIT_MS };
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add_cheap_user("kate"));

    kdf_reset();
    bt_reset();
    passwd_test_kdf_hook = kdf_hook;
    struct passwd_kdf_stats before, after;
    passwd_kdf_get_stats(&before);
    bt.sleep_ms = 3000u;
    bt.not_task = task_current();   /* set before the head task can run */
    passwd_test_before_turn_hook = before_turn_hook;
    bool started = kdf_check_start(&head, 1u);
    for (int i = 0; started && i < 30000 && !bt.entered; i++) {
        task_sleep_ms(1);
    }
    bool entered = bt.entered;
    /* The head is "off its CPU" now, with the turn free. */
    kdf.mark = task_current();
    kdf.mark_run = 0;
    int rc = entered ? passwd_verify_wait("kate", "right-pw", 30000u) : -99;
    uint32_t my_run = kdf.mark_run;
    passwd_kdf_get_stats(&after);
    bt_reset();
    kdf_finish(&head, 1);

    uart_printf("  head of the queue not run for 3 s: the check behind it rc "
                "%d, was derivation %u; the head rc %d; %u dropped\n", rc,
                (unsigned)my_run, head.rc,
                (unsigned)(after.evicted - before.evicted));
    TEST_ASSERT_TRUE(started);
    TEST_ASSERT_TRUE(entered);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, rc);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, head.rc);
    TEST_ASSERT_TRUE_MESSAGE(after.evicted - before.evicted == 0u,
        "a live waiter was dropped from the queue");
    TEST_ASSERT_TRUE_MESSAGE(my_run == 2u,
        "the check behind the head ran before it");
}

/* ---- the daemon's session task (C1, C3, C4, C6, C8) ---- */

/* The session task has ended and its slot is free, however it ended. */
static bool login_over(void *ctx)
{
    const struct sshd_test_login *l = ctx;
    return !sshd_test_slot_in_use(l->handle) &&
           (l->done || l->task->generation != l->generation);
}

static bool login_task_gone(void *ctx);

/* One place in the queue besides the holder: the session's check. */
static bool kdf_n_queued(void *ctx)
{
    struct passwd_kdf_stats st;
    passwd_kdf_get_stats(&st);
    return st.queued >= (uint32_t)(uintptr_t)ctx;
}

static void sessions_reset(void)
{
    sshd_test_set_preauth_ms(0u);
    kdf_reset();
    bt_reset();
}

/*
 * The whole path of a login through the daemon's session task: the right
 * password logs in; a wrong one and an unknown user get the failure answer
 * and the session then ends at its deadline, with the deadline's disconnect
 * message (reason 12), counted as a timeout and not as a password that was
 * not checked.
 * (Fails if the user-auth callback is not registered on the context or the
 * session is not handed to it.)
 */
static void test_session_login_and_failure_answers(void)
{
    static struct sshd_test_login ok    = { .user = "lena", .pw = "right-pw" };
    static struct sshd_test_login wrong = { .user = "lena", .pw = "wrong-pw" };
    static struct sshd_test_login nouser = { .user = "nobody-here", .pw = "right-pw" };
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add_cheap_user("lena"));

    sessions_reset();
    struct sshd_stats before, after;
    sshd_get_stats(&before);
    sshd_test_set_preauth_ms(8000u);
    bool started = sshd_test_login_start(&ok) &&
                   sshd_test_login_start(&wrong) &&
                   sshd_test_login_start(&nouser);
    bool over = started &&
        wait_sleeping("right-password session", login_over, &ok, TEST_WAIT_S(60)) >= 0 &&
        wait_sleeping("wrong-password session", login_over, &wrong, TEST_WAIT_S(60)) >= 0 &&
        wait_sleeping("unknown-user session", login_over, &nouser, TEST_WAIT_S(60)) >= 0;
    sshd_get_stats(&after);
    sessions_reset();

    uart_printf("  session task: right password answer %d authed %d; wrong "
                "password answer %d authed %d disconnect %u; unknown user "
                "answer %d authed %d disconnect %u\n", ok.auth_answer,
                (int)ok.authed, wrong.auth_answer, (int)wrong.authed,
                (unsigned)wrong.disconnect_reason, nouser.auth_answer,
                (int)nouser.authed, (unsigned)nouser.disconnect_reason);
    TEST_ASSERT_TRUE(started);
    TEST_ASSERT_TRUE(over);
    TEST_ASSERT_EQUAL_INT(SSHD_TEST_AUTH_SUCCESS, ok.auth_answer);
    TEST_ASSERT_TRUE(ok.authed);
    TEST_ASSERT_EQUAL_UINT32(0u, ok.disconnect_reason);
    TEST_ASSERT_EQUAL_INT(SSHD_TEST_AUTH_FAILURE, wrong.auth_answer);
    TEST_ASSERT_FALSE(wrong.authed);
    TEST_ASSERT_EQUAL_UINT32(12u, wrong.disconnect_reason);
    TEST_ASSERT_EQUAL_INT(SSHD_END_DEADLINE, wrong.end_reason);
    TEST_ASSERT_EQUAL_INT(SSHD_PHASE_ANSWERED, wrong.end_phase);
    TEST_ASSERT_EQUAL_INT(SSHD_TEST_AUTH_FAILURE, nouser.auth_answer);
    TEST_ASSERT_FALSE(nouser.authed);
    TEST_ASSERT_EQUAL_UINT32(12u, nouser.disconnect_reason);
    TEST_ASSERT_EQUAL_INT(SSHD_END_DEADLINE, nouser.end_reason);
    TEST_ASSERT_EQUAL_INT(-1, ok.end_reason);
    TEST_ASSERT_EQUAL_UINT32(1u, after.kex_completed - before.kex_completed);
    TEST_ASSERT_EQUAL_UINT32(2u, after.kex_timeouts - before.kex_timeouts);
    TEST_ASSERT_EQUAL_UINT32(0u, after.auth_not_checked - before.auth_not_checked);
    TEST_ASSERT_EQUAL_UINT32(before.active, after.active);
}

/*
 * No memory for scrypt while a session's check has its turn: the session is
 * disconnected with reason 7 and counted as pw_not_checked, for a right
 * password and for a user that does not exist alike. Neither gets the
 * failure answer, so the two cannot be told apart by it (C6).
 */
static void test_session_without_memory_is_disconnected(void)
{
    static struct kdf_check holder =
        { .user = "mona", .pw = "right-pw", .wait_ms = PASSWD_KDF_WAIT_MS };
    static struct sshd_test_login known  = { .user = "mona", .pw = "right-pw" };
    static struct sshd_test_login nouser = { .user = "nobody-here", .pw = "right-pw" };
    static void *held[160];
    unsigned n = 0;
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add_cheap_user("mona"));

    sessions_reset();
    struct sshd_stats before, after;
    sshd_get_stats(&before);
    /* The memory check for an unknown user asks for what a new hash would
     * need: 1 MB at N=2^10, like the known user's derivation. */
    passwd_test_log2_n = 10;
    kdf.hold = true;
    passwd_test_kdf_hook = kdf_hook;
    bool held_turn = kdf_check_start(&holder, 1u) &&
        wait_sleeping("holder has the turn", kdf_is_holding, NULL,
                        TEST_WAIT_S(60)) >= 0;
    bool queued = held_turn && sshd_test_login_start(&known) &&
        sshd_test_login_start(&nouser) &&
        wait_sleeping("two checks queued", kdf_n_queued,
                        (void *)(uintptr_t)2u, TEST_WAIT_S(60)) >= 0;
    /* Take every piece of the heap of 64 KB or more; what is left is
     * enough for a session's packets, not for scrypt. */
    for (size_t size = 32u * 1024u * 1024u; queued && size >= 65536u; size /= 2u) {
        void *p;
        while (n < 160u && (p = wolf_heap_alloc(size)) != NULL) {
            held[n++] = p;
        }
    }
    kdf.hold = false;
    bool over = queued &&
        wait_sleeping("known-user session", login_over, &known, TEST_WAIT_S(60)) >= 0 &&
        wait_sleeping("unknown-user session", login_over, &nouser, TEST_WAIT_S(60)) >= 0;
    for (unsigned i = 0; i < n; i++) {
        wolf_heap_free(held[i]);
    }
    passwd_test_log2_n = PASSWD_SCRYPT_LOG2_N;
    sshd_get_stats(&after);
    kdf_finish(&holder, 1);
    sessions_reset();

    uart_printf("  session without memory for scrypt: known user answer %d "
                "disconnect %u; unknown user answer %d disconnect %u; "
                "pw_not_checked +%u\n", known.auth_answer,
                (unsigned)known.disconnect_reason, nouser.auth_answer,
                (unsigned)nouser.disconnect_reason,
                (unsigned)(after.auth_not_checked - before.auth_not_checked));
    TEST_ASSERT_TRUE(held_turn);
    TEST_ASSERT_TRUE(queued);
    TEST_ASSERT_TRUE(over);
    TEST_ASSERT_EQUAL_INT(SSHD_TEST_AUTH_NOT_CHECKED, known.auth_answer);
    TEST_ASSERT_EQUAL_UINT32(7u, known.disconnect_reason);
    TEST_ASSERT_FALSE(known.authed);
    TEST_ASSERT_TRUE_MESSAGE(nouser.auth_answer == SSHD_TEST_AUTH_NOT_CHECKED,
        "an unknown user got another answer than a known one without memory");
    TEST_ASSERT_EQUAL_UINT32(7u, nouser.disconnect_reason);
    TEST_ASSERT_EQUAL_UINT32(2u, after.auth_not_checked - before.auth_not_checked);
    TEST_ASSERT_EQUAL_UINT32(before.active, after.active);
}

/*
 * The session's own deadline ends the wait for the turn: a session whose
 * check is still queued at its deadline is disconnected with reason 12,
 * nothing is derived for it, and a known and an unknown user get the same.
 */
static void test_session_deadline_ends_the_wait(void)
{
    static struct kdf_check holder =
        { .user = "nina", .pw = "right-pw", .wait_ms = PASSWD_KDF_WAIT_MS };
    static struct sshd_test_login known  = { .user = "nina", .pw = "right-pw" };
    static struct sshd_test_login nouser = { .user = "nobody-here", .pw = "right-pw" };
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add_cheap_user("nina"));

    sessions_reset();
    struct sshd_stats before, after;
    sshd_get_stats(&before);
    kdf.hold = true;
    passwd_test_kdf_hook = kdf_hook;
    bool held_turn = kdf_check_start(&holder, 1u) &&
        wait_sleeping("holder has the turn", kdf_is_holding, NULL,
                        TEST_WAIT_S(60)) >= 0;
    sshd_test_set_preauth_ms(500u);
    bool started = held_turn && sshd_test_login_start(&known) &&
                   sshd_test_login_start(&nouser);
    bool over = started &&
        wait_sleeping("known-user session", login_over, &known, TEST_WAIT_S(60)) >= 0 &&
        wait_sleeping("unknown-user session", login_over, &nouser, TEST_WAIT_S(60)) >= 0;
    uint32_t runs = kdf.runs;       /* the holder's only */
    sshd_get_stats(&after);
    kdf_finish(&holder, 1);
    sessions_reset();

    uart_printf("  session deadline (500 ms) with the turn held: known user "
                "answer %d disconnect %u; unknown user answer %d disconnect "
                "%u; %u derivation in all\n", known.auth_answer,
                (unsigned)known.disconnect_reason, nouser.auth_answer,
                (unsigned)nouser.disconnect_reason, (unsigned)runs);
    TEST_ASSERT_TRUE(held_turn);
    TEST_ASSERT_TRUE(started);
    TEST_ASSERT_TRUE(over);
    TEST_ASSERT_EQUAL_INT(SSHD_TEST_AUTH_NOT_CHECKED, known.auth_answer);
    TEST_ASSERT_EQUAL_UINT32(12u, known.disconnect_reason);
    TEST_ASSERT_FALSE(known.authed);
    TEST_ASSERT_EQUAL_INT(SSHD_TEST_AUTH_NOT_CHECKED, nouser.auth_answer);
    TEST_ASSERT_EQUAL_UINT32(12u, nouser.disconnect_reason);
    TEST_ASSERT_TRUE_MESSAGE(runs == 1u,
        "a session's check ran although its deadline had passed");
    TEST_ASSERT_EQUAL_UINT32(2u, after.auth_not_checked - before.auth_not_checked);
    TEST_ASSERT_EQUAL_UINT32(before.active, after.active);
}

/*
 * A result that comes after the deadline is not used. First: the derivation
 * itself takes longer than the session has left, and the right password
 * does not log in. Second: the password was right in time, but the rest of
 * the handshake ended after the deadline; the session is dropped too.
 */
static void test_session_result_after_deadline_is_not_used(void)
{
    static struct sshd_test_login slow_kdf  = { .user = "olga", .pw = "right-pw" };
    static struct sshd_test_login slow_rest = { .user = "olga", .pw = "right-pw",
                                                .after_auth_ms = 5000u };
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add_cheap_user("olga"));

    sessions_reset();
    struct sshd_stats before, after;
    sshd_get_stats(&before);
    /* The derivation "takes" 1500 ms of a 500 ms limit. */
    kdf.dwell_ms = 1500u;
    passwd_test_kdf_hook = kdf_hook;
    sshd_test_set_preauth_ms(500u);
    bool a = sshd_test_login_start(&slow_kdf) &&
        wait_sleeping("slow derivation", login_over, &slow_kdf, TEST_WAIT_S(60)) >= 0;
    /* A quick derivation, then 5 s more of handshake, limit 4 s. */
    kdf.dwell_ms = 0u;
    sshd_test_set_preauth_ms(4000u);
    bool b = a && sshd_test_login_start(&slow_rest) &&
        wait_sleeping("slow handshake", login_over, &slow_rest, TEST_WAIT_S(60)) >= 0;
    sshd_get_stats(&after);
    sessions_reset();

    uart_printf("  result after the deadline: slow derivation answer %d "
                "authed %d disconnect %u; slow handshake answer %d authed %d "
                "disconnect %u\n", slow_kdf.auth_answer, (int)slow_kdf.authed,
                (unsigned)slow_kdf.disconnect_reason, slow_rest.auth_answer,
                (int)slow_rest.authed, (unsigned)slow_rest.disconnect_reason);
    TEST_ASSERT_TRUE(a);
    TEST_ASSERT_TRUE(b);
    TEST_ASSERT_EQUAL_INT(SSHD_TEST_AUTH_NOT_CHECKED, slow_kdf.auth_answer);
    TEST_ASSERT_FALSE_MESSAGE(slow_kdf.authed,
        "a login was accepted after its deadline");
    TEST_ASSERT_EQUAL_UINT32(12u, slow_kdf.disconnect_reason);
    TEST_ASSERT_EQUAL_INT(SSHD_TEST_AUTH_SUCCESS, slow_rest.auth_answer);
    TEST_ASSERT_FALSE_MESSAGE(slow_rest.authed,
        "a login was accepted after its deadline");
    TEST_ASSERT_EQUAL_UINT32(12u, slow_rest.disconnect_reason);
    TEST_ASSERT_EQUAL_UINT32(0u, after.kex_completed - before.kex_completed);
    TEST_ASSERT_EQUAL_UINT32(before.active, after.active);
}

/*
 * `sshd stop` while a session's check waits in the queue (C3, #1427). The
 * stop frees nothing under the session task: right after it the slot is
 * still held, still has its wolfSSH object, and a listener started at that
 * moment has one slot fewer to hand out. The task then ends the session by
 * itself, without a derivation, and gives the slot back.
 */
static void test_stop_during_queued_check(void)
{
    static struct kdf_check holder =
        { .user = "petra", .pw = "right-pw", .wait_ms = PASSWD_KDF_WAIT_MS };
    static struct sshd_test_login l = { .user = "petra", .pw = "right-pw" };
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add_cheap_user("petra"));

    sessions_reset();
    sshd_test_release_all_slots();
    struct sshd_stats before, after;
    sshd_get_stats(&before);
    kdf.hold = true;
    passwd_test_kdf_hook = kdf_hook;
    bool held_turn = kdf_check_start(&holder, 1u) &&
        wait_sleeping("holder has the turn", kdf_is_holding, NULL,
                        TEST_WAIT_S(60)) >= 0;
    bool queued = held_turn && sshd_test_login_start(&l) &&
        wait_sleeping("session's check queued", kdf_one_queued, NULL,
                        TEST_WAIT_S(60)) >= 0;
    struct sshd_test_stop st = { 0 };
    l.send_fails = false;
    if (queued) {
        l.send_fails = true;    /* the stop resets the connection */
        sshd_test_stop_sessions(l.handle, &st);
    }
    bool over = queued &&
        wait_sleeping("stopped session", login_over, &l, TEST_WAIT_S(60)) >= 0;
    uint32_t runs = kdf.runs;       /* the holder's only */
    struct passwd_kdf_stats ks;
    passwd_kdf_get_stats(&ks);
    sshd_get_stats(&after);
    kdf_finish(&holder, 1);
    sessions_reset();

    uart_printf("  sshd stop with a check queued: %u asked to end; right "
                "after it slot held %d, wolfSSH object kept %d, %u of %u "
                "slots free; then answer %d authed %d, %u derivation, "
                "holder rc %d\n", (unsigned)st.asked, (int)st.slot_held,
                (int)st.ssh_kept, (unsigned)st.free_slots,
                (unsigned)SSHD_MAX_SESSIONS, l.auth_answer, (int)l.authed,
                (unsigned)runs, holder.rc);
    TEST_ASSERT_TRUE(held_turn);
    TEST_ASSERT_TRUE(queued);
    TEST_ASSERT_EQUAL_UINT32(1u, st.asked);
    TEST_ASSERT_TRUE_MESSAGE(st.slot_held,
        "sshd stop gave away the slot of a session whose task still runs");
    TEST_ASSERT_TRUE_MESSAGE(st.ssh_kept,
        "sshd stop freed the wolfSSH object under its session task");
    TEST_ASSERT_TRUE_MESSAGE(st.free_slots == SSHD_MAX_SESSIONS - 1u,
        "a listener started after the stop could reuse the session's slot");
    TEST_ASSERT_TRUE(over);
    TEST_ASSERT_EQUAL_INT(SSHD_TEST_AUTH_NOT_CHECKED, l.auth_answer);
    TEST_ASSERT_FALSE(l.authed);
    TEST_ASSERT_EQUAL_UINT32(1u, runs);
    TEST_ASSERT_EQUAL_UINT32(0u, ks.queued);
    TEST_ASSERT_EQUAL_UINT32(1u, after.sessions_cancelled - before.sessions_cancelled);
    /* The disconnect message is tried once; the closed connection does not
     * take it, and it is not counted as sent (C8). */
    TEST_ASSERT_EQUAL_UINT32(1u, l.disconnect_attempts);
    TEST_ASSERT_EQUAL_UINT32(0u, l.disconnects_sent);
    TEST_ASSERT_TRUE(l.pw_copy_wiped);
    /* It was the wait for the turn that ended, which the console line of
     * the session says too. */
    TEST_ASSERT_TRUE(l.left_queue);
    TEST_ASSERT_EQUAL_INT(SSHD_END_STOP, l.end_reason);
    TEST_ASSERT_EQUAL_INT(SSHD_PHASE_NOT_CHECKED, l.end_phase);
    TEST_ASSERT_EQUAL_UINT32(0u, after.auth_not_checked - before.auth_not_checked);
    TEST_ASSERT_EQUAL_UINT32(before.active, after.active);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, holder.rc);
}

/*
 * `kill` of a session task whose check waits in the queue (C4). The kill
 * (task_kill_deferring, what the shell's `kill` calls) is a request while
 * the task is in its pre-auth section: the task leaves the queue, comes
 * back through the callback's own return path (where the plaintext
 * password is wiped), tells the client, closes its connection and gives the
 * slot back, and only then ends.
 */
static void test_kill_of_queued_session_keeps_nothing(void)
{
    static struct kdf_check holder =
        { .user = "quinn", .pw = "right-pw", .wait_ms = PASSWD_KDF_WAIT_MS };
    static struct sshd_test_login l = { .user = "quinn", .pw = "right-pw" };
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add_cheap_user("quinn"));

    sessions_reset();
    struct sshd_stats before, after;
    sshd_get_stats(&before);
    kdf.hold = true;
    passwd_test_kdf_hook = kdf_hook;
    bool held_turn = kdf_check_start(&holder, 1u) &&
        wait_sleeping("holder has the turn", kdf_is_holding, NULL,
                        TEST_WAIT_S(60)) >= 0;
    bool queued = held_turn && sshd_test_login_start(&l) &&
        wait_sleeping("session's check queued", kdf_one_queued, NULL,
                        TEST_WAIT_S(60)) >= 0;
    bool copy_queued = queued && sshd_test_pw_copy_set(l.handle);
    int kill_rc = queued ? task_kill_deferring(l.task, l.generation) : -99;
    bool slot_free = !sshd_test_slot_in_use(l.handle);
    bool copy_after = sshd_test_pw_copy_set(l.handle);
    struct passwd_kdf_stats ks;
    passwd_kdf_get_stats(&ks);
    sshd_get_stats(&after);
    kdf_finish(&holder, 1);
    sessions_reset();

    uart_printf("  kill of a session with its check queued: kill rc %d; slot "
                "free %d, callback answer %d, disconnect %u, %u left in the "
                "queue, cancelled +%u, reaped +%u\n", kill_rc, (int)slot_free,
                l.auth_answer, (unsigned)l.disconnect_reason,
                (unsigned)ks.queued,
                (unsigned)(after.sessions_cancelled - before.sessions_cancelled),
                (unsigned)(after.sessions_reaped - before.sessions_reaped));
    TEST_ASSERT_TRUE(held_turn);
    TEST_ASSERT_TRUE(queued);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, kill_rc);
    TEST_ASSERT_TRUE_MESSAGE(slot_free,
        "the killed session task kept its connection slot");
    /* The callback returned (so its wipe ran) with "not checked". */
    TEST_ASSERT_EQUAL_UINT32(1u, l.auth_calls);
    TEST_ASSERT_EQUAL_INT(SSHD_TEST_AUTH_NOT_CHECKED, l.auth_answer);
    TEST_ASSERT_EQUAL_UINT32(11u, l.disconnect_reason);
    /* The callback's own return path ran: its copy of the password was
     * all zero bytes when it returned, and the open connection took the
     * disconnect message. */
    TEST_ASSERT_TRUE_MESSAGE(l.pw_copy_wiped,
        "the callback returned with the password still in its copy");
    TEST_ASSERT_EQUAL_UINT32(1u, l.disconnect_attempts);
    TEST_ASSERT_EQUAL_UINT32(1u, l.disconnects_sent);
    TEST_ASSERT_TRUE(l.left_queue);
    TEST_ASSERT_TRUE_MESSAGE(copy_queued,
        "the queued session's slot did not hold the password to check");
    TEST_ASSERT_TRUE_MESSAGE(!copy_after,
        "the slot still holds the password after the session ended");
    TEST_ASSERT_EQUAL_INT(SSHD_END_KILL, l.end_reason);
    TEST_ASSERT_EQUAL_INT(SSHD_PHASE_NOT_CHECKED, l.end_phase);
    TEST_ASSERT_EQUAL_UINT32(0u, ks.queued);
    TEST_ASSERT_EQUAL_UINT32(1u, after.sessions_cancelled - before.sessions_cancelled);
    /* The task did it all itself: nothing was left for the release task. */
    TEST_ASSERT_EQUAL_UINT32(0u, after.sessions_reaped - before.sessions_reaped);
    TEST_ASSERT_EQUAL_UINT32(before.active, after.active);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, holder.rc);
}

/* A kill from another task, held between its claim and its task_kill()
 * (kill_defer_hold_claim_for_test). */
static struct {
    struct sshd_test_login *target;
    volatile int  rc;
    volatile bool done;
} claim_killer;

static void claim_killer_entry(void *arg)
{
    (void)arg;
    claim_killer.rc = task_kill_deferring(claim_killer.target->task,
                                          claim_killer.target->generation);
    claim_killer.done = true;
}

/*
 * A kill that has claimed the session task before the task ran: the task's
 * first kill_defer_enter() is refused, and the session ends there
 * (sshd_session_preauth, "before the session began"). It is counted as
 * cancelled, calls nothing in wolfSSH (no disconnect message), and the task
 * gives its slot back itself: nothing is left to the release task.
 *
 * The session task runs on CPU 0, as this test does, so with IRQs masked
 * here it cannot start before the killer, on another CPU, holds its claim.
 */
static void test_kill_claimed_before_the_session_begins(void)
{
    static struct sshd_test_login l;
    if (cpu_count < 2u || cpu_id() != 0u) {
        TEST_IGNORE_MESSAGE("needs this test on CPU 0 and a second CPU");
    }
    l = (struct sshd_test_login){ .user = "xena", .pw = "wrong-pw" };
    sessions_reset();
    sshd_test_release_all_slots();
    sshd_test_set_preauth_ms(30000u);
    struct sshd_stats before, after;
    sshd_get_stats(&before);

    claim_killer.target = &l;
    claim_killer.rc = -99;
    claim_killer.done = false;
    kill_defer_hold_claim_for_test(true);
    irq_flags_t flags = irq_save();
    bool started = sshd_test_login_start(&l);
    struct task *kt = started
        ? task_create("claim_killer", claim_killer_entry, NULL) : NULL;
    bool claimed = false;
    if (kt != NULL) {
        task_set_affinity(kt, 1u);
        scheduler_add_task(kt);
        const uint64_t freq = timer_get_frequency();
        const uint64_t t0 = timer_get_count();
        while (!(claimed = kill_defer_pending_for_test(l.task, l.generation)) &&
               (timer_get_count() - t0) < 2u * freq) {
            /* spin: the killer runs on CPU 1 */
        }
    }
    irq_restore(flags);

    bool over = started &&
        wait_sleeping("session over", login_over, &l, TEST_WAIT_S(60)) >= 0;
    sshd_get_stats(&after);
    kill_defer_hold_claim_for_test(false);
    bool killer_done = kt != NULL &&
        test_wait_flag("claim killer done", &claim_killer.done,
                       TEST_WAIT_S(10)) >= 0;
    sessions_reset();
    sshd_test_release_all_slots();

    uart_printf("  kill claimed before the session task ran: claimed %d, "
                "session over %d, authed %d, cancelled +%u, kex_fail +%u, "
                "reaped +%u, disconnect messages tried %u, callback calls "
                "%u; the held kill then returned %d\n", (int)claimed,
                (int)over, (int)l.authed,
                (unsigned)(after.sessions_cancelled - before.sessions_cancelled),
                (unsigned)(after.kex_failed - before.kex_failed),
                (unsigned)(after.sessions_reaped - before.sessions_reaped),
                (unsigned)l.disconnect_attempts, (unsigned)l.auth_calls,
                claim_killer.rc);
    TEST_ASSERT_TRUE(started);
    TEST_ASSERT_NOT_NULL(kt);
    TEST_ASSERT_TRUE_MESSAGE(claimed,
        "the killer did not claim the session task within 2 s");
    TEST_ASSERT_TRUE_MESSAGE(over,
        "a session whose task was claimed by a kill before it ran did not "
        "end and free its slot");
    TEST_ASSERT_FALSE(l.authed);
    TEST_ASSERT_EQUAL_UINT32(1u, after.sessions_cancelled - before.sessions_cancelled);
    TEST_ASSERT_EQUAL_UINT32(0u, after.kex_failed - before.kex_failed);
    /* The task did it itself, and took nothing first. */
    TEST_ASSERT_EQUAL_UINT32(0u, after.sessions_reaped - before.sessions_reaped);
    TEST_ASSERT_EQUAL_UINT32(0u, l.disconnect_attempts);
    TEST_ASSERT_EQUAL_UINT32(0u, l.auth_calls);
    TEST_ASSERT_EQUAL_UINT32(before.active, after.active);
    TEST_ASSERT_TRUE(killer_done);
}

/* Holds the release task (session_reap.h) just before it gives a killed
 * session's slot back, while `release_hold` is set. */
static volatile bool release_hold;

static void release_hold_hook(int where)
{
    while (where == SSHD_TEST_AT_ORPHAN_RELEASE && release_hold) {
        task_sleep_ms(5);
    }
}

/*
 * A session task stopped in a way it cannot handle itself (task_kill, which
 * stops it at once wherever it is) leaves its slot and its place in the
 * queue behind. Both are found by the task's being gone and given back:
 * the slot by the release task (session_reap.h), the place by the next
 * caller.
 */
static void test_slot_of_dead_session_task_is_given_back(void)
{
    static struct kdf_check holder =
        { .user = "rosa", .pw = "right-pw", .wait_ms = PASSWD_KDF_WAIT_MS };
    static struct sshd_test_login l = { .user = "rosa", .pw = "right-pw" };
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add_cheap_user("rosa"));

    sessions_reset();
    struct sshd_stats before, after;
    struct passwd_kdf_stats kbefore, kafter;
    sshd_get_stats(&before);
    passwd_kdf_get_stats(&kbefore);
    kdf.hold = true;
    passwd_test_kdf_hook = kdf_hook;
    bool held_turn = kdf_check_start(&holder, 1u) &&
        wait_sleeping("holder has the turn", kdf_is_holding, NULL,
                        TEST_WAIT_S(60)) >= 0;
    bool queued = held_turn && sshd_test_login_start(&l) &&
        wait_sleeping("session's check queued", kdf_one_queued, NULL,
                        TEST_WAIT_S(60)) >= 0;
    /* The password the session waits to have checked is in its slot, not on
     * the task's stack (C2): there before the kill, still there with the
     * task dead (a task stopped by force wipes nothing), and wiped by the
     * release task that gives the slot back. task_kill is the forced stop:
     * it is what a `kill` ends in when its wait for the pre-auth section
     * runs out, and it stops the task where it is. The release task is held
     * just before it closes the slot until the slot has been looked at. */
    bool copy_queued = queued && sshd_test_pw_copy_set(l.handle);
    release_hold = true;
    sshd_test_set_release_hook(release_hold_hook);
    int kill_rc = queued ? task_kill(l.task, l.generation) : -99;
    bool task_gone = queued &&
        wait_sleeping("killed session task gone", login_task_gone, &l,
                      TEST_WAIT_S(60)) >= 0;
    bool copy_dead = sshd_test_pw_copy_set(l.handle);
    bool held_dead = sshd_test_slot_in_use(l.handle);
    release_hold = false;
    (void)sshd_test_reap();     /* the release task runs to its end */
    sshd_test_set_release_hook(NULL);
    sshd_get_stats(&after);
    bool slot_free = !sshd_test_slot_in_use(l.handle);
    bool copy_after = sshd_test_pw_copy_set(l.handle);
    kdf.hold = false;
    int rc = passwd_verify_wait("rosa", "right-pw", 20000u);
    passwd_kdf_get_stats(&kafter);
    kdf_finish(&holder, 1);
    sessions_reset();

    uart_printf("  session task stopped by task_kill (rc %d) with its check "
                "queued: slot free %d, reaped +%u; next check rc %d, %u place "
                "dropped\n", kill_rc, (int)slot_free,
                (unsigned)(after.sessions_reaped - before.sessions_reaped), rc,
                (unsigned)(kafter.evicted - kbefore.evicted));
    TEST_ASSERT_TRUE(held_turn);
    TEST_ASSERT_TRUE(queued);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, kill_rc);
    uart_printf("  password copy in the slot: with the check queued %d, with "
                "the task dead and the slot not yet reclaimed (held %d) %d, "
                "after the release task %d\n", (int)copy_queued, (int)held_dead,
                (int)copy_dead, (int)copy_after);
    TEST_ASSERT_TRUE(task_gone);
    TEST_ASSERT_TRUE_MESSAGE(copy_queued,
        "the queued session's slot did not hold the password to check");
    TEST_ASSERT_TRUE_MESSAGE(held_dead && copy_dead,
        "the dead task's slot was not left as the kill found it");
    TEST_ASSERT_TRUE_MESSAGE(!copy_after,
        "the release task gave the slot back with the password still in it");
    TEST_ASSERT_TRUE_MESSAGE(slot_free,
        "the slot of a session task that is gone was not given back");
    TEST_ASSERT_EQUAL_UINT32(1u, after.sessions_reaped - before.sessions_reaped);
    TEST_ASSERT_EQUAL_UINT32(before.active, after.active);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, rc);
    TEST_ASSERT_EQUAL_UINT32(1u, kafter.evicted - kbefore.evicted);
    TEST_ASSERT_EQUAL_UINT32(0u, kafter.queued);
}

/* ---- review round 2 ---- */

static volatile bool cancel_flag;
static volatile uint32_t cancel_asked;

static bool cancel_asked_cb(void *ctx)
{
    (void)ctx;
    cancel_asked++;
    return cancel_flag;
}

/* The before-turn hook of the test below: the caller's reason to stop
 * arrives after its look at the queue and before it takes the turn. */
static void cancel_before_turn_hook(void)
{
    cancel_flag = true;
}

/*
 * A caller whose reason to stop arrives between its look at the queue and
 * the moment it takes the turn (it was off its CPU in between) does not
 * derive: it gives the turn back and reports PASSWD_E_CANCELLED, for a
 * known and an unknown user alike, and the next caller gets the turn.
 * Before the fix only the limit was tested again with the turn taken.
 */
static void test_cancel_seen_with_the_turn_taken_derives_nothing(void)
{
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add_cheap_user("sven"));

    kdf_reset();
    bt_reset();
    passwd_test_kdf_hook = kdf_hook;
    struct passwd_kdf_stats before, after;
    passwd_kdf_get_stats(&before);
    int rc[2];
    uint32_t asked[2];
    static const char *const users[2] = { "sven", "nobody-here" };
    for (unsigned i = 0; i < 2u; i++) {
        cancel_flag = false;
        cancel_asked = 0;
        passwd_test_before_turn_hook = cancel_before_turn_hook;
        struct passwd_wait w = {
            .start       = timer_get_count(),
            .limit_ticks = ms_to_ticks(20000u),
            .cancelled   = cancel_asked_cb,
        };
        rc[i] = passwd_verify_until(users[i], "right-pw", &w);
        asked[i] = cancel_asked;
        passwd_test_before_turn_hook = NULL;
    }
    uint32_t runs = kdf.runs;
    passwd_kdf_get_stats(&after);
    cancel_flag = false;
    /* The turn was given back: the next check runs at once. */
    int next = passwd_verify_wait("sven", "right-pw", 0u);
    kdf_reset();

    uart_printf("  reason to stop arrives just before the turn is taken: "
                "known user rc %d (asked %u times), unknown user rc %d (asked "
                "%u times), %u derivations, cancelled +%u, %u left in the "
                "queue; next check rc %d\n", rc[0], (unsigned)asked[0], rc[1],
                (unsigned)asked[1], (unsigned)runs,
                (unsigned)(after.cancelled - before.cancelled),
                (unsigned)after.queued, next);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_CANCELLED, rc[0]);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_CANCELLED, rc[1]);
    TEST_ASSERT_TRUE_MESSAGE(runs == 0u,
        "a derivation started for a caller that had been told to stop");
    TEST_ASSERT_EQUAL_UINT32(2u, after.cancelled - before.cancelled);
    TEST_ASSERT_EQUAL_UINT32(0u, after.queued);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, next);
}

/*
 * Every request scrypt makes of the heap, refused in turn (C4): each gives
 * PASSWD_E_NOMEM for a right password, a wrong one and a user that does not
 * exist. The unknown user's turn makes the same requests in the same order
 * as a derivation, so the two cannot be told apart by which shortage ends
 * them. (At N=2^10, where the working buffer is 1 MB; the requests do not
 * depend on N otherwise.)
 */
static void test_each_scrypt_request_refused_is_nomem_for_all(void)
{
    enum { MAX_REQ = 16 };
    size_t known[MAX_REQ] = { 0 }, unknown[MAX_REQ] = { 0 };
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add_cheap_user("tess"));

    kdf_reset();
    struct task *self = task_current();
    passwd_test_log2_n = 10;    /* what the unknown user's turn asks for */
    wolf_heap_test_watch(self, 0u);
    int rc_known = passwd_verify("tess", "right-pw");
    uint32_t n_known = wolf_heap_test_seen(known, MAX_REQ);
    wolf_heap_test_watch(self, 0u);
    int rc_unknown = passwd_verify("nobody-here", "right-pw");
    uint32_t n_unknown = wolf_heap_test_seen(unknown, MAX_REQ);

    bool same = (n_known == n_unknown) && n_known <= MAX_REQ;
    for (uint32_t i = 0; same && i < n_known; i++) {
        same = (known[i] == unknown[i]);
    }
    uart_printf("  heap requests of one check: known user %u (%u, %u, %u "
                "bytes ...), unknown user %u (%u, %u, %u bytes ...)\n",
                (unsigned)n_known, (unsigned)known[0], (unsigned)known[1],
                (unsigned)known[2], (unsigned)n_unknown, (unsigned)unknown[0],
                (unsigned)unknown[1], (unsigned)unknown[2]);

    struct passwd_kdf_stats before, after;
    passwd_kdf_get_stats(&before);
    uint32_t bad = 0, tried = 0;
    for (uint32_t k = 1; same && k <= n_known; k++) {
        static const char *const who[3][2] = {
            { "tess", "right-pw" }, { "tess", "wrong-pw" },
            { "nobody-here", "right-pw" },
        };
        int rc[3];
        for (unsigned j = 0; j < 3u; j++) {
            wolf_heap_test_watch(self, k);
            rc[j] = passwd_verify(who[j][0], who[j][1]);
            tried++;
            if (rc[j] != PASSWD_E_NOMEM) bad++;
        }
        uart_printf("  request %u (%u bytes) refused: right password rc %d, "
                    "wrong password rc %d, unknown user rc %d\n", (unsigned)k,
                    (unsigned)known[k - 1u], rc[0], rc[1], rc[2]);
    }
    wolf_heap_test_watch(NULL, 0u);
    passwd_kdf_get_stats(&after);
    int later = passwd_verify("tess", "right-pw");
    passwd_test_log2_n = PASSWD_SCRYPT_LOG2_N;

    TEST_ASSERT_EQUAL_INT(PASSWD_OK, rc_known);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_NOT_FOUND, rc_unknown);
    TEST_ASSERT_TRUE_MESSAGE(n_known >= 3u,
        "scrypt made fewer heap requests than its three buffers");
    TEST_ASSERT_TRUE_MESSAGE(same,
        "an unknown user's turn does not make the heap requests of a "
        "derivation");
    TEST_ASSERT_EQUAL_UINT32(3u * n_known, tried);
    TEST_ASSERT_TRUE_MESSAGE(bad == 0u,
        "a refused heap request gave another result than PASSWD_E_NOMEM");
    TEST_ASSERT_EQUAL_UINT32(tried, after.nomem - before.nomem);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, later);
}

static bool login_answered(void *ctx)
{
    const struct sshd_test_login *l = ctx;
    return l->auth_answer != -1;
}

/*
 * A client that goes away while its check waits in the queue (C3): a TCP
 * reset or an abort by lwIP, which is what `net restart` does to every
 * connection, or a FIN. The session gives up its place without a
 * derivation while the turn is still held by another check, is counted as
 * a client that went away (not as cancelled, not as a password that was
 * not checked), and sends nothing. Before the fix the queue asked only
 * about `sshd stop` and kills, so the place was kept until the turn came
 * and the derivation ran for nobody.
 */
static void test_lost_client_gives_up_its_place_in_the_queue(void)
{
    static struct kdf_check holder =
        { .user = "uwe", .pw = "right-pw", .wait_ms = PASSWD_KDF_WAIT_MS };
    static struct sshd_test_login reset_known  = { .user = "uwe", .pw = "right-pw" };
    static struct sshd_test_login reset_nouser = { .user = "nobody-here", .pw = "right-pw" };
    static struct sshd_test_login fin_known    = { .user = "uwe", .pw = "wrong-pw" };
    struct sshd_test_login *const l[3] = { &reset_known, &reset_nouser, &fin_known };
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add_cheap_user("uwe"));

    sessions_reset();
    sshd_test_release_all_slots();
    struct sshd_stats before, after;
    sshd_get_stats(&before);
    kdf.hold = true;
    passwd_test_kdf_hook = kdf_hook;
    bool held_turn = kdf_check_start(&holder, 1u) &&
        wait_sleeping("holder has the turn", kdf_is_holding, NULL,
                        TEST_WAIT_S(60)) >= 0;
    bool queued = held_turn && sshd_test_login_start(l[0]) &&
        sshd_test_login_start(l[1]) && sshd_test_login_start(l[2]) &&
        wait_sleeping("three checks queued", kdf_n_queued,
                        (void *)(uintptr_t)3u, TEST_WAIT_S(60)) >= 0;
    if (queued) {
        sshd_test_peer_gone(l[0]->handle, true);
        sshd_test_peer_gone(l[1]->handle, true);
        sshd_test_peer_gone(l[2]->handle, false);
    }
    /* The holder still has the turn: the sessions end without it. */
    bool over = queued;
    for (unsigned i = 0; i < 3u; i++) {
        over = over && wait_sleeping("session of a lost client", login_over,
                                     l[i], TEST_WAIT_S(60)) >= 0;
    }
    bool still_held = kdf.holding;
    uint32_t runs = kdf.runs;       /* the holder's only */
    struct passwd_kdf_stats ks;
    passwd_kdf_get_stats(&ks);
    sshd_get_stats(&after);
    kdf_finish(&holder, 1);
    sessions_reset();

    uart_printf("  3 clients lost with their checks queued (2 resets, 1 FIN) "
                "while another check holds the turn: sessions over %d with "
                "the turn still held %d, %u derivation, %u left in the queue; "
                "kex_fail +%u, cancelled +%u, pw_not_checked +%u; disconnect "
                "messages tried %u %u %u; password copies wiped %d %d %d\n",
                (int)over, (int)still_held, (unsigned)runs,
                (unsigned)ks.queued,
                (unsigned)(after.kex_failed - before.kex_failed),
                (unsigned)(after.sessions_cancelled - before.sessions_cancelled),
                (unsigned)(after.auth_not_checked - before.auth_not_checked),
                (unsigned)l[0]->disconnect_attempts,
                (unsigned)l[1]->disconnect_attempts,
                (unsigned)l[2]->disconnect_attempts,
                (int)l[0]->pw_copy_wiped, (int)l[1]->pw_copy_wiped,
                (int)l[2]->pw_copy_wiped);
    TEST_ASSERT_TRUE(held_turn);
    TEST_ASSERT_TRUE(queued);
    TEST_ASSERT_TRUE_MESSAGE(over,
        "a session whose client was gone kept its place in the queue");
    TEST_ASSERT_TRUE_MESSAGE(still_held,
        "the sessions ended only after the turn was given up");
    TEST_ASSERT_TRUE_MESSAGE(runs == 1u,
        "a derivation ran for a client that was gone");
    TEST_ASSERT_EQUAL_UINT32(0u, ks.queued);
    for (unsigned i = 0; i < 3u; i++) {
        TEST_ASSERT_EQUAL_INT(SSHD_TEST_AUTH_NOT_CHECKED, l[i]->auth_answer);
        TEST_ASSERT_FALSE(l[i]->authed);
        TEST_ASSERT_EQUAL_UINT32(0u, l[i]->disconnect_attempts);
        TEST_ASSERT_TRUE(l[i]->pw_copy_wiped);
        TEST_ASSERT_EQUAL_INT(SSHD_END_TRANSPORT, l[i]->end_reason);
        TEST_ASSERT_EQUAL_INT(SSHD_PHASE_NOT_CHECKED, l[i]->end_phase);
    }
    TEST_ASSERT_EQUAL_UINT32(3u, after.kex_failed - before.kex_failed);
    TEST_ASSERT_EQUAL_UINT32(0u, after.sessions_cancelled - before.sessions_cancelled);
    TEST_ASSERT_EQUAL_UINT32(0u, after.auth_not_checked - before.auth_not_checked);
    TEST_ASSERT_EQUAL_UINT32(before.active, after.active);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, holder.rc);
}

/*
 * `sshd stop` while a session waits for its client's next message (after a
 * wrong password, asleep between two looks) is a stop, not a client that
 * went away (C5): counted as cancelled, not as a failed key exchange. The
 * stop has reset the connection, so the disconnect message is tried and not
 * sent (C8). Before the fix the session, woken from its sleep, looked for
 * the end of the stream first and counted itself as kex_fail.
 */
static void test_stop_while_waiting_for_the_client_is_a_stop(void)
{
    static struct sshd_test_login l = { .user = "vera", .pw = "wrong-pw" };
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add_cheap_user("vera"));

    sessions_reset();
    sshd_test_release_all_slots();
    struct sshd_stats before, after;
    sshd_get_stats(&before);
    sshd_test_set_preauth_ms(30000u);
    l.send_fails = false;
    bool answered = sshd_test_login_start(&l) &&
        wait_sleeping("wrong-password answer", login_answered, &l,
                        TEST_WAIT_S(60)) >= 0;
    /* It sleeps 10 ms between looks now; let it get there. */
    task_sleep_ms(50);
    struct sshd_test_stop st = { 0 };
    if (answered) {
        l.send_fails = true;    /* the stop resets the connection */
        sshd_test_stop_sessions(l.handle, &st);
    }
    bool over = answered &&
        wait_sleeping("stopped session", login_over, &l, TEST_WAIT_S(60)) >= 0;
    sshd_get_stats(&after);
    sessions_reset();

    uart_printf("  sshd stop while a session waits for its client: answer %d, "
                "%u asked to end; cancelled +%u, kex_fail +%u; disconnect "
                "messages tried %u, sent %u\n", l.auth_answer,
                (unsigned)st.asked,
                (unsigned)(after.sessions_cancelled - before.sessions_cancelled),
                (unsigned)(after.kex_failed - before.kex_failed),
                (unsigned)l.disconnect_attempts, (unsigned)l.disconnects_sent);
    TEST_ASSERT_TRUE(answered);
    TEST_ASSERT_EQUAL_INT(SSHD_TEST_AUTH_FAILURE, l.auth_answer);
    TEST_ASSERT_EQUAL_UINT32(1u, st.asked);
    TEST_ASSERT_TRUE(over);
    TEST_ASSERT_EQUAL_UINT32(1u, after.sessions_cancelled - before.sessions_cancelled);
    TEST_ASSERT_TRUE_MESSAGE(after.kex_failed == before.kex_failed,
        "a stopped session was counted as a failed key exchange");
    TEST_ASSERT_EQUAL_UINT32(1u, l.disconnect_attempts);
    TEST_ASSERT_TRUE_MESSAGE(l.disconnects_sent == 0u,
        "a disconnect message the connection did not take was counted as sent");
    /* The console line says where the login was: after an answered
     * attempt, not "before its password check" (round 3, C7). */
    TEST_ASSERT_EQUAL_INT(SSHD_END_STOP, l.end_reason);
    TEST_ASSERT_EQUAL_INT(SSHD_PHASE_ANSWERED, l.end_phase);
    TEST_ASSERT_EQUAL_UINT32(before.active, after.active);
}

/*
 * A second `sshd stop`, which finds no listener, still ends a session that
 * outlived the first (round 3, C9): sshd_stop() itself, called with no
 * listener up, on a session that waits for its client's next message.
 */
static void test_stop_without_a_listener_ends_a_session(void)
{
    static struct sshd_test_login l = { .user = "vera", .pw = "wrong-pw" };
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add_cheap_user("vera"));

    sessions_reset();
    sshd_test_release_all_slots();
    const bool listening = sshd_listening();
    struct sshd_stats before, after;
    sshd_get_stats(&before);
    sshd_test_set_preauth_ms(30000u);
    l.send_fails = false;
    bool answered = !listening && sshd_test_login_start(&l) &&
        wait_sleeping("wrong-password answer", login_answered, &l,
                        TEST_WAIT_S(60)) >= 0;
    task_sleep_ms(50);
    if (answered) {
        l.send_fails = true;    /* the stop resets the connection */
        (void)sshd_stop();
    }
    /* Well inside the session's own deadline of 30 s. */
    bool over = answered &&
        wait_sleeping("stopped session", login_over, &l, TEST_WAIT_S(10)) >= 0;
    sshd_get_stats(&after);
    sessions_reset();
    sshd_test_release_all_slots();

    uart_printf("  sshd_stop() with no listener while a session waits for its "
                "client: session over %d, cancelled +%u, kex_fail +%u, end "
                "reason %d (stop is %d)\n", (int)over,
                (unsigned)(after.sessions_cancelled - before.sessions_cancelled),
                (unsigned)(after.kex_failed - before.kex_failed),
                (int)l.end_reason, (int)SSHD_END_STOP);
    TEST_ASSERT_FALSE_MESSAGE(listening,
        "this test calls sshd_stop() and expects no listener in a test kernel");
    TEST_ASSERT_TRUE(answered);
    TEST_ASSERT_TRUE_MESSAGE(over,
        "a stop with no listener up did not end the session");
    TEST_ASSERT_EQUAL_INT(SSHD_END_STOP, l.end_reason);
    TEST_ASSERT_EQUAL_UINT32(1u, after.sessions_cancelled - before.sessions_cancelled);
    TEST_ASSERT_EQUAL_UINT32(before.active, after.active);
}

static bool login_holding(void *ctx)
{
    const struct sshd_test_login *l = ctx;
    return l->holding;
}

static bool login_task_gone(void *ctx)
{
    const struct sshd_test_login *l = ctx;
    return kill_defer_task_gone(kill_defer_task_token_of(l->task, l->generation));
}

/*
 * Logged-in sessions whose tasks are dead (C2): every slot is taken by a
 * session that holds a shell session and a shell I/O object, and each
 * session task is then stopped by task_kill, as a `kill` of a task in the
 * shell does. The release task of session_reap.h (#1918) gives the slots,
 * the shell sessions and the I/O objects back, and as many new logins as
 * there are slots succeed. Three times: with nothing else done, with what
 * `sshd stop` does to the sessions done first, and with sshd_stop() itself
 * called first, without a listener: a stop marks and resets the dead
 * sessions' slots and must not keep the release task from them. Before
 * the fix a dead logged-in session was never released, and after
 * SSHD_MAX_SESSIONS of them no client could connect until a reboot.
 */
static void test_dead_logged_in_sessions_give_everything_back(void)
{
    enum { N = SSHD_MAX_SESSIONS };
    static struct sshd_test_login held[N], fresh[N];
    static struct sshd_test_login extra = { .user = "wim", .pw = "right-pw" };
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add_cheap_user("wim"));

    sessions_reset();
    sshd_test_release_all_slots();
    sshd_test_set_preauth_ms(30000u);
    /* The third way (round 3, C9): sshd_stop() itself, with no listener,
     * as a second `sshd stop` finds the daemon. */
    enum { MODES = 3 };
    bool listening = sshd_listening();
    bool ok[MODES] = { false };
    uint32_t free_after[MODES] = { 0 }, pool_held[MODES] = { 0 },
             pool_after[MODES] = { 0 }, released[MODES] = { 0 },
             logins[MODES] = { 0 }, kills[MODES] = { 0 };
    bool full[MODES] = { false };
    uint32_t pool_before = shell_session_pool_in_use();
    /* Each shell I/O object is one kbuf region. */
    size_t kbuf_before = kbuf_region_count(), kbuf_after[MODES] = { 0 };

    for (unsigned mode = 0; !listening && mode < MODES; mode++) {
        struct sshd_stats before, after;
        sshd_get_stats(&before);
        uint32_t released_before = sshd_test_orphans_released();
        bool up = true;
        for (unsigned i = 0; i < N; i++) {
            held[i] = (struct sshd_test_login){ .user = "wim", .pw = "right-pw",
                                                .hold_after_auth = true };
            up = up && sshd_test_login_start(&held[i]);
        }
        for (unsigned i = 0; up && i < N; i++) {
            up = wait_sleeping("session logged in", login_holding, &held[i],
                               TEST_WAIT_S(120)) >= 0 &&
                 sshd_test_slot_has_shell(held[i].handle);
        }
        pool_held[mode] = shell_session_pool_in_use();
        size_t kbuf_held = kbuf_region_count();
        /* Every slot is taken: one more connection finds none. */
        full[mode] = up && !sshd_test_login_start(&extra);
        for (unsigned i = 0; up && i < N; i++) {
            if (task_kill(held[i].task, held[i].generation) == TASK_KILL_OK) {
                kills[mode]++;
            }
            up = wait_sleeping("killed session task gone", login_task_gone,
                               &held[i], TEST_WAIT_S(60)) >= 0;
        }
        if (mode == 2u) {
            (void)sshd_stop();                      /* no listener */
        } else if (mode == 1u) {
            struct sshd_test_stop st = { 0 };       /* sshd stop */
            sshd_test_stop_sessions(NULL, &st);
        }
        free_after[mode] = sshd_test_reap();        /* the release task */
        pool_after[mode] = shell_session_pool_in_use();
        kbuf_after[mode] = kbuf_region_count();
        uart_printf("  kbuf regions (one per shell I/O object): %u before, "
                    "%u with the sessions logged in, %u after\n",
                    (unsigned)kbuf_before, (unsigned)kbuf_held,
                    (unsigned)kbuf_after[mode]);
        released[mode] = sshd_test_orphans_released() - released_before;
        /* The service is whole again: a login on every slot. */
        for (unsigned i = 0; up && i < N; i++) {
            fresh[i] = (struct sshd_test_login){ .user = "wim", .pw = "right-pw" };
            up = sshd_test_login_start(&fresh[i]);
        }
        for (unsigned i = 0; up && i < N; i++) {
            up = wait_sleeping("new login", login_over, &fresh[i],
                               TEST_WAIT_S(120)) >= 0;
            if (fresh[i].authed) logins[mode]++;
        }
        sshd_get_stats(&after);
        ok[mode] = up && after.active == before.active &&
                   after.sessions_reaped - before.sessions_reaped == N;
        uart_printf("  %u logged-in sessions killed, then %s: all slots were "
                    "taken %d, %u killed; %u of %u slots "
                    "free, shell sessions in use %u -> %u -> %u, %u "
                    "released, reaped +%u; then %u of %u new logins\n",
                    (unsigned)N,
                    mode == 0u ? "the release task alone"
                    : mode == 1u ? "what sshd stop does to the sessions"
                                 : "sshd_stop() with no listener",
                    (int)full[mode], (unsigned)kills[mode],
                    (unsigned)free_after[mode],
                    (unsigned)N, (unsigned)pool_before,
                    (unsigned)pool_held[mode], (unsigned)pool_after[mode],
                    (unsigned)released[mode],
                    (unsigned)(after.sessions_reaped - before.sessions_reaped),
                    (unsigned)logins[mode], (unsigned)N);
    }
    sessions_reset();
    sshd_test_release_all_slots();

    TEST_ASSERT_FALSE_MESSAGE(listening,
        "this test calls sshd_stop() and expects no listener in a test kernel");
    for (unsigned mode = 0; mode < MODES; mode++) {
        TEST_ASSERT_TRUE(full[mode]);
        TEST_ASSERT_EQUAL_UINT32(N, kills[mode]);
        TEST_ASSERT_EQUAL_UINT32(pool_before + N, pool_held[mode]);
        TEST_ASSERT_TRUE_MESSAGE(free_after[mode] == N,
            "the slot of a dead logged-in session was not given back");
        TEST_ASSERT_TRUE_MESSAGE(pool_after[mode] == pool_before,
            "the shell session of a dead logged-in session was not given back");
        TEST_ASSERT_EQUAL_UINT32(N, released[mode]);
        TEST_ASSERT_TRUE_MESSAGE(kbuf_after[mode] == kbuf_before,
            "the shell I/O object of a dead logged-in session was not freed");
        TEST_ASSERT_TRUE_MESSAGE(logins[mode] == N,
            "not every slot took a new login after the dead sessions");
        TEST_ASSERT_TRUE(ok[mode]);
    }
}

/* ---- round 3: how a session ends, by phase and reason (docs/ssh.md) ---- */

static const char *end_name(int why)
{
    switch (why) {
    case SSHD_END_NONE:      return "none";
    case SSHD_END_STOP:      return "stop";
    case SSHD_END_KILL:      return "kill";
    case SSHD_END_TRANSPORT: return "transport";
    case SSHD_END_DEADLINE:  return "deadline";
    default:                 return "-";
    }
}

static const char *phase_name(int phase)
{
    switch (phase) {
    case SSHD_PHASE_KEX:           return "kex";
    case SSHD_PHASE_AUTH_ENTRY:    return "auth-entry";
    case SSHD_PHASE_AUTH_CHECK:    return "auth-check";
    case SSHD_PHASE_NOT_CHECKED:   return "not-checked";
    case SSHD_PHASE_RESULT_UNUSED: return "result-unused";
    case SSHD_PHASE_ANSWERED:      return "answered";
    case SSHD_PHASE_ACCEPTED:      return "accepted";
    case SSHD_PHASE_DONE:          return "done";
    default:                       return "-";
    }
}

/* What a session's ending is expected to have done, and what it did. */
struct end_expect {
    int      reason, phase;
    uint32_t cancelled, kex_fail, timeouts, not_checked;    /* counter steps */
    uint32_t attempts, sent, disconnect;    /* disconnect message */
};

/* Compare, print one row, return whether it matched. */
static bool end_row(const char *what, const struct sshd_test_login *l,
                    const struct sshd_stats *before,
                    const struct sshd_stats *after,
                    const struct end_expect *e)
{
    const uint32_t cancelled = after->sessions_cancelled - before->sessions_cancelled;
    const uint32_t kex_fail = after->kex_failed - before->kex_failed;
    const uint32_t timeouts = after->kex_timeouts - before->kex_timeouts;
    const uint32_t not_checked = after->auth_not_checked - before->auth_not_checked;
    const bool ok = l->end_reason == e->reason && l->end_phase == e->phase &&
        cancelled == e->cancelled && kex_fail == e->kex_fail &&
        timeouts == e->timeouts && not_checked == e->not_checked &&
        l->disconnect_attempts == e->attempts &&
        l->disconnects_sent == e->sent &&
        l->disconnect_reason == e->disconnect && !l->authed &&
        after->active == before->active &&
        after->kex_completed == before->kex_completed;
    uart_printf("  %s %s/%s cancelled +%u kex_fail +%u timeouts +%u "
                "pw_not_checked +%u, disconnect tried %u sent %u reason %u, "
                "answer %d%s\n", what, end_name(l->end_reason),
                phase_name(l->end_phase), (unsigned)cancelled,
                (unsigned)kex_fail, (unsigned)timeouts, (unsigned)not_checked,
                (unsigned)l->disconnect_attempts, (unsigned)l->disconnects_sent,
                (unsigned)l->disconnect_reason, l->auth_answer,
                ok ? "" : "   <-- NOT AS EXPECTED");
    return ok;
}

static bool login_stepping(void *ctx)
{
    const struct sshd_test_login *l = ctx;
    return l->steps >= 2u;
}

enum end_how { HOW_STOP, HOW_KILL, HOW_RESET, HOW_FIN_UNREAD, HOW_DEADLINE,
               HOW_COUNT };

static const char *const how_name[HOW_COUNT] = {
    "sshd stop", "kill request", "connection reset",
    "FIN with bytes unread", "deadline",
};

/* The ending each reason gives while the session waits for its client's
 * next message. Stop: the message is tried on a closed connection. */
static void how_expect(enum end_how how, int phase, struct end_expect *e)
{
    *e = (struct end_expect){ .phase = phase };
    switch (how) {
    case HOW_STOP:
        e->reason = SSHD_END_STOP; e->cancelled = 1; e->attempts = 1;
        e->disconnect = 11;
        break;
    case HOW_KILL:
        e->reason = SSHD_END_KILL; e->cancelled = 1; e->attempts = 1;
        e->sent = 1; e->disconnect = 11;
        break;
    case HOW_RESET:
    case HOW_FIN_UNREAD:
        e->reason = SSHD_END_TRANSPORT; e->kex_fail = 1;
        break;
    default:
        e->reason = SSHD_END_DEADLINE; e->kex_fail = 1; e->timeouts = 1;
        e->attempts = 1; e->sent = 1; e->disconnect = 12;
        break;
    }
}

/* Make `how` happen to a session that runs. */
static void how_do(enum end_how how, struct sshd_test_login *l)
{
    struct sshd_test_stop st = { 0 };
    switch (how) {
    case HOW_STOP:
        l->send_fails = true;       /* the stop resets the connection */
        sshd_test_stop_sessions(l->handle, &st);
        break;
    case HOW_KILL:
        (void)task_kill_deferring(l->task, l->generation);
        break;
    case HOW_RESET:
        sshd_test_peer_gone(l->handle, true);
        break;
    case HOW_FIN_UNREAD:
        (void)sshd_test_ring_push(l->handle, "unread", 6u);
        sshd_test_peer_gone(l->handle, false);
        break;
    default:
        break;                      /* the deadline comes by itself */
    }
}

/*
 * A session that waits for its client's next message, ended for each of
 * the reasons: during key exchange (no authentication request yet), or
 * after a request was answered. One reason, one counter, one disconnect
 * rule, whatever the phase; the phase is what the console line names.
 */
static unsigned end_while_waiting(bool answered)
{
    static struct sshd_test_login l;
    unsigned bad = 0;
    for (unsigned h = 0; h < HOW_COUNT; h++) {
        const enum end_how how = (enum end_how)h;
        l = (struct sshd_test_login){ .user = "xena", .pw = "wrong-pw",
                                      .no_request = !answered };
        sessions_reset();
        sshd_test_release_all_slots();
        struct sshd_stats before, after;
        sshd_get_stats(&before);
        sshd_test_set_preauth_ms(how == HOW_DEADLINE ? 1500u : 30000u);
        bool up = sshd_test_login_start(&l) &&
            wait_sleeping("session waits for its client",
                          answered ? login_answered : login_stepping, &l,
                          TEST_WAIT_S(60)) >= 0;
        if (up) {
            task_sleep_ms(30);      /* into its sleep between two looks */
            how_do(how, &l);
        }
        bool over = up &&
            wait_sleeping("session over", login_over, &l, TEST_WAIT_S(60)) >= 0;
        sshd_get_stats(&after);
        struct end_expect e;
        how_expect(how, answered ? SSHD_PHASE_ANSWERED : SSHD_PHASE_KEX, &e);
        char what[64];
        uart_snprintf(what, sizeof(what), "%s, %s:",
                      answered ? "request answered" : "key exchange",
                      how_name[h]);
        if (!over || !end_row(what, &l, &before, &after, &e)) bad++;
        if (answered && l.auth_answer != SSHD_TEST_AUTH_FAILURE) bad++;
    }
    sessions_reset();
    return bad;
}

static void test_session_ended_during_key_exchange_by_each_reason(void)
{
    TEST_ASSERT_EQUAL_UINT32(0u, end_while_waiting(false));
}

static void test_session_ended_after_an_answer_by_each_reason(void)
{
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add_cheap_user("xena"));
    TEST_ASSERT_EQUAL_UINT32(0u, end_while_waiting(true));
}

/* What the test does inside an accept step, on the session task: read from
 * the connection, make the reason happen, read again. */
static struct {
    enum end_how how;
    int recv_before, recv_after;
    struct sshd_test_buffered left;
    volatile bool wants_kill;   /* the session task waits for a kill request */
} in_step;

static bool step_wants_kill(void *ctx)
{
    (void)ctx;
    return in_step.wants_kill;
}

static void in_step_fn(struct sshd_test_login *l)
{
    uint8_t buf[2];
    (void)sshd_test_ring_push(l->handle, "abcd", 4u);
    in_step.recv_before = sshd_test_io_recv(l->handle, buf, sizeof(buf));
    if (in_step.how == HOW_DEADLINE) {
        task_sleep_ms(2000);        /* past the 1500 ms limit */
    } else if (in_step.how == HOW_KILL) {
        /* A kill comes from another task: the test's own task sends it
         * once this one asks, and this one goes on when the request is on
         * record. */
        in_step.wants_kill = true;
        for (int i = 0; i < 3000 && !kill_defer_requested(); i++) {
            task_sleep_ms(1);
        }
    } else {
        how_do(in_step.how, l);
    }
    in_step.recv_after = sshd_test_io_recv(l->handle, buf, sizeof(buf));
    sshd_test_buffered(l->handle, &in_step.left);
}

/*
 * A reason to end that arrives while wolfSSH_accept runs, after the session
 * task's own look (round 3: S1, C5). wolfSSH_accept handles one client
 * message after another without returning, so the two places every message
 * passes ask too:
 *
 * - the receive hook: with two unread bytes in the ring it reads them
 *   before the reason, and fails after it;
 * - the user-auth callback, before anything else: a request it would have
 *   refused without a check (no password, a password too long to be one,
 *   another method) is not answered with a failure, and a password is not
 *   queued and nothing is derived.
 *
 * And the result of the step is looked at only after the reason: a step
 * that failed with a socket error because `sshd stop` closed the connection
 * under it is a stop (cancelled), not a failed key exchange.
 */
static void test_reason_to_end_found_inside_an_accept_step(void)
{
    static char too_long[PASSWD_MAX_PASSWORD_LEN + 2u];
    static const struct {
        const char  *what;
        enum end_how how;
        const char  *pw;
        bool         not_password, step_fatal;
    } cases[] = {
        { "stop, then a request without a password:", HOW_STOP, "", false, false },
        { "stop, then a password too long:", HOW_STOP, too_long, false, false },
        { "stop, then another method's request:", HOW_STOP, "right-pw", true, false },
        { "stop, then a password:", HOW_STOP, "right-pw", false, false },
        { "kill, then a password:", HOW_KILL, "right-pw", false, false },
        { "kill, then a request without one:", HOW_KILL, "", false, false },
        { "reset, then a password:", HOW_RESET, "right-pw", false, false },
        { "FIN, then a password:", HOW_FIN_UNREAD, "right-pw", false, false },
        { "deadline, then a password:", HOW_DEADLINE, "right-pw", false, false },
        { "deadline, then a request without one:", HOW_DEADLINE, "", false, false },
        { "stop; the step fails, socket error:", HOW_STOP, "right-pw", false, true },
        { "reset; the step fails, socket error:", HOW_RESET, "right-pw", false, true },
        { "kill; the step fails, socket error:", HOW_KILL, "right-pw", false, true },
    };
    enum { CASES = sizeof(cases) / sizeof(cases[0]) };
    static struct sshd_test_login l;
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add_cheap_user("yara"));
    memset(too_long, 'x', sizeof(too_long) - 1u);

    unsigned bad = 0;
    for (unsigned i = 0; i < CASES; i++) {
        l = (struct sshd_test_login){ .user = "yara", .pw = cases[i].pw,
            .not_password = cases[i].not_password,
            .step_fatal = cases[i].step_fatal, .in_step = in_step_fn };
        sessions_reset();
        sshd_test_release_all_slots();
        memset(&in_step, 0, sizeof(in_step));
        in_step.how = cases[i].how;
        passwd_test_kdf_hook = kdf_hook;
        struct sshd_stats before, after;
        sshd_get_stats(&before);
        sshd_test_set_preauth_ms(cases[i].how == HOW_DEADLINE ? 1500u : 30000u);
        bool started = sshd_test_login_start(&l);
        if (started && cases[i].how == HOW_KILL &&
            wait_sleeping("the step asks for its kill", step_wants_kill, NULL,
                          TEST_WAIT_S(60)) >= 0) {
            how_do(HOW_KILL, &l);   /* returns when the task has ended */
        }
        bool over = started &&
            wait_sleeping("session over", login_over, &l, TEST_WAIT_S(60)) >= 0;
        uint32_t runs = kdf.runs;
        sshd_get_stats(&after);
        struct end_expect e;
        how_expect(cases[i].how, cases[i].step_fatal ? SSHD_PHASE_KEX
                                                     : SSHD_PHASE_AUTH_ENTRY, &e);
        bool ok = over && end_row(cases[i].what, &l, &before, &after, &e);
        /* The callback, where it was reached, answered nothing. */
        const int answer = cases[i].step_fatal ? -1 : SSHD_TEST_AUTH_NOT_CHECKED;
        uart_printf("      read before the reason %d, after it %d with %u "
                    "bytes still unread; callback calls %u, derivations %u\n",
                    in_step.recv_before, in_step.recv_after,
                    (unsigned)in_step.left.ring_bytes, (unsigned)l.auth_calls,
                    (unsigned)runs);
        /* The unread bytes stay in the ring, not handed to wolfSSH, except
         * after a stop: that resets the connection and throws them away
         * itself (conn_abort, #1918). */
        const bool ring_ok = (cases[i].how == HOW_STOP)
            ? (in_step.left.ring_bytes == 0u)
            : (in_step.left.ring_bytes >= 2u);
        if (!ok || l.auth_answer != answer || runs != 0u ||
            in_step.recv_before != 2 || in_step.recv_after != -1 ||
            !ring_ok) {
            bad++;
        }
    }
    /* Without a reason to end, the same failed step is a failed key
     * exchange, and the receive hook goes on reading. */
    l = (struct sshd_test_login){ .user = "yara", .pw = "right-pw",
                                  .step_fatal = true };
    sessions_reset();
    sshd_test_release_all_slots();
    struct sshd_stats before, after;
    sshd_get_stats(&before);
    sshd_test_set_preauth_ms(30000u);
    bool over = sshd_test_login_start(&l) &&
        wait_sleeping("session over", login_over, &l, TEST_WAIT_S(60)) >= 0;
    sshd_get_stats(&after);
    sessions_reset();
    uart_printf("  the step fails with no reason to end: kex_fail +%u, "
                "cancelled +%u, ended for %s\n",
                (unsigned)(after.kex_failed - before.kex_failed),
                (unsigned)(after.sessions_cancelled - before.sessions_cancelled),
                end_name(l.end_reason));

    TEST_ASSERT_TRUE_MESSAGE(bad == 0u,
        "a reason to end found inside an accept step was not acted on as the "
        "table in docs/ssh.md says (rows marked above)");
    TEST_ASSERT_TRUE(over);
    TEST_ASSERT_EQUAL_UINT32(1u, after.kex_failed - before.kex_failed);
    TEST_ASSERT_EQUAL_UINT32(0u, after.sessions_cancelled - before.sessions_cancelled);
    TEST_ASSERT_EQUAL_INT(-1, l.end_reason);
}

static bool kdf_deriving(void *ctx)
{
    (void)ctx;
    return kdf.in_flight >= 1;
}

/*
 * A reason to end that arrives while the session's own derivation runs, or
 * after the password was accepted and the rest of the handshake is under
 * way: the derivation cannot be interrupted, its result is not used (a
 * right password does not log in), and the console line says where the
 * login was (C7). "Accepted" is not "a request was answered, waiting for
 * the next": the line of a session that ends there must not read like a
 * failed password.
 */
static void test_session_ended_during_its_check_or_after_it(void)
{
    static struct sshd_test_login l;
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add_cheap_user("zoe"));

    unsigned bad = 0;
    bool left_queue = false;
    /* Where the login is when the reason comes:
     *   CHECK     in its own derivation, which takes 1500 ms here;
     *   ACCEPTED  the password was accepted and the client has not opened
     *             its session yet: the accept steps want to read, as
     *             wolfSSH_accept's do (a client that authenticates and
     *             then opens nothing stays here until the deadline);
     *   DONE      inside the step that ends the handshake. */
    enum { AT_CHECK, AT_ACCEPTED, AT_DONE, AT_COUNT };
    static const char *const at_name[AT_COUNT] = {
        "derivation running", "password accepted, session not opened",
        "last step of the login",
    };
    static const int at_phase[AT_COUNT] = {
        SSHD_PHASE_RESULT_UNUSED, SSHD_PHASE_ACCEPTED, SSHD_PHASE_DONE,
    };
    /* The kill request waits for the task to leave its section, so how_do
     * returns only when the session has ended. The deadline of the two
     * other places is in test_session_result_after_deadline_is_not_used. */
    static const struct { int at; enum end_how how; } cases[] = {
        { AT_CHECK, HOW_STOP }, { AT_CHECK, HOW_RESET }, { AT_CHECK, HOW_KILL },
        { AT_ACCEPTED, HOW_STOP }, { AT_ACCEPTED, HOW_RESET },
        { AT_ACCEPTED, HOW_FIN_UNREAD }, { AT_ACCEPTED, HOW_KILL },
        { AT_ACCEPTED, HOW_DEADLINE },
        { AT_DONE, HOW_STOP }, { AT_DONE, HOW_RESET }, { AT_DONE, HOW_KILL },
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const int at = cases[i].at;
        const bool in_check = (at == AT_CHECK);
        const enum end_how how = cases[i].how;
        l = (struct sshd_test_login){ .user = "zoe", .pw = "right-pw",
            .after_auth_ms = (at == AT_DONE) ? 1500u : 0u,
            .open_wait_ms = (at == AT_ACCEPTED) ? 20000u : 0u };
        sessions_reset();
        sshd_test_release_all_slots();
        kdf.dwell_ms = in_check ? 1500u : 0u;
        passwd_test_kdf_hook = kdf_hook;
        struct sshd_stats before, after;
        sshd_get_stats(&before);
        sshd_test_set_preauth_ms(how == HOW_DEADLINE ? 1500u : 30000u);
        bool up = sshd_test_login_start(&l) &&
            wait_sleeping(at_name[at], in_check ? kdf_deriving : login_answered,
                          in_check ? NULL : (void *)&l, TEST_WAIT_S(60)) >= 0;
        if (up && how != HOW_DEADLINE) {
            task_sleep_ms(50);
            how_do(how, &l);
        }
        bool over = up &&
            wait_sleeping("session over", login_over, &l, TEST_WAIT_S(60)) >= 0;
        uint32_t runs = kdf.runs;
        sshd_get_stats(&after);
        struct end_expect e;
        how_expect(how, at_phase[at], &e);
        char what[80];
        uart_snprintf(what, sizeof(what), "%s, %s:", at_name[at], how_name[how]);
        if (!over || !end_row(what, &l, &before, &after, &e) || runs != 1u ||
            l.authed) {
            bad++;
        }
        if (in_check) left_queue = left_queue || l.left_queue;
    }
    sessions_reset();
    TEST_ASSERT_TRUE_MESSAGE(bad == 0u,
        "a session ended during or after its password check was not handled "
        "as the table in docs/ssh.md says (rows marked above)");
    TEST_ASSERT_FALSE_MESSAGE(left_queue,
        "a check that ran was reported as given up in the queue");
}

/*
 * A connection that is lost for good with received bytes still unread
 * (round 3, C1): in the ring, or in the buffer that did not fit the ring
 * yet. The session waits for its password check and cannot read them, so
 * "everything was read" never comes; the lost connection alone has to end
 * the wait. Before the fix both sessions kept their place until the turn
 * came and a derivation ran for nobody.
 */
static void test_lost_connection_with_unread_bytes_leaves_the_queue(void)
{
    static struct kdf_check holder =
        { .user = "anke", .pw = "right-pw", .wait_ms = PASSWD_KDF_WAIT_MS };
    static struct sshd_test_login in_ring, in_pending;
    struct sshd_test_login *const l[2] = { &in_ring, &in_pending };
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add_cheap_user("anke"));

    sessions_reset();
    sshd_test_release_all_slots();
    in_ring    = (struct sshd_test_login){ .user = "anke", .pw = "right-pw" };
    in_pending = (struct sshd_test_login){ .user = "anke", .pw = "right-pw" };
    struct sshd_stats before, after;
    sshd_get_stats(&before);
    kdf.hold = true;
    passwd_test_kdf_hook = kdf_hook;
    bool held_turn = kdf_check_start(&holder, 1u) &&
        wait_sleeping("holder has the turn", kdf_is_holding, NULL,
                        TEST_WAIT_S(60)) >= 0;
    bool queued = held_turn && sshd_test_login_start(l[0]) &&
        sshd_test_login_start(l[1]) &&
        wait_sleeping("two checks queued", kdf_n_queued,
                        (void *)(uintptr_t)2u, TEST_WAIT_S(60)) >= 0;
    struct sshd_test_buffered buffered[2] = { { 0 }, { 0 } };
    bool put = false;
    if (queued) {
        put = sshd_test_ring_push(l[0]->handle, "unread", 6u) == 6u &&
              sshd_test_rx_pending_put(l[1]->handle, 100u);
        sshd_test_peer_gone(l[0]->handle, true);
        sshd_test_peer_gone(l[1]->handle, true);
        sshd_test_buffered(l[0]->handle, &buffered[0]);
        sshd_test_buffered(l[1]->handle, &buffered[1]);
    }
    bool over = queued;
    for (unsigned i = 0; i < 2u; i++) {
        over = over && wait_sleeping("session of a lost connection",
                                     login_over, l[i], TEST_WAIT_S(60)) >= 0;
    }
    bool still_held = kdf.holding;
    uint32_t runs = kdf.runs;       /* the holder's only */
    struct passwd_kdf_stats ks;
    passwd_kdf_get_stats(&ks);
    sshd_get_stats(&after);
    kdf_finish(&holder, 1);
    sessions_reset();

    uart_printf("  2 connections reset with their checks queued and bytes "
                "unread: ring %u bytes / pending buffer %d, \"all read\" %d "
                "%d; sessions over %d with the turn still held %d, %u "
                "derivation, %u left in the queue, kex_fail +%u; ended for "
                "%s/%s and %s/%s\n", (unsigned)buffered[0].ring_bytes,
                (int)buffered[1].pending, (int)buffered[0].at_eof,
                (int)buffered[1].at_eof, (int)over, (int)still_held,
                (unsigned)runs, (unsigned)ks.queued,
                (unsigned)(after.kex_failed - before.kex_failed),
                end_name(l[0]->end_reason), phase_name(l[0]->end_phase),
                end_name(l[1]->end_reason), phase_name(l[1]->end_phase));
    TEST_ASSERT_TRUE(held_turn);
    TEST_ASSERT_TRUE(queued);
    TEST_ASSERT_TRUE(put);
    /* The state the old test for "client gone" never accepted. */
    TEST_ASSERT_EQUAL_UINT32(6u, buffered[0].ring_bytes);
    TEST_ASSERT_TRUE(buffered[1].pending);
    TEST_ASSERT_FALSE(buffered[0].at_eof);
    TEST_ASSERT_FALSE(buffered[1].at_eof);
    TEST_ASSERT_TRUE_MESSAGE(over,
        "a session whose connection was lost kept its place in the queue");
    TEST_ASSERT_TRUE_MESSAGE(still_held,
        "the sessions ended only after the turn was given up");
    TEST_ASSERT_TRUE_MESSAGE(runs == 1u,
        "a derivation ran for a connection that was lost");
    TEST_ASSERT_EQUAL_UINT32(0u, ks.queued);
    for (unsigned i = 0; i < 2u; i++) {
        TEST_ASSERT_EQUAL_INT(SSHD_END_TRANSPORT, l[i]->end_reason);
        TEST_ASSERT_EQUAL_INT(SSHD_PHASE_NOT_CHECKED, l[i]->end_phase);
        TEST_ASSERT_TRUE(l[i]->left_queue);
        TEST_ASSERT_EQUAL_UINT32(0u, l[i]->disconnect_attempts);
    }
    TEST_ASSERT_EQUAL_UINT32(2u, after.kex_failed - before.kex_failed);
    TEST_ASSERT_EQUAL_UINT32(before.active, after.active);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, holder.rc);
}

/* ---- round 3: a task killed between two steps of a release (C4) ---- */

static struct {
    struct task *volatile target;   /* the task to stop in the hook; NULL:
                                       whichever task gets there first */
    volatile int  where;            /* SSHD_TEST_AT_* to stop at */
    volatile bool reached;
    struct task *volatile task;     /* the task that was stopped */
    volatile uint32_t generation;
} rel;

static void rel_hook(int where)
{
    if (where != rel.where || rel.reached) return;
    if (rel.target != NULL && task_current() != rel.target) return;
    rel.task = task_current();
    rel.generation = task_current()->generation;
    rel.reached = true;
    for (;;) {
        task_sleep_ms(5);           /* until the test kills this task */
    }
}

static bool rel_reached(void *ctx)
{
    (void)ctx;
    return rel.reached;
}

static bool rel_task_gone(void *ctx)
{
    (void)ctx;
    return kill_defer_task_gone(
        kill_defer_task_token_of(rel.task, rel.generation));
}

/*
 * The ownership rule (docs/ssh.md, "What a session holds"): a task that
 * dies between two steps of a release leaves everything where the next
 * release finds it. Two boundaries, each with a task stopped (task_kill)
 * right at it:
 *
 * 1. the release task of session_reap.h, which releases what a dead
 *    logged-in session left (conn_release), after it has closed what the
 *    shell session held and before it gives the shell session, the I/O
 *    object and the slot back.
 * 2. a logged-in session's own task in its teardown (conn_release), at the
 *    same point.
 *
 * In both cases a new release task gives back the shell session (pool
 * count) and the I/O object (kbuf regions), once. (Before #1918 this
 * branch had a reaper of its own, and these were its two boundaries.)
 */
static void test_release_survives_a_kill_at_each_boundary(void)
{
    static struct sshd_test_login s;
    prepare_fs_or_skip();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add_cheap_user("bodo"));

    bool ok[2] = { false, false };
    bool held_at_kill[2] = { false, false };
    uint32_t waiting[2] = { 0, 0 }, released[2] = { 0, 0 };
    uint32_t pool[2][3] = { { 0 } };
    size_t kbuf[2][3] = { { 0 } };
    for (unsigned b = 0; b < 2u; b++) {
        sessions_reset();
        sshd_test_release_all_slots();
        sshd_test_set_preauth_ms(30000u);
        memset((void *)&rel, 0, sizeof(rel));
        pool[b][0] = shell_session_pool_in_use();
        kbuf[b][0] = kbuf_region_count();
        uint32_t released_before = sshd_test_orphans_released();
        s = (struct sshd_test_login){ .user = "bodo", .pw = "right-pw",
                                      .hold_after_auth = true };
        bool up = sshd_test_login_start(&s) &&
            wait_sleeping("session logged in", login_holding, &s,
                          TEST_WAIT_S(120)) >= 0;
        if (up && b == 0u) {
            /* The session's task dies; the release task starts the release
             * of what it left and is stopped inside it. */
            rel.where  = SSHD_TEST_AT_ORPHAN_RELEASE;
            rel.target = NULL;
            sshd_test_set_release_hook(rel_hook);
            up = task_kill(s.task, s.generation) == TASK_KILL_OK &&
                 wait_sleeping("session task gone", login_task_gone, &s,
                               TEST_WAIT_S(60)) >= 0;
            session_reap_poll();
        } else if (up) {
            /* The session ends by itself and is stopped in its teardown. */
            rel.where  = SSHD_TEST_AT_DETACH;
            rel.target = s.task;
            sshd_test_set_release_hook(rel_hook);
            struct sshd_test_stop st = { 0 };
            s.send_fails = true;
            sshd_test_stop_sessions(s.handle, &st);
        }
        up = up && wait_sleeping("task at the boundary", rel_reached, NULL,
                                 TEST_WAIT_S(60)) >= 0;
        /* At the boundary nothing is given back yet, and all of it is on
         * record in the slot, which waits for the release task (1) or is
         * still the session's (2). */
        pool[b][1] = shell_session_pool_in_use();
        kbuf[b][1] = kbuf_region_count();
        waiting[b] = sshd_test_orphans_waiting();
        held_at_kill[b] = sshd_test_slot_has_shell(s.handle) &&
                          waiting[b] == ((b == 0u) ? 1u : 0u);
        if (up) {
            up = task_kill(rel.task, rel.generation) == TASK_KILL_OK &&
                 wait_sleeping("task at the boundary gone", rel_task_gone,
                               NULL, TEST_WAIT_S(60)) >= 0;
        }
        sshd_test_set_release_hook(NULL);
        uint32_t free_slots = sshd_test_reap();     /* a new release task */
        (void)sshd_test_reap();                     /* and one more: no
                                                       second release */
        pool[b][2] = shell_session_pool_in_use();
        kbuf[b][2] = kbuf_region_count();
        released[b] = sshd_test_orphans_released() - released_before;
        ok[b] = up && free_slots == SSHD_MAX_SESSIONS &&
                sshd_test_orphans_waiting() == 0u;
        uart_printf("  task killed in %s: on record at the kill %d; shell "
                    "sessions in use %u -> %u -> %u, kbuf regions %u -> %u "
                    "-> %u, %u released by the next look, %u of %u slots "
                    "free\n",
                    b == 0u ? "the release of a dead session's things"
                            : "a session's own teardown",
                    (int)held_at_kill[b], (unsigned)pool[b][0],
                    (unsigned)pool[b][1], (unsigned)pool[b][2],
                    (unsigned)kbuf[b][0], (unsigned)kbuf[b][1],
                    (unsigned)kbuf[b][2], (unsigned)released[b],
                    (unsigned)free_slots, (unsigned)SSHD_MAX_SESSIONS);
    }
    sshd_test_set_release_hook(NULL);
    sessions_reset();
    sshd_test_release_all_slots();

    for (unsigned b = 0; b < 2u; b++) {
        TEST_ASSERT_TRUE(ok[b]);
        TEST_ASSERT_EQUAL_UINT32(pool[b][0] + 1u, pool[b][1]);
        TEST_ASSERT_TRUE_MESSAGE(held_at_kill[b],
            "at the boundary the shell session and I/O object were not on "
            "record any more");
        TEST_ASSERT_TRUE_MESSAGE(pool[b][2] == pool[b][0],
            "a shell session was lost to a task killed inside its release");
        TEST_ASSERT_TRUE_MESSAGE(kbuf[b][2] == kbuf[b][0],
            "a shell I/O object was lost to a task killed inside its release");
        TEST_ASSERT_EQUAL_UINT32(1u, released[b]);
    }
}

#endif /* ENABLE_BOOT_TESTS */

/* Tests that need the password callback; a NET_SSHD_DEMO_ALLOW_ALL build
 * registers one that accepts every login and checks nothing (round 3, C8). */
#if defined(NET_SSHD_DEMO_ALLOW_ALL) && NET_SSHD_DEMO_ALLOW_ALL
#define RUN_PASSWORD_TEST(t) \
    do { (void)(t); \
         uart_printf("[SKIP] " #t ": NET_SSHD_DEMO_ALLOW_ALL build, no " \
                     "password check in the daemon\n"); } while (0)
#else
#define RUN_PASSWORD_TEST(t) RUN_TEST(t)
#endif

int test_suite_passwd(void)
{
    UnityBegin("passwd (scrypt + /mnt/files/etc/passwd)");

    /* Length / null-arg checks run first — they don't need a mounted
     * FS so they work on every target. */
    RUN_TEST(test_set_rejects_overlong_username);
    RUN_TEST(test_set_rejects_overlong_password);
    RUN_TEST(test_adduser_rejects_overlong_username);
    RUN_TEST(test_null_inputs_return_BAD_ARG);

    /* The scrypt-path tests require the wolf_heap + littlefs mount. */
    RUN_TEST(test_any_users_false_when_file_missing);
    RUN_TEST(test_adduser_verify_roundtrip);
    RUN_TEST(test_verify_wrong_password_returns_E_WRONG);
    RUN_TEST(test_verify_unknown_user_returns_E_NOT_FOUND);
    RUN_TEST(test_adduser_refuses_duplicate);
    RUN_TEST(test_deluser_refuses_last_user);

#if defined(ENABLE_BOOT_TESTS)
    /* One scrypt derivation at a time (#1838). */
    RUN_TEST(test_two_checks_at_once_both_succeed);
    RUN_TEST(test_check_without_turn_reports_busy);
    RUN_TEST(test_check_without_memory_reports_nomem);
    RUN_TEST(test_guessing_checks_do_not_keep_right_password_out);
    RUN_TEST(test_killed_waiter_does_not_block_the_queue);
    /* The limit on a check, the liveness of the queue's places, and the
     * daemon's session task (review round 1). */
    RUN_TEST(test_expired_limit_takes_no_turn);
    RUN_TEST(test_turn_reached_after_limit_is_not_taken);
    RUN_TEST(test_queue_full_of_dead_places_recovers);
    RUN_TEST(test_live_waiter_is_not_dropped);
    RUN_PASSWORD_TEST(test_session_login_and_failure_answers);
    RUN_PASSWORD_TEST(test_session_without_memory_is_disconnected);
    RUN_PASSWORD_TEST(test_session_deadline_ends_the_wait);
    RUN_PASSWORD_TEST(test_session_result_after_deadline_is_not_used);
    RUN_PASSWORD_TEST(test_stop_during_queued_check);
    RUN_PASSWORD_TEST(test_kill_of_queued_session_keeps_nothing);
    RUN_PASSWORD_TEST(test_slot_of_dead_session_task_is_given_back);
    RUN_TEST(test_kill_claimed_before_the_session_begins);
    /* Review round 2. */
    RUN_TEST(test_cancel_seen_with_the_turn_taken_derives_nothing);
    RUN_TEST(test_each_scrypt_request_refused_is_nomem_for_all);
    RUN_PASSWORD_TEST(test_lost_client_gives_up_its_place_in_the_queue);
    RUN_PASSWORD_TEST(test_stop_while_waiting_for_the_client_is_a_stop);
    RUN_PASSWORD_TEST(test_stop_without_a_listener_ends_a_session);
    RUN_TEST(test_dead_logged_in_sessions_give_everything_back);
    /* Review round 3: every phase and reason of the table in docs/ssh.md
     * ("How a session ends before login"), and the ownership rule. The
     * rows of the table that the tests above cover: a password waiting for
     * its turn with stop, kill request, lost client and deadline; a
     * derivation or handshake that ends after the deadline; no memory. */
    RUN_TEST(test_session_ended_during_key_exchange_by_each_reason);
    RUN_PASSWORD_TEST(test_session_ended_after_an_answer_by_each_reason);
    RUN_PASSWORD_TEST(test_reason_to_end_found_inside_an_accept_step);
    RUN_PASSWORD_TEST(test_session_ended_during_its_check_or_after_it);
    RUN_PASSWORD_TEST(test_lost_connection_with_unread_bytes_leaves_the_queue);
    RUN_TEST(test_release_survives_a_kill_at_each_boundary);
    sessions_reset();
    kdf_reset();
    {
        struct lfs_mount *mnt = resolve_passwd_mount();
        if (mnt) {
            (void)littlefs_remove(mnt, PASSWD_LFS_PATH);
        }
    }
#endif

    return UnityEnd();
}

#else  /* !NET_SSHD */

typedef int test_passwd_placeholder_t;

#endif /* NET_SSHD */
