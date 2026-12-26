/*
 * sshd_shell.c - `sshd` shell command.
 *
 * Subcommands:
 *
 *   sshd                          -> status (alias of `sshd status`)
 *   sshd status                   -> running state, port, KEX counters
 *   sshd start [port]             -> bring up the listener; default port 2222
 *   sshd stop                     -> tear down the listener + open sessions
 *   sshd fingerprint              -> SHA-256 of the host public key
 *   sshd regenerate-host-key      -> remove + recreate the host keypair
 *
 * `sshd_autostart.c` (added in #199c) wraps `sshd_start` behind a
 * config-file driven boot hook parallel to `telnetd_autostart`.
 * Until then this command is the only way to bring the daemon up.
 */

#include "sshd.h"

#include "host_key.h"
#include "net.h"
#include "rng.h"
#include "shell.h"
#include "shell_internal.h"
#include "string.h"
#include "uart.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static int parse_decimal_u16(const char *s, uint16_t *out)
{
    if (s == NULL || *s == '\0') return -1;
    uint32_t v = 0;
    while (*s != '\0') {
        if (*s < '0' || *s > '9') return -1;
        v = v * 10u + (uint32_t)(*s - '0');
        if (v > 0xFFFFu) return -1;
        s++;
    }
    *out = (uint16_t)v;
    return 0;
}

static void print_status(void)
{
    struct sshd_stats st;
    sshd_get_stats(&st);

    /* Build the whole line into one buffer then emit it with a single
     * shell_printf, to the session that ran the command (#1355: it
     * went to the UART only). One write keeps the base status and the
     * last-failure detail together. */
    char buf[192];
    int  n = uart_snprintf(buf, sizeof(buf),
                "sshd: %s port=%u accepted=%u kex_ok=%u kex_fail=%u active=%u",
                st.running ? "running" : "stopped",
                (unsigned)st.port,
                (unsigned)st.connections_accepted,
                (unsigned)st.kex_completed,
                (unsigned)st.kex_failed,
                (unsigned)st.active);
    if (st.kex_failed > 0u && n > 0 && (size_t)n < sizeof(buf)) {
        (void)uart_snprintf(buf + n, sizeof(buf) - (size_t)n,
                            " timeouts=%u last_err=%d last_cpu=%u",
                            (unsigned)st.kex_timeouts,
                            st.last_kex_err, (unsigned)st.last_kex_cpu);
    }
    shell_printf("%s\r\n", buf);
}

static int do_start(int argc, char **argv)
{
    uint16_t port = SSHD_DEFAULT_PORT;
    if (argc >= 3) {
        if (parse_decimal_u16(argv[2], &port) != 0 || port == 0) {
            shell_printf("usage: sshd start [port]\r\n");
            return -1;
        }
    }

    /* #1648: refuse before bringing the network up, as autostart does;
     * sshd_start checks again for its other callers. */
    if (!rng_require_seeded_boot("sshd start")) {
        shell_printf("sshd: refused: boot entropy is jitter-only (the [RNG] line "
                     "above names the missing seed source)\r\n");
        return SSHD_E_ENTROPY;
    }

    if (!net_is_up()) {
        int rc = net_init();
        if (rc != 0) {
            shell_printf("sshd start: net_init failed (%d)\r\n", rc);
            return rc;
        }
    }

    int rc = sshd_start(port);
    switch (rc) {
    case SSHD_OK:            shell_printf("sshd: listening on port %u\r\n", (unsigned)port); break;
    case SSHD_E_ALREADY_UP:  shell_printf("sshd: already running on a different port (sshd stop first)\r\n"); break;
    case SSHD_E_NO_HOSTKEY:  shell_printf("sshd: no host key: the stored key could not be "
                                          "read, or a new one not made (the [SSHD] line "
                                          "above says which)\r\n"); break;
    case SSHD_E_LISTEN_FAIL: shell_printf("sshd: listen on port %u failed\r\n", (unsigned)port); break;
    case SSHD_E_WOLF_INIT:   shell_printf("sshd: wolfSSH init failed\r\n"); break;
    case SSHD_E_ENTROPY:     shell_printf("sshd: refused: boot entropy is jitter-only "
                                          "(the [RNG] line above names the missing "
                                          "seed source)\r\n"); break;
    default:                 shell_printf("sshd start: rc=%d\r\n", rc); break;
    }
    return rc;
}

static int do_fingerprint(void)
{
    const uint8_t *pub = sshd_internal_public_key();
    if (!pub) {
        shell_printf("sshd: no host key loaded — run `sshd start` first\r\n");
        return -1;
    }
    char fp[HOST_KEY_FINGERPRINT_MAX];
    if (host_key_fingerprint(pub, fp, sizeof(fp)) != HOST_KEY_OK) {
        shell_printf("sshd: fingerprint computation failed\r\n");
        return -1;
    }
    shell_printf("%s\r\n", fp);
    /* #1400: on a UEFI-direct boot, say whether this key survives a
     * reboot. Nothing more is printed where the key is on /mnt/files. */
    switch (host_key_origin()) {
    case HOST_KEY_ORIGIN_BOOT_PARTITION:
        shell_printf("host key: from the boot partition (the same at every "
                     "boot)\r\n");
        break;
    case HOST_KEY_ORIGIN_THIS_BOOT:
        shell_printf("host key: made on this boot, lasts until the next "
                     "reboot (scripts/jetson-uefi-deploy.sh --ssh-state "
                     "installs a lasting one)\r\n");
        break;
    default:
        break;
    }
    return 0;
}

static int do_regenerate(void)
{
    uint8_t buf[HOST_KEY_RAW_BUF_LEN];
    int rc = host_key_regenerate(buf);
    /* Wipe the local stack copy regardless of result — secure_zero
     * defeats dead-store elimination, which would otherwise drop the
     * write since `buf` is dead after the function returns. */
    secure_zero(buf, sizeof(buf));
    if (rc != HOST_KEY_OK && rc != HOST_KEY_E_PUB_FILE) {
        shell_printf("sshd: regenerate failed (rc=%d), sshd keeps the old "
                    "host key\r\n", rc);
        return rc;
    }
    /* Tear down the cached sshd state so the next sshd start picks up
     * the new key. If the listener is currently up, stop it first. */
    sshd_stop();
    sshd_invalidate_hostkey();
    shell_printf("sshd: host key regenerated; run `sshd start` to bring "
                "the listener back up\r\n");
    if (host_key_origin() == HOST_KEY_ORIGIN_THIS_BOOT) {
        /* #1400: said at the time of the change, not only in the docs. */
        shell_printf("note: this key lasts until the next reboot. The boot "
                     "partition's host key file is not changed and is read "
                     "again at the next boot; "
                     "scripts/jetson-uefi-deploy.sh --ssh-state replaces "
                     "it\r\n");
    }
    if (rc == HOST_KEY_E_PUB_FILE) {
        shell_printf("sshd: the new key is saved, but its .pub file could not "
                    "be written\r\n");
    }
    return rc;
}

int cmd_sshd(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "status") == 0) {
        print_status();
        return 0;
    }
    if (strcmp(argv[1], "start") == 0) {
        return do_start(argc, argv);
    }
    if (strcmp(argv[1], "stop") == 0) {
        return sshd_stop();
    }
    if (strcmp(argv[1], "fingerprint") == 0) {
        return do_fingerprint();
    }
    if (strcmp(argv[1], "regenerate-host-key") == 0) {
        return do_regenerate();
    }
    shell_printf("usage: sshd [status|start [port]|stop|fingerprint|"
                "regenerate-host-key]\r\n");
    return -1;
}
