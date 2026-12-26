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
#include "lfs.h"
#include "uart.h"
#include "unity.h"
#include "vfs.h"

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

/* review-2 NET-7: a name the file cannot hold as a login is refused by
 * passwd_adduser and passwd_set with PASSWD_E_BAD_NAME, and nothing is
 * written. Both returned PASSWD_OK and wrote a line that the reader skips
 * as malformed (empty name), takes for a comment ('#') or splits at the
 * wrong ':' or at the line feed, so the account could never log in. */
static void test_bad_names_are_refused_and_not_written(void)
{
    static const char *const bad[] = {
        "", "#root", "#", "ro:ot", ":root", "root:", "ro\not", "ro\rot", "ro\tot",
    };
    prepare_fs_or_skip();
    struct lfs_mount *mnt = resolve_passwd_mount();
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        const int add = passwd_adduser(bad[i], "pw");
        const int set = passwd_set(bad[i], "pw");
        if (add != PASSWD_E_BAD_NAME || set != PASSWD_E_BAD_NAME) {
            uart_printf("  bad name %u: adduser %d, passwd %d, expected %d for both\n",
                        (unsigned)i, add, set, (int)PASSWD_E_BAD_NAME);
        }
        TEST_ASSERT_EQUAL_INT(PASSWD_E_BAD_NAME, add);
        TEST_ASSERT_EQUAL_INT(PASSWD_E_BAD_NAME, set);
    }
    /* Nothing was written: no user, and no file at all. */
    TEST_ASSERT_FALSE(passwd_any_users());
    int fd = littlefs_file_open(mnt, PASSWD_LFS_PATH, LFS_O_RDONLY);
    if (fd >= 0) {
        (void)littlefs_file_close(mnt, fd);
    }
    TEST_ASSERT_TRUE_MESSAGE(fd < 0, "a refused name left a passwd file");

    /* A name with '#' after its first character still works, and no bad
     * name above became a user under a shorter name. Cheap hashes: the
     * name check is what is tested, not the scrypt cost. */
#if defined(ENABLE_BOOT_TESTS)
    passwd_test_log2_n = 10;
#endif
    const int add = passwd_adduser("ro#ot", "pw-a");
    const int set = passwd_set("ro#ot", "pw-b");
    const int login = passwd_verify("ro#ot", "pw-b");
    const int hash_name = passwd_verify("#root", "pw");
    const int cut_name = passwd_verify("ro", "pw");
#if defined(ENABLE_BOOT_TESTS)
    passwd_test_log2_n = PASSWD_SCRYPT_LOG2_N;
#endif
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, set);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, login);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_NOT_FOUND, hash_name);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_NOT_FOUND, cut_name);
}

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
    RUN_TEST(test_bad_names_are_refused_and_not_written);

    return UnityEnd();
}

#else  /* !NET_SSHD */

typedef int test_passwd_placeholder_t;

#endif /* NET_SSHD */
