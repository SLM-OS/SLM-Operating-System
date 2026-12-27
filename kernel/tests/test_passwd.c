/*
 * test_passwd.c — password database + scrypt verify regression coverage
 *                 (#199d / #896).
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
 * No test here opens /mnt/files/etc/passwd. `ktest` runs these tests on a
 * board that has accounts (they removed the file, and one left an account
 * in it): every test begins the SSH test fixture (sshd_test.h), whose task
 * passwd.c gives the fixture's own file, PASSWD_TEST_LFS, and ends it
 * before its first assertion, which removes that file. A kernel that is
 * not a test kernel has no such fixture, and every test is skipped there.
 * Tests also skip if /mnt/files isn't mounted in this build target.
 *
 * Gated on NET_SSHD so the TU only compiles when the daemon (and
 * therefore passwd.c) is built. Placeholder typedef keeps the file
 * non-empty under -Wpedantic when the gate is off.
 */

#if defined(NET_SSHD)

#include "passwd.h"
#include "sshd_test.h"
#include "littlefs_slm.h"
#include "lfs.h"
#include "uart.h"
#include "unity.h"
#include "test_harness.h"
#include "vfs.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static struct lfs_mount *resolve_passwd_mount(void)
{
    const char *subpath = NULL;
    return (struct lfs_mount *)vfs_get_mount_ctx("/mnt/files", &subpath);
}

static struct lfs_mount *pw_mnt;    /* the mount, while a test's fixture is begun */
static const char *pw_skip;         /* why the test cannot run here */

static void pw_remove_files(struct lfs_mount *mnt)
{
    (void)littlefs_remove(mnt, PASSWD_TEST_LFS);
    (void)littlefs_remove(mnt, PASSWD_TEST_TMP_LFS);
}

static void pw_cost(bool cheap)
{
#if defined(ENABLE_BOOT_TESTS)
    passwd_test_fixture_log2_n = cheap ? 10 : PASSWD_SCRYPT_LOG2_N;
#else
    (void)cheap;
#endif
}

/* Begins the fixture: from here until pw_end() the running task's passwd_*
 * calls use the fixture's own file, which starts absent. False: nothing was
 * begun and pw_skip says why. */
static bool pw_begin(void)
{
    pw_skip = NULL;
    struct lfs_mount *mnt = resolve_passwd_mount();
    if (!mnt) {
        pw_skip = "/mnt/files not mounted on this target";
        return false;
    }
    if (!sshd_test_fixture_begin()) {
        pw_skip = "no SSH test fixture here (another task owns it, or this is "
                  "not a test kernel)";
        return false;
    }
    pw_remove_files(mnt);
    pw_mnt = mnt;
    return true;
}

/* Ends it. Every test calls this before its first assertion, so a failed
 * test leaves no file and no fixture behind either. */
static void pw_end(void)
{
    pw_cost(false);
    if (pw_mnt != NULL) {
        pw_remove_files(pw_mnt);
        pw_mnt = NULL;
    }
    sshd_test_fixture_end();
}

#define PW_BEGIN_OR_SKIP()                      \
    do {                                        \
        if (!pw_begin()) {                      \
            TEST_IGNORE_MESSAGE(pw_skip);       \
        }                                       \
    } while (0)

/* For test_harness_reset_fixtures(): what a run of this suite that did not
 * end may have left. */
void test_passwd_reset(void)
{
    struct lfs_mount *mnt = resolve_passwd_mount();
    if (mnt != NULL) {
        pw_remove_files(mnt);
    }
    pw_mnt = NULL;
    pw_cost(false);
}

static bool pw_file_exists(struct lfs_mount *mnt, const char *path)
{
    int fd = littlefs_file_open(mnt, path, LFS_O_RDONLY);
    if (fd >= 0) {
        (void)littlefs_file_close(mnt, fd);
    }
    return fd >= 0;
}

/* The fixture itself: its task's calls go to the fixture's file and to no
 * other, the file is made there by an adduser, and it is gone, with the
 * fixture, when the test ends. */
static void test_passwd_fixture_uses_its_own_file(void)
{
#if defined(ENABLE_BOOT_TESTS)
    const bool own_before = strcmp(passwd_test_file(), PASSWD_TEST_LFS) == 0;
    PW_BEGIN_OR_SKIP();
    struct lfs_mount *mnt = pw_mnt;
    pw_cost(true);
    const bool own_during = strcmp(passwd_test_file(), PASSWD_TEST_LFS) == 0;
    const bool file_before = pw_file_exists(mnt, PASSWD_TEST_LFS);
    const int add = passwd_adduser("alice", "alice-pw");
    const bool file_made = pw_file_exists(mnt, PASSWD_TEST_LFS);
    const int login = passwd_verify("alice", "alice-pw");
    pw_end();
    const bool own_after = strcmp(passwd_test_file(), PASSWD_TEST_LFS) == 0;
    const bool file_left = pw_file_exists(mnt, PASSWD_TEST_LFS) ||
                           pw_file_exists(mnt, PASSWD_TEST_TMP_LFS);
    const bool fixture_left = sshd_test_fixture_task();

    TEST_ASSERT_FALSE_MESSAGE(own_before, "a task without the fixture uses its file");
    TEST_ASSERT_TRUE_MESSAGE(own_during, "the fixture's task does not use the fixture's file");
    TEST_ASSERT_FALSE_MESSAGE(file_before, "the fixture's file was there when the test began");
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add);
    TEST_ASSERT_TRUE_MESSAGE(file_made, "adduser did not write the fixture's file");
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, login);
    TEST_ASSERT_FALSE_MESSAGE(own_after, "the task still uses the fixture's file afterwards");
    TEST_ASSERT_FALSE_MESSAGE(file_left, "the fixture's file was left behind");
    TEST_ASSERT_FALSE_MESSAGE(fixture_left, "the fixture was not ended");
#else
    TEST_IGNORE_MESSAGE("needs a test kernel");
#endif
}

static void test_any_users_false_when_file_missing(void)
{
    PW_BEGIN_OR_SKIP();
    const bool any = passwd_any_users();
    pw_end();
    TEST_ASSERT_FALSE(any);
}

static void test_adduser_verify_roundtrip(void)
{
    PW_BEGIN_OR_SKIP();

    /* Add a user — exercises rng_get_bytes for the salt, derive_hash
     * over scrypt at N=2^15, the PHC-formatted line write, and the
     * atomic rename. */
    const int add = passwd_adduser("alice", "correct-horse-battery-staple");
    /* File now has one entry. */
    const bool any = passwd_any_users();
    /* Right password verifies. */
    const int login = passwd_verify("alice", "correct-horse-battery-staple");
    pw_end();

    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add);
    TEST_ASSERT_TRUE(any);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, login);
}

static void test_verify_wrong_password_returns_E_WRONG(void)
{
    PW_BEGIN_OR_SKIP();
    const int add = passwd_adduser("bob", "hunter2");
    const int login = passwd_verify("bob", "wrong-guess");
    pw_end();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_WRONG, login);
}

static void test_verify_unknown_user_returns_E_NOT_FOUND(void)
{
    PW_BEGIN_OR_SKIP();
    const int add = passwd_adduser("carol", "secret");
    const int login = passwd_verify("nonexistent", "anything");
    pw_end();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_NOT_FOUND, login);
}

static void test_adduser_refuses_duplicate(void)
{
    PW_BEGIN_OR_SKIP();
    const int first = passwd_adduser("dave", "first");
    const int second = passwd_adduser("dave", "second");
    pw_end();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, first);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_EXISTS, second);
}

static void test_deluser_refuses_last_user(void)
{
    PW_BEGIN_OR_SKIP();
    const int add = passwd_adduser("eve", "onlyone");
    /* The bootstrap-safety promise: refuse to delete the only
     * remaining user so the daemon can't lock the operator out. */
    const int del = passwd_deluser("eve");
    /* User is still there. */
    const int login = passwd_verify("eve", "onlyone");
    pw_end();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_LAST_USER, del);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, login);
}

/* The four tests below expect a refusal before the file is read. They run
 * inside the fixture all the same: a refusal that regressed would then
 * write the fixture's file, not the board's. */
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

    PW_BEGIN_OR_SKIP();
    const int rc = passwd_set(long_name, "anything");
    pw_end();
    TEST_ASSERT_EQUAL_INT(PASSWD_E_BAD_ARG, rc);
}

static void test_set_rejects_overlong_password(void)
{
    char long_pw[PASSWD_MAX_PASSWORD_LEN + 16u + 1u];
    for (size_t i = 0; i < sizeof(long_pw) - 1u; i++) {
        long_pw[i] = 'B';
    }
    long_pw[sizeof(long_pw) - 1u] = '\0';

    PW_BEGIN_OR_SKIP();
    const int rc = passwd_set("name", long_pw);
    pw_end();
    TEST_ASSERT_EQUAL_INT(PASSWD_E_BAD_ARG, rc);
}

static void test_adduser_rejects_overlong_username(void)
{
    char long_name[PASSWD_MAX_USERNAME_LEN + 64u + 1u];
    for (size_t i = 0; i < sizeof(long_name) - 1u; i++) {
        long_name[i] = 'A';
    }
    long_name[sizeof(long_name) - 1u] = '\0';

    PW_BEGIN_OR_SKIP();
    const int rc = passwd_adduser(long_name, "anything");
    pw_end();
    TEST_ASSERT_EQUAL_INT(PASSWD_E_BAD_ARG, rc);
}

static void test_null_inputs_return_BAD_ARG(void)
{
    int rc[7];
    PW_BEGIN_OR_SKIP();
    rc[0] = passwd_verify(NULL, "x");
    rc[1] = passwd_verify("x", NULL);
    rc[2] = passwd_adduser(NULL, "x");
    rc[3] = passwd_adduser("x", NULL);
    rc[4] = passwd_set(NULL, "x");
    rc[5] = passwd_set("x", NULL);
    rc[6] = passwd_deluser(NULL);
    pw_end();
    for (size_t i = 0; i < sizeof(rc) / sizeof(rc[0]); i++) {
        TEST_ASSERT_EQUAL_INT(PASSWD_E_BAD_ARG, rc[i]);
    }
}

/* review-2 NET-7: a name the file cannot hold as a login is refused by
 * passwd_adduser and passwd_set with PASSWD_E_BAD_NAME, and nothing is
 * written. Both returned PASSWD_OK and wrote a line that the reader skips
 * as malformed (empty name), takes for a comment ('#') or splits at the
 * wrong ':' or at the line feed, so the account could never log in.
 *
 * `bad` is the list of names, `rule` the rule they break (for the failure
 * line): one test per rule, so a rule that stops being applied fails the
 * test that names it. */
static void bad_names_refused(const char *rule, const char *const *bad, size_t count)
{
    static char msg[96];
    PW_BEGIN_OR_SKIP();
    struct lfs_mount *mnt = pw_mnt;
    int wrong = -1, wrong_add = 0, wrong_set = 0;
    for (size_t i = 0; i < count && wrong < 0; i++) {
        const int add = passwd_adduser(bad[i], "pw");
        const int set = passwd_set(bad[i], "pw");
        if (add != PASSWD_E_BAD_NAME || set != PASSWD_E_BAD_NAME) {
            wrong = (int)i;
            wrong_add = add;
            wrong_set = set;
        }
    }
    /* Nothing was written: no user, and no file at all. */
    const bool any = passwd_any_users();
    const bool file = pw_file_exists(mnt, PASSWD_TEST_LFS);
    pw_end();

    if (wrong >= 0) {
        uart_snprintf(msg, sizeof(msg), "%s, name %d: adduser %d, passwd %d, expected %d",
                      rule, wrong, wrong_add, wrong_set, (int)PASSWD_E_BAD_NAME);
        TEST_FAIL_MESSAGE(msg);
    }
    TEST_ASSERT_FALSE_MESSAGE(any, rule);
    TEST_ASSERT_FALSE_MESSAGE(file, "a refused name left a passwd file");
}

static void test_bad_name_empty_is_refused(void)
{
    static const char *const bad[] = { "" };
    bad_names_refused("an empty name", bad, sizeof(bad) / sizeof(bad[0]));
}

static void test_bad_name_leading_hash_is_refused(void)
{
    static const char *const bad[] = { "#root", "#" };
    bad_names_refused("a name that starts with '#'", bad, sizeof(bad) / sizeof(bad[0]));
}

static void test_bad_name_with_colon_is_refused(void)
{
    static const char *const bad[] = { "ro:ot", ":root", "root:" };
    bad_names_refused("a name with ':'", bad, sizeof(bad) / sizeof(bad[0]));
}

static void test_bad_name_with_control_char_is_refused(void)
{
    static const char *const bad[] = { "ro\not", "ro\rot", "ro\tot", "ro\x7fot" };
    bad_names_refused("a name with a control character", bad, sizeof(bad) / sizeof(bad[0]));
}

/* All of them in one file, as before, and what must still work: a name with
 * '#' after its first character, and no bad name became a user under a
 * shorter name. Cheap hashes: the name check is what is tested, not the
 * scrypt cost. */
static void test_bad_names_are_refused_and_not_written(void)
{
    static const char *const bad[] = {
        "", "#root", "#", "ro:ot", ":root", "root:", "ro\not", "ro\rot", "ro\tot",
    };
    PW_BEGIN_OR_SKIP();
    struct lfs_mount *mnt = pw_mnt;
    pw_cost(true);
    bool all_refused = true;
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        const int add = passwd_adduser(bad[i], "pw");
        const int set = passwd_set(bad[i], "pw");
        if (add != PASSWD_E_BAD_NAME || set != PASSWD_E_BAD_NAME) {
            uart_printf("  bad name %u: adduser %d, passwd %d, expected %d for both\n",
                        (unsigned)i, add, set, (int)PASSWD_E_BAD_NAME);
            all_refused = false;
        }
    }
    const bool any = passwd_any_users();
    const bool file = pw_file_exists(mnt, PASSWD_TEST_LFS);

    const int add = passwd_adduser("ro#ot", "pw-a");
    const int set = passwd_set("ro#ot", "pw-b");
    const int login = passwd_verify("ro#ot", "pw-b");
    const int hash_name = passwd_verify("#root", "pw");
    const int cut_name = passwd_verify("ro", "pw");
    pw_end();
    const bool left = pw_file_exists(mnt, PASSWD_TEST_LFS);

    TEST_ASSERT_TRUE_MESSAGE(all_refused, "a bad name was not refused (see above)");
    TEST_ASSERT_FALSE(any);
    TEST_ASSERT_FALSE_MESSAGE(file, "a refused name left a passwd file");
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, set);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, login);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_NOT_FOUND, hash_name);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_NOT_FOUND, cut_name);
    TEST_ASSERT_FALSE_MESSAGE(left, "the test left its account file behind");
}

int test_suite_passwd(void)
{
    UnityBegin("passwd (scrypt + the fixture's own passwd file)");

    RUN_TEST(test_passwd_fixture_uses_its_own_file);

    /* Length / null-arg checks. */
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
    RUN_TEST(test_bad_name_empty_is_refused);
    RUN_TEST(test_bad_name_leading_hash_is_refused);
    RUN_TEST(test_bad_name_with_colon_is_refused);
    RUN_TEST(test_bad_name_with_control_char_is_refused);
    RUN_TEST(test_bad_names_are_refused_and_not_written);

    return UnityEnd();
}

#else  /* !NET_SSHD */

typedef int test_passwd_placeholder_t;

#endif /* NET_SSHD */
