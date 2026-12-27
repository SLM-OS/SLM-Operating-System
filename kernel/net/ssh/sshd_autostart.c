/*
 * sshd_autostart.c - Boot-time entry that brings sshd up from config.
 *
 * Mirrors `kernel/src/telnetd_autostart.c`. Reads
 * `/mnt/files/etc/sshd.conf` if present (flat `key=value` lines):
 *
 *   enabled=true | false
 *   port=<decimal 0..65535>
 *
 * Falls back to the compile-time `NET_SSHD_AUTOSTART` default when
 * the file is absent. Brings lwIP up via `net_init()` if it isn't
 * already, then calls `sshd_start(port)`.
 *
 * Bootstrap safety: this function does NOT bypass any user-auth
 * gating. When #199d (#896) lands, `sshd_start` itself refuses
 * connections until the operator runs `passwd root` on the console.
 * Until then, an `enable=1` config on a fresh kernel exposes an
 * accept-anything daemon — DO NOT flip the default-on knob in
 * CMakeLists.txt until the bootstrap gate is in place.
 */

#include "sshd_autostart.h"
#include "sshd.h"

#include "net.h"
#include "rng.h"
#include "shell.h"
#include "string.h"
#include "timer.h"
#include "uart.h"
#include "vfs.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SSHD_CONF_PATH    "/mnt/files/etc/sshd.conf"
#define SSHD_CONF_MAX_SZ  256

struct sshd_autostart_cfg {
    bool     enabled;
    uint16_t port;
};

static int parse_decimal_u16(const char *s, uint16_t *out)
{
    if (!s || !*s) return -1;
    uint32_t v = 0;
    while (*s != '\0' && *s != '\n' && *s != '\r' && *s != ' ' && *s != '\t') {
        if (*s < '0' || *s > '9') return -1;
        v = v * 10u + (uint32_t)(*s - '0');
        if (v > 0xFFFFu) return -1;
        s++;
    }
    *out = (uint16_t)v;
    return 0;
}

/* True iff `s` (with optional trailing whitespace / CR) exactly equals
 * `want`. Avoids strncmp's prefix-matching trap where "1abc" would
 * compare equal to "1". */
static bool token_equals(const char *s, const char *want)
{
    size_t i = 0;
    while (want[i] != '\0') {
        if (s[i] != want[i]) return false;
        i++;
    }
    char trailing = s[i];
    return trailing == '\0' || trailing == '\r' || trailing == '\n'
           || trailing == ' ' || trailing == '\t';
}

static bool parse_bool(const char *s)
{
    if (!s) return false;
    return token_equals(s, "1")
        || token_equals(s, "true")
        || token_equals(s, "yes")
        || token_equals(s, "on");
}

static void parse_config(struct sshd_autostart_cfg *cfg, char *buf, size_t len)
{
    /* Tokenize line by line. */
    size_t i = 0;
    while (i < len) {
        char *line = buf + i;
        while (i < len && buf[i] != '\n' && buf[i] != '\0') {
            i++;
        }
        if (i < len) {
            buf[i++] = '\0';
        }

        /* Skip leading whitespace + comments. */
        while (*line == ' ' || *line == '\t') {
            line++;
        }
        if (*line == '#' || *line == '\0' || *line == '\r') continue;

        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = line;
        char *val = eq + 1;
        while (*val == ' ' || *val == '\t') {
            val++;
        }

        if (strcmp(key, "enabled") == 0) {
            cfg->enabled = parse_bool(val);
        } else if (strcmp(key, "port") == 0) {
            uint16_t p;
            if (parse_decimal_u16(val, &p) == 0 && p > 0u) cfg->port = p;
        }
    }
}

/*
 * #1719: start sshd, and try again when the stored host key could not be
 * read. One failed card read at boot, or all of the mount's file handles in
 * use at that moment, left sshd down until someone ran `sshd start` on the
 * serial console: with sshd as the remote shell that is no remote access.
 *
 * Only SSHD_E_HOSTKEY_READ is retried: the key file is there and the read
 * failed. Every other result is final on the first attempt:
 *   - a missing key is generated inside sshd_start (SSHD_OK);
 *   - a damaged key (wrong size) reads the same next time (SSHD_E_NO_HOSTKEY);
 *   - jitter-only boot entropy is refused (SSHD_E_ENTROPY, #1648): waiting
 *     adds no seed, and a retry must never turn that refusal into a start.
 * The key file is never replaced on any of these paths (#1609).
 *
 * Runs in the task that calls sshd_autostart() (the console shell task, in
 * shell_init), which may sleep. The worst case adds
 * (ATTEMPTS - 1) * WAIT_MS = 400 ms before the console prompt, and only on a
 * boot whose key read fails.
 *
 * telnetd is already listening by then, so during a wait a telnet session
 * can run `sshd start`, `sshd stop` or `sshd regenerate-host-key`. Those are
 * `mutates` commands and run under the shell mutation lock; each attempt
 * here takes the same lock, so an attempt and such a command never overlap,
 * and the lock is released before the wait, so the wait holds nobody up.
 * The other side of that: net_init() and each attempt wait for a `mutates`
 * command that a telnet session is running at that moment, however long it
 * takes, before the console prompt appears.
 *
 * What happened during a wait decides whether there is a next attempt. Each
 * later attempt first checks, under the lock:
 *   - sshd's lifecycle counter (sshd_lifecycle_generation(), which changes
 *     on every sshd_start() and sshd_stop() call). If it moved since this
 *     loop's last attempt, someone started or stopped sshd during the wait:
 *     the loop ends with SSHD_AUTOSTART_E_SUPERSEDED and calls nothing, so
 *     an `sshd stop` stays a stop and a start on another port stays on that
 *     port;
 *   - that the network is still initialised (net_is_initialized()). After a
 *     `net stop`, or a restart that failed, the loop ends with
 *     SSHD_AUTOSTART_E_NET_DOWN instead of making a listener on a stack
 *     that is down.
 * The network check runs before every attempt, the first included:
 * sshd_autostart() brings the network up under the lock, but releases it
 * before the first attempt, and a `net stop` can run in between. The
 * counter is compared from the second attempt on: a command typed before
 * autostart's first attempt has nothing of autostart's to give way to
 * (sshd already listening is reported by sshd_start() itself).
 * This covers callers that take the shell mutation lock. net_init() called
 * from a non-admin Lua binding or from the iperf3d autostart does not take
 * it (#1893).
 */
#define SSHD_AUTOSTART_HOSTKEY_ATTEMPTS  3u
#define SSHD_AUTOSTART_HOSTKEY_WAIT_MS   200u

#if defined(ENABLE_BOOT_TESTS)
/* Test kernels only: a test replaces the wait and watches each attempt.
 * A production image calls sleep_ms() directly and has neither pointer. */
static void (*g_retry_sleep)(uint32_t ms) = sleep_ms;
static void (*g_attempt_hook)(void);
#define retry_sleep(ms)  g_retry_sleep(ms)

#include "sshd_autostart_test.h"
#include "sshd_test.h"

/* A task of the SSH test fixture (sshd_test.h) reads the fixture's own
 * config file and never opens sshd.conf. */
static const char *conf_path(void)
{
    return sshd_test_fixture_task() ? SSHD_CONF_TEST_PATH : SSHD_CONF_PATH;
}
#else
#define retry_sleep(ms)  sleep_ms(ms)
#define conf_path()      SSHD_CONF_PATH
#endif

static int start_with_hostkey_retry(uint16_t port, uint32_t *attempts_out)
{
    int rc = SSHD_E_HOSTKEY_READ;
    uint32_t attempts = 0;
    uint32_t gen = 0;           /* sshd's lifecycle counter after our attempt */
    while (attempts < SSHD_AUTOSTART_HOSTKEY_ATTEMPTS) {
        const bool locked = shell_mutation_lock();
        /* What happened since the lock was last held here (see the comment
         * above). */
        int gave_way = 0;
        if (attempts > 0u && sshd_lifecycle_generation() != gen) {
            gave_way = SSHD_AUTOSTART_E_SUPERSEDED;
        } else if (!net_is_initialized()) {
            gave_way = SSHD_AUTOSTART_E_NET_DOWN;
        }
        if (gave_way != 0) {
            shell_mutation_unlock(locked);
            rc = gave_way;
            break;
        }
#if defined(ENABLE_BOOT_TESTS)
        if (g_attempt_hook != NULL) {
            g_attempt_hook();
        }
#endif
        rc = sshd_start(port);
        gen = sshd_lifecycle_generation();
        shell_mutation_unlock(locked);      /* never held across the wait */
        attempts++;
        if (rc != SSHD_E_HOSTKEY_READ) {
            break;
        }
        if (attempts < SSHD_AUTOSTART_HOSTKEY_ATTEMPTS) {
            uart_printf("[SSHD] autostart: host key read failed (attempt %u of "
                        "%u); trying again in %u ms\r\n", (unsigned)attempts,
                        (unsigned)SSHD_AUTOSTART_HOSTKEY_ATTEMPTS,
                        (unsigned)SSHD_AUTOSTART_HOSTKEY_WAIT_MS);
            retry_sleep(SSHD_AUTOSTART_HOSTKEY_WAIT_MS);
        }
    }
    if (attempts_out != NULL) {
        *attempts_out = attempts;
    }
    return rc;
}

void sshd_autostart(void)
{
    struct sshd_autostart_cfg cfg;
    cfg.enabled = false;
    cfg.port    = SSHD_DEFAULT_PORT;

#if defined(NET_SSHD_AUTOSTART) && NET_SSHD_AUTOSTART
    /* Compile-time opt-in. The config file (if present) can still
     * flip it back off. */
    cfg.enabled = true;
#endif

    char buf[SSHD_CONF_MAX_SZ];
    int n = vfs_read_path(conf_path(), buf, sizeof(buf) - 1u, 0);
    if (n > 0) {
        buf[n] = '\0';
        parse_config(&cfg, buf, (size_t)n + 1u);
    }

    if (!cfg.enabled) {
        /* Silent no-op — the default. */
        return;
    }

    /* #1648: a jitter-only boot gets no sshd. Checked before net_init so
     * a refused autostart brings nothing up; sshd_start checks again for
     * every other caller. */
    if (!rng_require_seeded_boot("sshd autostart")) {
        uart_printf("[SSHD] autostart: not started (jitter-only boot "
                    "entropy)\r\n");
        return;
    }

    /* Bring lwIP up if it isn't already (same pattern as telnetd). Under
     * the shell mutation lock, as each start attempt below: net_init()
     * restarts the listeners a `net down` stopped, sshd among them. */
    const bool locked = shell_mutation_lock();
    const int net_rc = net_is_up() ? 0 : net_init();
    shell_mutation_unlock(locked);
    if (net_rc != 0) {
        uart_printf("[SSHD] autostart: net_init failed — skipping\r\n");
        return;
    }

    uint32_t attempts = 0;
    int rc = start_with_hostkey_retry(cfg.port, &attempts);
    if (rc == SSHD_OK) {
        if (attempts > 1u) {
            uart_printf("[SSHD] autostart: host key read on attempt %u\r\n",
                        (unsigned)attempts);
        }
        uart_printf("[SSHD] autostart: listening on port %u\r\n",
                    (unsigned)cfg.port);
#if defined(NET_SSHD_DEMO_ALLOW_ALL) && NET_SSHD_DEMO_ALLOW_ALL
        /* Loud on every boot — the auth gate is the #199c demo stub
         * that accepts every user/password. #199d (#896) replaces
         * this with a real scrypt-against-/etc/passwd check; until
         * then this banner makes the exposure unmissable in the log. */
        uart_printf("[SSHD] WARNING: user-auth is allow-all "
                    "(#199c demo stub) — do not enable on a "
                    "production network until #199d lands\r\n");
#endif
    } else if (rc == SSHD_E_HOSTKEY_READ) {
        uart_printf("[SSHD] autostart: not started: the host key could not be "
                    "read in %u attempts (%d); the key file is unchanged, "
                    "`sshd start` on the console tries again\r\n",
                    (unsigned)attempts, rc);
    } else if (rc == SSHD_AUTOSTART_E_SUPERSEDED) {
        uart_printf("[SSHD] autostart: gave way after %u attempt(s): sshd was "
                    "started or stopped while autostart waited to read the "
                    "host key again; that command's result stands\r\n",
                    (unsigned)attempts);
    } else if (rc == SSHD_AUTOSTART_E_NET_DOWN) {
        uart_printf("[SSHD] autostart: not started: the network went down "
                    "while autostart waited to read the host key again "
                    "(%u attempt(s)); `sshd start` on the console tries "
                    "again\r\n", (unsigned)attempts);
    } else {
        uart_printf("[SSHD] autostart: sshd_start failed (%d)\r\n", rc);
    }
}

/* ---------------------------------------------------------------- */
/* Test hooks                                                        */
/* ---------------------------------------------------------------- */
/*
 * Declared in `sshd_autostart_test.h` and consumed only by the tests
 * (`test_sshd_autostart.c`, `test_sshd_hostkey_retry.c`). As sshd_test.h:
 * thin pass-through wrappers around the file-local parsers so the
 * unit tests can exercise them in isolation. The four parse wrappers are
 * linked into production kernels too (the test files that call them are,
 * and nothing strips them, #1777); they change no state. Everything that
 * starts sshd or changes what autostart does exists in test kernels only:
 * sshd_autostart_test_start() (it runs the start step, so it can bring a
 * listener up), the retry wait and the attempt hook.
 */

#include "sshd_autostart_test.h"

int sshd_autostart_test_parse_decimal_u16(const char *s, uint16_t *out)
{
    return parse_decimal_u16(s, out);
}

bool sshd_autostart_test_token_equals(const char *s, const char *want)
{
    return token_equals(s, want);
}

bool sshd_autostart_test_parse_bool(const char *s)
{
    return parse_bool(s);
}

#if defined(ENABLE_BOOT_TESTS)
int sshd_autostart_test_start(uint16_t port, uint32_t *attempts)
{
    return start_with_hostkey_retry(port, attempts);
}

void sshd_autostart_test_set_retry_sleep(void (*fn)(uint32_t ms))
{
    g_retry_sleep = (fn != NULL) ? fn : sleep_ms;
}

void sshd_autostart_test_set_attempt_hook(void (*fn)(void))
{
    g_attempt_hook = fn;
}
#endif

/* Drift detector: if `struct sshd_autostart_cfg` ever grows (or
 * `struct sshd_autostart_cfg_view` falls behind), this assertion
 * fires at build time. The test wrapper field-copies between the
 * two structs explicitly, and a silently-extended private struct
 * would mean new parser functionality couldn't be exercised
 * through this hook until the view + wrapper are synced. */
_Static_assert(sizeof(struct sshd_autostart_cfg)
               == sizeof(struct sshd_autostart_cfg_view),
               "sshd_autostart_cfg / sshd_autostart_cfg_view drifted — "
               "update the view struct + the wrapper field-copy below");

void sshd_autostart_test_parse_config(struct sshd_autostart_cfg_view *cfg,
                                      char *buf, size_t len)
{
    /* The test-side struct mirrors the file-local layout exactly;
     * the explicit copy keeps the public ABI insulated from any
     * future field additions on the private side. */
    struct sshd_autostart_cfg internal = { .enabled = cfg->enabled,
                                            .port    = cfg->port };
    parse_config(&internal, buf, len);
    cfg->enabled = internal.enabled;
    cfg->port    = internal.port;
}
