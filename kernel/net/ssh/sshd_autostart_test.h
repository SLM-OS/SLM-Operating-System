/*
 * sshd_autostart_test.h - Test-only hooks into sshd_autostart.c's
 *                        parser internals.
 *
 * Consumed only by kernel/tests/test_sshd_autostart.c and
 * test_sshd_hostkey_retry.c. The parsers are file-local statics; this
 * header exposes them by way of a small wrapper block at the bottom of
 * sshd_autostart.c (compiled whenever NET_SSHD is on, and linked into
 * production kernels as well: the wrappers change no state). The hooks
 * that change autostart's behaviour are test-kernel only, see below.
 *
 * Mirrors the sshd_test.h pattern from #199a.
 */

#ifndef SSHD_AUTOSTART_TEST_H
#define SSHD_AUTOSTART_TEST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct sshd_autostart_cfg_view {
    bool     enabled;
    uint16_t port;
};

/* Parse a single decimal-u16 value-terminator field. Returns 0 on
 * success and writes the value to `*out`. */
int  sshd_autostart_test_parse_decimal_u16(const char *s, uint16_t *out);

/* True iff `s` exactly equals `want` followed by a terminator
 * (NUL / CR / LF / space / tab). Rejects prefix matches. */
bool sshd_autostart_test_token_equals(const char *s, const char *want);

/* Lenient bool parser: "1", "true", "yes", "on" (each with a
 * proper terminator) are true; anything else is false. */
bool sshd_autostart_test_parse_bool(const char *s);

/* Run the full line-oriented config parser over `buf` (which the
 * function mutates in place; pass a writable copy). `cfg` is
 * initialised by the caller to the default; the parser overlays
 * any `enabled=` or `port=` directives it finds. */
void sshd_autostart_test_parse_config(struct sshd_autostart_cfg_view *cfg,
                                      char *buf, size_t len);

/* The SSH test fixture's own config file, which sshd_autostart() reads in
 * place of sshd.conf when a task of the fixture calls it (sshd_test.h): the
 * VFS path, and the same file mount-relative under /mnt/files. Only a test
 * kernel ever opens it. */
#define SSHD_CONF_TEST_PATH  "/mnt/files/etc/sshd.conf.ktest"
#define SSHD_CONF_TEST_LFS   "/etc/sshd.conf.ktest"

#if defined(ENABLE_BOOT_TESTS)
/* Autostart's start step (#1719): sshd_start(port), tried again after a
 * failed read of the stored host key, up to 3 attempts. Returns sshd_start's
 * last result (or SSHD_AUTOSTART_E_SUPERSEDED / _NET_DOWN, sshd_autostart.h)
 * and, in `attempts`, how many times sshd_start was called. */
int  sshd_autostart_test_start(uint16_t port, uint32_t *attempts);

/* Replaces the wait between two attempts (called with its length in ms), so
 * a test can count the waits and end a fault during one. NULL restores the
 * real sleep. */
void sshd_autostart_test_set_retry_sleep(void (*fn)(uint32_t ms));

/* `fn` runs at the start of every attempt, after the attempt has taken the
 * shell mutation lock and before sshd_start(). NULL clears it. */
void sshd_autostart_test_set_attempt_hook(void (*fn)(void));
#else
/* Production kernels compile the test files too, but have none of the
 * three: autostart there calls sleep_ms() directly, and nothing but
 * sshd_autostart() runs its start step. */
static inline int sshd_autostart_test_start(uint16_t port, uint32_t *attempts)
{
    (void)port;
    if (attempts != NULL) {
        *attempts = 0;
    }
    return -1;
}
static inline void sshd_autostart_test_set_retry_sleep(void (*fn)(uint32_t ms))
{
    (void)fn;
}
static inline void sshd_autostart_test_set_attempt_hook(void (*fn)(void))
{
    (void)fn;
}
#endif

#endif /* SSHD_AUTOSTART_TEST_H */
