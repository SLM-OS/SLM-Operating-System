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
#include "littlefs_slm.h"
#include "sched.h"
#include "smp.h"
#include "sshd.h"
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
            (void)test_wait_until("password check task gone", kdf_check_gone,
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
        test_wait_until("first check", kdf_check_gone, &c[0], TEST_WAIT_S(240)) >= 0 &&
        test_wait_until("second check", kdf_check_gone, &c[1], TEST_WAIT_S(240)) >= 0;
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
        test_wait_until("holder has the turn", kdf_is_holding, NULL,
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
 * behind; the next check drops it and runs.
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
        test_wait_until("holder has the turn", kdf_is_holding, NULL,
                        TEST_WAIT_S(60)) >= 0;
    bool queued = held && kdf_check_start(&c[1], 2u) &&
        test_wait_until("waiter queued", kdf_one_queued, NULL,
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

#endif /* ENABLE_BOOT_TESTS */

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
