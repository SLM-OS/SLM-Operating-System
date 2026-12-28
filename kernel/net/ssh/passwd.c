/*
 * passwd.c - User database + scrypt password verification.
 *
 * Backed by /mnt/files/etc/passwd. PHC-style line format:
 *
 *   username:$scrypt$N=N,r=R,p=P$<salt-b64-no-padding>$<hash-b64-no-padding>:uid:home
 *
 * Fields after the hash (uid, home) are reserved for #199e or later
 * usage — currently parsed but not enforced (SLM-OS has no
 * permission model).
 *
 * scrypt cost: N=2^PASSWD_SCRYPT_LOG2_N (32 MB), r=8, p=1. Single
 * derivation per auth attempt takes ~100 ms on Pi 5 (acceptable for
 * SSH-handshake frequency, prohibitive for offline guessing).
 *
 * Concurrency: readers (passwd_verify, passwd_any_users) take no lock:
 * a change replaces the file with one rename, so a reader sees the old
 * file or the new one. Changes (adduser / passwd / deluser) run one at
 * a time under g_passwd_lock, in a kill-deferred section.
 *
 * Read errors (#1609): only a missing file means no users. A file that
 * cannot be read, or is larger than the read buffer, is never rewritten.
 */

#include "passwd.h"

#include "boot_ssh.h"
#include "kill_defer.h"
#include "littlefs_slm.h"
#include "pi_mutex.h"
#include "rng.h"
#include "spinlock.h"
#include "string.h"
#include "uart.h"
#include "vfs.h"
#include "wipe_witness.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <wolfssl/wolfcrypt/pwdbased.h>

/* ---------------------------------------------------------------- */
/* On-disk layout                                                    */
/* ---------------------------------------------------------------- */

#define PASSWD_PATH_PREFIX     "/mnt/files"
#define PASSWD_LFS             "/etc/passwd"
#define PASSWD_TMP_LFS         "/etc/passwd.tmp"

#define MAX_PASSWD_USERS       8u
#define MAX_LINE_LEN           (PASSWD_MAX_USERNAME_LEN + 256u)

/* Buffer the entire file in a single read — keeps the parser simple
 * and lets passwd_set rewrite atomically via .tmp + rename. */
#define PASSWD_FILE_MAX_BYTES  (MAX_PASSWD_USERS * MAX_LINE_LEN)

#if defined(ENABLE_BOOT_TESTS)
void (*passwd_test_tmp_open_hook)(void);
int passwd_test_log2_n = PASSWD_SCRYPT_LOG2_N;
#define NEW_HASH_LOG2_N  passwd_test_log2_n
#else
#define NEW_HASH_LOG2_N  PASSWD_SCRYPT_LOG2_N
#endif

/* ---------------------------------------------------------------- */
/* Base64 (no padding) helpers — reused from host_key.c semantics    */
/* ---------------------------------------------------------------- */

static const char k_b64[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static size_t b64_encode(const uint8_t *in, size_t len, char *out, size_t cap)
{
    size_t oi = 0;
    size_t i  = 0;
    while (i + 3u <= len) {
        if (oi + 4u > cap) return 0;
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8)
                     | (uint32_t)in[i + 2];
        out[oi++] = k_b64[(v >> 18) & 0x3Fu];
        out[oi++] = k_b64[(v >> 12) & 0x3Fu];
        out[oi++] = k_b64[(v >> 6)  & 0x3Fu];
        out[oi++] = k_b64[v & 0x3Fu];
        i += 3u;
    }
    size_t tail = len - i;
    if (tail == 1u) {
        if (oi + 2u > cap) return 0;
        uint32_t v = (uint32_t)in[i] << 16;
        out[oi++] = k_b64[(v >> 18) & 0x3Fu];
        out[oi++] = k_b64[(v >> 12) & 0x3Fu];
    } else if (tail == 2u) {
        if (oi + 3u > cap) return 0;
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8);
        out[oi++] = k_b64[(v >> 18) & 0x3Fu];
        out[oi++] = k_b64[(v >> 12) & 0x3Fu];
        out[oi++] = k_b64[(v >> 6)  & 0x3Fu];
    }
    return oi;
}

static int b64_value(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static size_t b64_decode(const char *in, size_t len, uint8_t *out, size_t cap)
{
    size_t oi = 0;
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < len; i++) {
        int v = b64_value(in[i]);
        if (v < 0) return 0;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (oi >= cap) return 0;
            out[oi++] = (uint8_t)((acc >> bits) & 0xFFu);
        }
    }
    return oi;
}

/* ---------------------------------------------------------------- */
/* VFS helpers                                                       */
/* ---------------------------------------------------------------- */

static struct lfs_mount *resolve_mount(void)
{
    const char *subpath = NULL;
    return (struct lfs_mount *)vfs_get_mount_ctx(PASSWD_PATH_PREFIX, &subpath);
}

/*
 * One read-modify-write at a time. Two at once (two shells) shared
 * /etc/passwd.tmp and each built its file from the list before the other's
 * change; the first failed with PASSWD_E_IO, and one of the two changes
 * could only be lost (test_passwd_two_changes_at_once). The boot-partition
 * store below also takes it, for its one-time load.
 */
static pi_mutex_t g_passwd_lock = PI_MUTEX_INIT;

/* One line of the file, parsed (parse_line / format_line below). */
struct passwd_entry {
    char     username[PASSWD_MAX_USERNAME_LEN + 1u];
    uint8_t  salt[PASSWD_SALT_LEN];
    uint8_t  hash[PASSWD_HASH_LEN];
    int      log2_n;
    int      r;
    int      p;
};

static int parse_line(char *line, struct passwd_entry *out, bool one_spelling);

/*
 * The user-name grammar of a user file (review round 2, C6), in bytes:
 *
 *   1 to PASSWD_MAX_USERNAME_LEN (32) bytes; no ':' (it ends the name);
 *   no byte below 0x20 and no 0x7F (control characters); the first byte
 *   is not '#' (the line would be a comment).
 *
 * Bytes 0x80 to 0xFF are allowed and not interpreted: the file has no
 * character encoding, a name is compared byte for byte, and its length
 * is counted in bytes. scripts/slmos-ssh-state.py (name_ok) applies the
 * same rule to the same bytes, so a file the host tool passes is one
 * the boot-partition check takes and the reverse. passwd_adduser() and
 * passwd_set() apply it to a name typed at the shell on every platform
 * (so it is defined outside the boot-partition block below), and the
 * store never writes a line it cannot read back. (The
 * console-only-users change, PR #1886, brings its own name check and
 * error code; the two are folded into one when the second of the two
 * PRs merges.) For a line of a file, parse_line() has already checked
 * the length, ':' cannot be in the name it cut, and a line that starts
 * with '#' never reaches it; they are tested again here so the rule
 * reads whole in one place.
 */
static bool boot_pw_name_ok(const char *name)
{
    size_t n = strlen(name);
    if (n == 0u || n > PASSWD_MAX_USERNAME_LEN || name[0] == '#') {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        const unsigned char c = (unsigned char)name[i];
        if (c == ':' || c < 0x20u || c == 0x7Fu) {
            return false;
        }
    }
    return true;
}

/* ---------------------------------------------------------------- */
/* Boot-partition store (#1400)                                      */
/* ---------------------------------------------------------------- */

/*
 * On a UEFI-direct boot (Jetson) /mnt/files is a RAM disk, so the user
 * file is not kept there. The EFI stub read \slmos\ssh\passwd from the
 * boot partition (boot_ssh.h); its text lives in g_boot_pw, in kernel
 * memory only, and nothing of it enters the VFS. adduser, passwd and
 * deluser change that copy, so their effect lasts until the next reboot
 * (SLM-OS cannot write the boot partition: no block driver, ADR 0002);
 * passwd_shell.c says so after each change.
 *
 * A file that is there and fails a check (read error, size, envelope,
 * checksum, or any line that is not a usable entry) is refused as a
 * whole: no user from it can log in, and changes are refused too
 * (PASSWD_E_REFUSED), so that a damaged file is never quietly replaced
 * by a list holding only the user just added.
 */
#if !defined(PLATFORM_RASPI5) && !defined(PLATFORM_X86_64)
_Static_assert(BOOT_SSH_PASSWD_PAYLOAD_MAX == PASSWD_FILE_MAX_BYTES - 1u,
               "the stub's bound for the user file is what one read holds");

enum boot_pw_state {
    BOOT_PW_UNREAD = 0,     /* the record has not been taken yet */
    BOOT_PW_READY,          /* buf holds the list (possibly empty) */
    BOOT_PW_REFUSED,        /* the file is there and was refused */
};

/* Most entries a refusable file is checked for duplicates against: more
 * do not fit BOOT_SSH_PASSWD_PAYLOAD_MAX bytes (an entry is over 80). */
#define BOOT_PW_CHECK_USERS  32u

static struct {
    int    state;           /* enum boot_pw_state; __atomic */
    size_t len;
    char   buf[PASSWD_FILE_MAX_BYTES];
} g_boot_pw;

/* Guards len and buf: readers run on session tasks while a change runs
 * on a shell task. Held for one copy of at most 2.3 KB. */
static DEFINE_SPINLOCK(g_boot_pw_lock);

/*
 * Is every line of the payload a usable entry? Blank lines and '#'
 * comments are allowed. On failure *bad_line is the 1-based line. Stricter
 * than for_each_entry(), which skips what it cannot parse: here a line
 * that would be skipped means the file is not the one that was written.
 */
/*
 * What the check below works in: every name seen, a copy of the line
 * being parsed and its parsed entry (salt and hash). Static, not on the
 * stack, so that one secure_zero() in boot_pw_content_ok() clears all of
 * it on every way out; a stack frame would leave the last parsed hash
 * behind for whatever task uses that stack next. Guarded by
 * g_passwd_lock (the only caller, boot_pw_read_once(), holds it).
 */
static struct boot_pw_scratch {
    char names[BOOT_PW_CHECK_USERS][PASSWD_MAX_USERNAME_LEN + 1u];
    char line[MAX_LINE_LEN + 1u];
    struct passwd_entry e;
} g_boot_pw_scratch;

static bool boot_pw_content_check(struct boot_pw_scratch *w,
                                  const char *text, size_t len,
                                  unsigned *users, unsigned *bad_line)
{
    char (*names)[PASSWD_MAX_USERNAME_LEN + 1u] = w->names;
    char *line = w->line;
    unsigned n = 0;
    unsigned lineno = 0;
    size_t i = 0;

    *users = 0;
    *bad_line = 0;
    while (i < len) {
        size_t start = i;
        while (i < len && text[i] != '\n') {
            if (text[i] == '\0') { *bad_line = lineno + 1u; return false; }
            i++;
        }
        size_t linelen = i - start;
        if (i < len) i++;                   /* the newline */
        lineno++;
        if (linelen == 0u || text[start] == '#') continue;
        if (linelen > MAX_LINE_LEN) { *bad_line = lineno; return false; }
        memcpy(line, text + start, linelen);
        line[linelen] = '\0';

        struct passwd_entry *e = &w->e;
        if (parse_line(line, e, true) != PASSWD_OK ||
            !boot_pw_name_ok(e->username) ||
            e->log2_n <= 0 || e->log2_n > PASSWD_SCRYPT_LOG2_N ||
            e->r != PASSWD_SCRYPT_R || e->p != PASSWD_SCRYPT_P ||
            n >= BOOT_PW_CHECK_USERS) {
            *bad_line = lineno;
            return false;
        }
        for (unsigned k = 0; k < n; k++) {
            if (strcmp(names[k], e->username) == 0) {
                *bad_line = lineno;         /* the same name twice */
                return false;
            }
        }
        memcpy(names[n], e->username, sizeof(names[n]));
        n++;
    }
    *users = n;
    return true;
}

static bool boot_pw_content_ok(const char *text, size_t len,
                               unsigned *users, unsigned *bad_line)
{
    bool ok = boot_pw_content_check(&g_boot_pw_scratch, text, len,
                                    users, bad_line);
    secure_zero(&g_boot_pw_scratch, sizeof(g_boot_pw_scratch));
    return ok;
}

/* Take the stub's record once and say what it held. */
static void boot_pw_read_once(void)
{
    if (__atomic_load_n(&g_boot_pw.state, __ATOMIC_ACQUIRE) != BOOT_PW_UNREAD) {
        return;
    }
    pi_mutex_lock(&g_passwd_lock);
    if (__atomic_load_n(&g_boot_pw.state, __ATOMIC_ACQUIRE) != BOOT_PW_UNREAD) {
        pi_mutex_unlock(&g_passwd_lock);
        return;
    }

    char text[PASSWD_FILE_MAX_BYTES];
    size_t len = 0;
    uint32_t verdict = BOOT_SSH_V_OK;
    uint64_t efi_status = 0;
    unsigned users = 0;
    unsigned bad_line = 0;
    enum boot_ssh_take t = boot_ssh_take(&slmos_boot_ssh, BOOT_SSH_KIND_PASSWD,
                                         (uint8_t *)text, sizeof(text) - 1u,
                                         &len, &verdict, &efi_status);
    if (t == BOOT_SSH_TAKE_OK &&
        !boot_pw_content_ok(text, len, &users, &bad_line)) {
        boot_ssh_mark_content_refused(&slmos_boot_ssh, BOOT_SSH_KIND_PASSWD);
        t = BOOT_SSH_TAKE_REFUSED;
        verdict = BOOT_SSH_V_CONTENT;
    }

    int state = BOOT_PW_READY;
    irq_flags_t flags = spin_lock_irqsave(&g_boot_pw_lock);
    g_boot_pw.len = 0;
    if (t == BOOT_SSH_TAKE_OK) {
        memcpy(g_boot_pw.buf, text, len);
        g_boot_pw.len = len;
    } else if (t == BOOT_SSH_TAKE_REFUSED) {
        state = BOOT_PW_REFUSED;
    }
    spin_unlock_irqrestore(&g_boot_pw_lock, flags);
    secure_zero(text, sizeof(text));
    __atomic_store_n(&g_boot_pw.state, state, __ATOMIC_RELEASE);
    pi_mutex_unlock(&g_passwd_lock);

    if (t == BOOT_SSH_TAKE_OK) {
        uart_printf("[SSHD] users: %u from the boot partition (%s). adduser, "
                    "passwd and deluser change them until the next reboot "
                    "only\r\n", users, BOOT_SSH_PASSWD_ESP_PATH);
    } else if (t == BOOT_SSH_TAKE_REFUSED) {
        uart_printf("[SSHD] users: %s on the boot partition REFUSED: ",
                    BOOT_SSH_PASSWD_ESP_PATH);
        if (verdict == BOOT_SSH_V_CONTENT) {
            uart_printf("line %u is not a usable entry", bad_line);
        } else {
            uart_printf("%s", boot_ssh_verdict_str(verdict));
        }
        if (verdict == BOOT_SSH_V_READ_ERROR ||
            verdict == BOOT_SSH_V_UNDETERMINED) {
            uart_printf(" (EFI status 0x%llx)", (unsigned long long)efi_status);
        }
        uart_printf(". Not replaced and not used: no user can log in, and "
                    "adduser, passwd and deluser are refused, until the file "
                    "is repaired or removed "
                    "(scripts/jetson-uefi-deploy.sh --ssh-state)\r\n");
    } else {
        uart_printf("[SSHD] users: none on the boot partition (%s): every SSH "
                    "login is refused until `adduser` on the console (lasts "
                    "until the next reboot) or "
                    "scripts/jetson-uefi-deploy.sh --ssh-state\r\n",
                    BOOT_SSH_PASSWD_ESP_PATH);
    }
}

/* read_file_all() for the boot-partition store. store_open() has taken
 * the record already (not here: a change calls this under g_passwd_lock). */
static int boot_pw_read(char *buf, size_t cap)
{
    if (__atomic_load_n(&g_boot_pw.state, __ATOMIC_ACQUIRE) == BOOT_PW_UNREAD) {
        return PASSWD_E_IO;
    }
    if (__atomic_load_n(&g_boot_pw.state, __ATOMIC_ACQUIRE) == BOOT_PW_REFUSED) {
        return PASSWD_E_REFUSED;
    }
    irq_flags_t flags = spin_lock_irqsave(&g_boot_pw_lock);
    size_t n = g_boot_pw.len;
    if (n > cap - 1u) {
        n = 0;      /* cannot happen: len <= PASSWD_FILE_MAX_BYTES - 1 */
    }
    memcpy(buf, g_boot_pw.buf, n);
    spin_unlock_irqrestore(&g_boot_pw_lock, flags);
    buf[n] = '\0';
    return (int)n;
}

/* write_file_atomic() for the boot-partition store: one copy under the
 * lock, so a reader sees the old list or the new one. */
static int boot_pw_write(const char *buf, size_t len)
{
    if (len > sizeof(g_boot_pw.buf) - 1u) {
        return -1;
    }
    irq_flags_t flags = spin_lock_irqsave(&g_boot_pw_lock);
    size_t old = g_boot_pw.len;
    memcpy(g_boot_pw.buf, buf, len);
    if (old > len) {
        /* A shorter list (deluser): the removed entry's salt and hash
         * must not stay behind the new end. */
        secure_zero(g_boot_pw.buf + len, old - len);
    }
    g_boot_pw.len = len;
    spin_unlock_irqrestore(&g_boot_pw_lock, flags);
    return 0;
}

void passwd_boot_report(void)
{
    if (boot_ssh_active()) {
        boot_pw_read_once();
    }
}

#if defined(ENABLE_BOOT_TESTS)
void passwd_test_boot_store_reset(void)
{
    irq_flags_t flags = spin_lock_irqsave(&g_boot_pw_lock);
    secure_zero(g_boot_pw.buf, sizeof(g_boot_pw.buf));
    g_boot_pw.len = 0;
    spin_unlock_irqrestore(&g_boot_pw_lock, flags);
    __atomic_store_n(&g_boot_pw.state, BOOT_PW_UNREAD, __ATOMIC_RELEASE);
}

static bool bytes_all_zero(const void *p, size_t n)
{
    const uint8_t *b = p;
    uint8_t acc = 0;
    for (size_t i = 0; i < n; i++) {
        acc |= b[i];
    }
    return acc == 0;
}

bool passwd_test_boot_store_tail_is_zero(void)
{
    irq_flags_t flags = spin_lock_irqsave(&g_boot_pw_lock);
    bool z = bytes_all_zero(g_boot_pw.buf + g_boot_pw.len,
                            sizeof(g_boot_pw.buf) - g_boot_pw.len);
    spin_unlock_irqrestore(&g_boot_pw_lock, flags);
    return z;
}

bool passwd_test_boot_scratch_is_zero(void)
{
    pi_mutex_lock(&g_passwd_lock);
    bool z = bytes_all_zero(&g_boot_pw_scratch, sizeof(g_boot_pw_scratch));
    pi_mutex_unlock(&g_passwd_lock);
    return z;
}
#endif
#else
static int boot_pw_read(char *buf, size_t cap) { (void)buf; (void)cap; return PASSWD_E_IO; }
static int boot_pw_write(const char *buf, size_t len) { (void)buf; (void)len; return -1; }
void passwd_boot_report(void) { }
#endif

bool passwd_changes_last_until_reboot(void)
{
    return boot_ssh_active();
}

/* The store a call works on: the boot-partition copy (no mount needed),
 * or /mnt/files. False: there is none. */
static bool store_open(struct lfs_mount **mnt)
{
    *mnt = NULL;
    if (boot_ssh_active()) {
        passwd_boot_report();       /* takes the stub's record, once */
        return true;
    }
    *mnt = resolve_mount();
    return *mnt != NULL;
}

/*
 * Read the file into buf, NUL-terminated. Returns its length; 0 when there is
 * no file (LFS_ERR_NOENT: the only error that means "no users yet");
 * PASSWD_E_IO when it is there but could not be read. A file longer than
 * cap - 1 bytes gives its first cap - 1 bytes and *cut_short (#1609: a change
 * made from those would drop every user after them).
 */
static int read_file_all(struct lfs_mount *mnt, char *buf, size_t cap,
                         bool *cut_short)
{
    *cut_short = false;
    buf[0] = '\0';
    if (boot_ssh_active()) {
        return boot_pw_read(buf, cap);      /* #1400: not on /mnt/files */
    }
    int fd = littlefs_file_open(mnt, PASSWD_LFS, LFS_O_RDONLY);
    if (fd == LFS_ERR_NOENT) return 0;
    if (fd < 0) return PASSWD_E_IO;
    int size = littlefs_file_size(mnt, fd);
    int n = (size < 0) ? size : littlefs_file_read(mnt, fd, buf, cap - 1u);
    (void)littlefs_file_close(mnt, fd);     /* read only: nothing to write */
    if (n < 0) return PASSWD_E_IO;
    /* lfs_file_read stops only at the end of the file or the buffer. */
    if (n < size && (size_t)n < cap - 1u) return PASSWD_E_IO;
    buf[n] = '\0';
    *cut_short = size > n;
    return n;
}

static int write_file_atomic(struct lfs_mount *mnt, const char *buf, size_t len)
{
    if (boot_ssh_active()) {
        return boot_pw_write(buf, len);     /* #1400: until the next reboot */
    }
    (void)littlefs_mkdir(mnt, "/etc");
    int fd = littlefs_file_open(mnt, PASSWD_TMP_LFS,
                                LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
    if (fd < 0) return -1;
#if defined(ENABLE_BOOT_TESTS)
    if (passwd_test_tmp_open_hook) {
        passwd_test_tmp_open_hook();
    }
#endif
    int n = littlefs_file_write(mnt, fd, buf, len);
    int synced = littlefs_file_sync(mnt, fd);
    int closed = littlefs_file_close(mnt, fd);
    /* The rename must not happen after a failed sync or close: the .tmp file
     * is empty then, and it would replace every user (#1579). A close after a
     * failed sync returns 0, so both count. */
    if (n != (int)len || synced < 0 || closed < 0) {
        (void)littlefs_remove(mnt, PASSWD_TMP_LFS);
        return -1;
    }
    /* No remove before the rename: lfs_rename replaces an existing
     * destination atomically, and removing first left a power-loss
     * window with no /etc/passwd at all, after which the bootstrap
     * gate rejects every SSH login until users are re-added on the
     * console (#1067). */
    if (littlefs_rename(mnt, PASSWD_TMP_LFS, PASSWD_LFS) != 0) {
        (void)littlefs_remove(mnt, PASSWD_TMP_LFS);
        return -1;
    }
    return 0;
}

/* ---------------------------------------------------------------- */
/* Line parser / formatter                                           */
/* ---------------------------------------------------------------- */

/* struct passwd_entry is defined above, before the boot-partition store. */

/* Most digits of one cost value. Three keep the accumulation below 1000,
 * far from an int overflow (#1400 review C5: "N=4294967311" wrapped to 15). */
#define PASSWD_COST_DIGITS_MAX  3

/*
 * One cost field, "<key>=<number><term>": 1 to 3 digits. Advances *pp
 * past the terminator. Nothing else is accepted: no sign, no space, no
 * missing separator.
 *
 * `one_spelling` also refuses a leading zero ("0" itself is spelled so,
 * and the range check refuses it), so that a value has one text form.
 * The boot partition's file is checked that way (#1400 review round 3,
 * C6: "N=015" and "r=008" were taken there), as the host tool that writes
 * it does. The LittleFS store is not: it took "N=015" before #1400, and a
 * line it stops reading is a user who can no longer log in (review round
 * 4, C7). format_line() writes the one spelling in both stores.
 */
static bool parse_cost_field(char **pp, char key, char term, int *out,
                             bool one_spelling)
{
    char *p = *pp;
    int v = 0;
    int digits = 0;

    if (p[0] != key || p[1] != '=') return false;
    p += 2;
    while (*p >= '0' && *p <= '9') {
        if (++digits > PASSWD_COST_DIGITS_MAX) return false;
        v = v * 10 + (*p - '0');
        p++;
    }
    if (digits == 0 || *p != term) return false;
    if (one_spelling && digits > 1 && (*pp)[2] == '0') {
        return false;                                   /* leading zero */
    }
    *pp = p + 1;
    *out = v;
    return true;
}

/*
 * Parse one PHC-style password line in place. The line buffer is
 * mutated (NULs inserted). Returns 0 on success.
 *
 * The cost part is exactly "N=<n>,r=<n>,p=<n>$", as format_line() writes
 * it: each field once, in that order, separated by one comma, nothing
 * else. With `one_spelling` (the boot partition's file) the grammar is
 * the one scripts/slmos-ssh-state.py holds (COST_RE), so a file the host
 * tool passes is one this parser takes and the reverse; without it (the
 * LittleFS store) a leading zero in a cost number is taken as well.
 */
static int parse_line(char *line, struct passwd_entry *out, bool one_spelling)
{
    char *p1 = strchr(line, ':');
    if (!p1) return PASSWD_E_FORMAT;
    *p1++ = '\0';

    size_t un_len = strlen(line);
    if (un_len == 0u || un_len > PASSWD_MAX_USERNAME_LEN) return PASSWD_E_FORMAT;
    memcpy(out->username, line, un_len + 1u);

    /* p1 now points at "$scrypt$N=N,r=R,p=P$<salt>$<hash>". */
    if (strncmp(p1, "$scrypt$", 8) != 0) return PASSWD_E_FORMAT;
    p1 += 8;

    /* Parse "N=<num>,r=<num>,p=<num>$". */
    int log2_n = 0, r = 0, pp = 0;
    if (!parse_cost_field(&p1, 'N', ',', &log2_n, one_spelling) ||
        !parse_cost_field(&p1, 'r', ',', &r, one_spelling) ||
        !parse_cost_field(&p1, 'p', '$', &pp, one_spelling)) {
        return PASSWD_E_FORMAT;
    }

    out->log2_n = log2_n;
    out->r      = r;
    out->p      = pp;

    /* Salt — base64-decode up to the next '$'. */
    char *salt_end = strchr(p1, '$');
    if (!salt_end) return PASSWD_E_FORMAT;
    size_t slen = b64_decode(p1, (size_t)(salt_end - p1),
                             out->salt, PASSWD_SALT_LEN);
    if (slen != PASSWD_SALT_LEN) return PASSWD_E_FORMAT;

    /* Hash — base64-decode up to the next ':' or '\0'. */
    p1 = salt_end + 1;
    char *hash_end = p1;
    while (*hash_end && *hash_end != ':' && *hash_end != '\n') {
        hash_end++;
    }
    size_t hlen = b64_decode(p1, (size_t)(hash_end - p1),
                             out->hash, PASSWD_HASH_LEN);
    if (hlen != PASSWD_HASH_LEN) return PASSWD_E_FORMAT;

    return PASSWD_OK;
}

/* format_line()'s text forms of one entry's salt and hash. */
struct line_b64 {
    char salt[32];
    char hash[48];
};

static size_t format_line_from(const struct passwd_entry *e,
                               const struct line_b64 *b64,
                               char *out, size_t cap)
{
    /* "username:$scrypt$N=N,r=R,p=P$<salt>$<hash>:0:/\n"
     * The 0 and / placeholders are uid and home; we don't use them. */
    const char *salt_b64 = b64->salt;
    const char *hash_b64 = b64->hash;
    size_t sl = strlen(salt_b64);
    size_t hl = strlen(hash_b64);

    /* Manual format — uart_snprintf would work but the field set is
     * fixed and small. */
    size_t pos = 0;
    for (size_t i = 0; e->username[i] != '\0'; i++) {
        if (pos >= cap) return 0;
        out[pos++] = e->username[i];
    }
    static const char k_pfx[] = ":$scrypt$N=";
    for (size_t i = 0; i < sizeof(k_pfx) - 1u; i++) {
        if (pos >= cap) return 0;
        out[pos++] = k_pfx[i];
    }
    /* log2_n as decimal */
    char num[8];
    int  ni = 0;
    int  n  = e->log2_n;
    if (n == 0) num[ni++] = '0';
    while (n > 0 && ni < 8) { num[ni++] = '0' + (n % 10); n /= 10; }
    while (ni > 0) { if (pos >= cap) return 0; out[pos++] = num[--ni]; }

    static const char k_r[] = ",r=";
    for (size_t i = 0; i < sizeof(k_r) - 1u; i++) {
        if (pos >= cap) return 0;
        out[pos++] = k_r[i];
    }
    n = e->r; ni = 0;
    if (n == 0) num[ni++] = '0';
    while (n > 0 && ni < 8) { num[ni++] = '0' + (n % 10); n /= 10; }
    while (ni > 0) { if (pos >= cap) return 0; out[pos++] = num[--ni]; }

    static const char k_p[] = ",p=";
    for (size_t i = 0; i < sizeof(k_p) - 1u; i++) {
        if (pos >= cap) return 0;
        out[pos++] = k_p[i];
    }
    n = e->p; ni = 0;
    if (n == 0) num[ni++] = '0';
    while (n > 0 && ni < 8) { num[ni++] = '0' + (n % 10); n /= 10; }
    while (ni > 0) { if (pos >= cap) return 0; out[pos++] = num[--ni]; }

    if (pos >= cap) return 0;
    out[pos++] = '$';
    for (size_t i = 0; i < sl; i++) {
        if (pos >= cap) return 0;
        out[pos++] = salt_b64[i];
    }
    if (pos >= cap) return 0;
    out[pos++] = '$';
    for (size_t i = 0; i < hl; i++) {
        if (pos >= cap) return 0;
        out[pos++] = hash_b64[i];
    }

    static const char k_suffix[] = ":0:/\n";
    for (size_t i = 0; i < sizeof(k_suffix) - 1u; i++) {
        if (pos >= cap) return 0;
        out[pos++] = k_suffix[i];
    }
    return pos;
}

/* One entry as a line of the file. Returns its length, 0 when it does
 * not fit. The base64 text of the salt and the hash is wiped from this
 * frame on every way out (review round 2, C4). */
static size_t format_line(const struct passwd_entry *e, char *out, size_t cap)
{
    struct line_b64 b64;
    size_t sl = b64_encode(e->salt, PASSWD_SALT_LEN, b64.salt, sizeof(b64.salt) - 1u);
    size_t hl = b64_encode(e->hash, PASSWD_HASH_LEN, b64.hash, sizeof(b64.hash) - 1u);
    b64.salt[sl] = '\0';
    b64.hash[hl] = '\0';
    size_t w = format_line_from(e, &b64, out, cap);
    wipe_scratch(&b64, sizeof(b64));
    return w;
}

/* ---------------------------------------------------------------- */
/* scrypt wrapper                                                    */
/* ---------------------------------------------------------------- */

static int derive_hash(const char *password,
                       const uint8_t salt[PASSWD_SALT_LEN],
                       int log2_n, int r, int p,
                       uint8_t out[PASSWD_HASH_LEN])
{
    /* Cap at our configured floor — a stored entry that claims a
     * higher log2_n than we ever produce is either corruption or an
     * import from foreign tooling we don't support. wc_scrypt would
     * fail allocation long before log2_n > 20 (~1 GB) on any SLM-OS
     * platform anyway. Distinct return code so the operator can tell
     * a corrupt-cost-field passwd entry apart from a runtime scrypt
     * failure (heap exhaustion etc.). */
    if (log2_n <= 0 || log2_n > PASSWD_SCRYPT_LOG2_N) return PASSWD_E_COST;
    int rc = wc_scrypt(out,
                       (const uint8_t *)password,
                       (int)strlen(password),
                       salt, (int)PASSWD_SALT_LEN,
                       log2_n, r, p,
                       (int)PASSWD_HASH_LEN);
    if (rc != 0) {
        /* Log the wolfcrypt error code (e.g. -125 MEMORY_E, -173
         * BAD_FUNC_ARG) so operators can tell scrypt-failed-due-to-
         * heap-exhaustion apart from scrypt-failed-due-to-bad-args
         * without rebuilding. */
        uart_printf("[PASSWD] wc_scrypt failed: rc=%d (log2_n=%d r=%d p=%d)\r\n",
                    rc, log2_n, r, p);
        return PASSWD_E_KDF;
    }
    return PASSWD_OK;
}

static int constant_time_compare(const uint8_t *a, const uint8_t *b, size_t n)
{
    uint8_t diff = 0;
    for (size_t i = 0; i < n; i++) {
        diff |= (a[i] ^ b[i]);
    }
    return (diff == 0) ? 0 : 1;
}

/* ---------------------------------------------------------------- */
/* File-level operations                                             */
/* ---------------------------------------------------------------- */

/*
 * Walk every line in the file buffer. For each line invokes `cb`
 * which may return non-zero to stop iteration. Returns the number
 * of entries successfully parsed. A line that does not parse is skipped
 * and counted in *unreadable (when given): a reader goes on without it,
 * a rewrite must not (rebuild_in()).
 */
static int for_each_entry(char *buf, size_t len,
                          int (*cb)(const struct passwd_entry *e,
                                    char *raw_line, void *ctx),
                          void *ctx, unsigned *unreadable)
{
    size_t i = 0;
    int    count = 0;
    if (unreadable) *unreadable = 0;
    /* One parsed entry (salt and hash) for the whole walk, wiped at the
     * single way out below: a frame left as it was keeps the last user's
     * hash for whatever this task calls next (review round 2, C4). */
    struct passwd_entry e;
    while (i < len) {
        size_t start = i;
        while (i < len && buf[i] != '\n' && buf[i] != '\0') {
            i++;
        }
        size_t end = i;
        if (i < len) {
            buf[i++] = '\0';
        }
        char *line = buf + start;
        if (end == start) continue;   /* empty line */
        if (line[0] == '#') continue; /* comment */

        if (parse_line(line, &e, false) != PASSWD_OK) {
            /* Surface corruption (truncated write, manual edit gone
             * wrong) so the operator sees the cause instead of just
             * a generic "user not found" downstream. */
            uart_printf("[passwd] WARN: skipping malformed line: %s\r\n",
                        line);
            if (unreadable) (*unreadable)++;
            continue;
        }
        count++;
        if (cb && cb(&e, line, ctx) != 0) break;    /* the callback stopped it */
    }
    wipe_scratch(&e, sizeof(e));
    return count;
}

struct find_ctx { const char *username; struct passwd_entry *out; int found; };

static int find_cb(const struct passwd_entry *e, char *raw_line, void *ctx)
{
    struct find_ctx *fc = (struct find_ctx *)ctx;
    (void)raw_line;
    if (strcmp(e->username, fc->username) == 0) {
        *fc->out = *e;
        fc->found = 1;
        return 1;   /* stop */
    }
    return 0;
}

/* ---------------------------------------------------------------- */
/* Public API                                                        */
/* ---------------------------------------------------------------- */

bool passwd_any_users(void)
{
    struct lfs_mount *mnt;
    if (!store_open(&mnt)) return false;

    /* Stack-local: the buffer is 2.3 KB on a 256 KB task stack. Was
     * `static` — that raced under concurrent SSH auth attempts since
     * passwd_verify ran on per-connection session tasks and shared
     * the same buffer with this function. */
    char buf[PASSWD_FILE_MAX_BYTES];
    bool cut_short;     /* the users that fit count */
    int n = read_file_all(mnt, buf, sizeof(buf), &cut_short);
    /* Any non-comment, non-blank line counts. */
    int users = (n > 0) ? for_each_entry(buf, (size_t)n, NULL, NULL, NULL) : 0;
    /* The copy of the file (every user's salt and hash) does not stay in
     * this frame, whatever the read gave (review round 2, C4). */
    wipe_scratch(buf, sizeof(buf));
    return users > 0;
}

/*
 * What one passwd_verify() works in: the copy of the file, the entry
 * found and the hash derived from the password offered. One struct in
 * the caller's frame, so one wipe_scratch() there clears all of it on
 * every way out of verify_in() (review round 2, C4). The canonical copy
 * of the file stays where it is: g_boot_pw on a UEFI-direct boot,
 * /mnt/files otherwise.
 */
struct verify_scratch {
    char buf[PASSWD_FILE_MAX_BYTES];
    struct passwd_entry entry;
    uint8_t derived[PASSWD_HASH_LEN];
};

static int verify_in(struct verify_scratch *w, struct lfs_mount *mnt,
                     const char *username, const char *password)
{
    bool cut_short;     /* the users that fit can log in */
    int n = read_file_all(mnt, w->buf, sizeof(w->buf), &cut_short);
    if (n < 0) return n;
    if (n == 0) return PASSWD_E_NOT_FOUND;

    struct find_ctx fc = { .username = username, .out = &w->entry, .found = 0 };
    for_each_entry(w->buf, (size_t)n, find_cb, &fc, NULL);
    if (!fc.found) return PASSWD_E_NOT_FOUND;

    int rc = derive_hash(password, w->entry.salt, w->entry.log2_n,
                         w->entry.r, w->entry.p, w->derived);
    if (rc != PASSWD_OK) return rc;
    int match = constant_time_compare(w->derived, w->entry.hash,
                                      PASSWD_HASH_LEN);
    return (match == 0) ? PASSWD_OK : PASSWD_E_WRONG;
}

int passwd_verify(const char *username, const char *password)
{
    if (!username || !password) return PASSWD_E_BAD_ARG;

    struct lfs_mount *mnt;
    if (!store_open(&mnt)) return PASSWD_E_IO;

    /* Stack-local — was `static` and raced across session tasks. */
    struct verify_scratch w;
    int rc = verify_in(&w, mnt, username, password);
    wipe_scratch(&w, sizeof(w));
    return rc;
}

/* Rebuild the file with one entry replaced / added / removed. The
 * `mode` controls semantics:
 *   MODE_SET: replace if username present, else append.
 *   MODE_ADD: refuse if username present, else append.
 *   MODE_DEL: remove if present; refuse if it's the last user.
 */
enum modify_mode { MODE_SET, MODE_ADD, MODE_DEL };

struct rebuild_ctx {
    const char *target;
    const struct passwd_entry *new_entry;
    enum modify_mode mode;
    char  *out_buf;
    size_t out_cap;
    size_t out_pos;
    int    replaced;
    int    kept;
    int    skipped;
    int    full;     /* out_buf ran out: the lines after are missing */
};

static int rebuild_cb(const struct passwd_entry *e, char *raw_line, void *ctx)
{
    (void)raw_line;
    struct rebuild_ctx *rc = (struct rebuild_ctx *)ctx;

    if (strcmp(e->username, rc->target) == 0) {
        rc->skipped++;
        if (rc->mode == MODE_DEL) {
            return 0;   /* drop this line */
        }
        /* SET or ADD: replace with new_entry. */
        if (rc->mode == MODE_ADD) {
            /* Caller should have detected the collision before
             * reaching here; treat as no-op (preserve existing). */
            size_t w = format_line(e, rc->out_buf + rc->out_pos,
                                   rc->out_cap - rc->out_pos);
            if (w == 0u) { rc->full = 1; return 1; }
            rc->out_pos += w;
            rc->kept++;
        } else {
            size_t w = format_line(rc->new_entry, rc->out_buf + rc->out_pos,
                                   rc->out_cap - rc->out_pos);
            if (w == 0u) { rc->full = 1; return 1; }
            rc->out_pos += w;
            rc->replaced = 1;
        }
        return 0;
    }

    size_t w = format_line(e, rc->out_buf + rc->out_pos,
                           rc->out_cap - rc->out_pos);
    if (w == 0u) { rc->full = 1; return 1; }
    rc->out_pos += w;
    rc->kept++;
    return 0;
}

/* The old file and the new one, for one change. One struct in
 * rebuild_locked()'s frame, wiped there on every way out of rebuild_in()
 * (review round 2, C4). */
struct rebuild_scratch {
    char in_buf[PASSWD_FILE_MAX_BYTES];
    char out_buf[PASSWD_FILE_MAX_BYTES];
};

static int rebuild_in(struct rebuild_scratch *scr, struct lfs_mount *mnt,
                      const char *target,
                      const struct passwd_entry *new_entry,
                      enum modify_mode mode)
{
    char *in_buf = scr->in_buf;
    char *out_buf = scr->out_buf;
    bool cut_short;
    int n = read_file_all(mnt, in_buf, sizeof(scr->in_buf), &cut_short);
    /* Only a missing file is an empty list. Anything else that went wrong
     * with the read must not become a file that holds only `target`: every
     * other user would lose their login (#1609). */
    if (n == PASSWD_E_REFUSED) {
        uart_printf("[passwd] the boot partition's %s was refused at boot: "
                    "nothing changed\r\n", BOOT_SSH_PASSWD_ESP_PATH);
        return n;
    }
    if (n < 0) {
        uart_printf("[passwd] cannot read %s%s: nothing changed\r\n",
                    PASSWD_PATH_PREFIX, PASSWD_LFS);
        return n;
    }
    if (cut_short) {
        uart_printf("[passwd] %s%s is larger than %u bytes: nothing changed\r\n",
                    PASSWD_PATH_PREFIX, PASSWD_LFS,
                    (unsigned)(sizeof(scr->in_buf) - 1u));
        return PASSWD_E_TOO_BIG;
    }

    struct rebuild_ctx rc = {
        .target    = target,
        .new_entry = new_entry,
        .mode      = mode,
        .out_buf   = out_buf,
        /* One byte short of the buffer: what is written here must fit in
         * read_file_all's cap - 1 when it is read back. */
        .out_cap   = sizeof(scr->out_buf) - 1u,
        .out_pos   = 0,
        .replaced  = 0,
        .kept      = 0,
        .skipped   = 0,
    };
    unsigned unreadable;
    for_each_entry(in_buf, (size_t)n, rebuild_cb, &rc, &unreadable);
    /* A file cut off there would drop the users after the cut. */
    if (rc.full) return PASSWD_E_FULL;
    /* The new file is made of the lines that parsed. With one that did
     * not, writing it would drop that line for good: perhaps a user whose
     * line a newer or older build reads, or one a hand edit damaged and
     * can repair (#1400 review round 4, C7). Nothing is written. */
    if (unreadable != 0u) {
        uart_printf("[passwd] %s%s has %u line(s) that cannot be read (the "
                    "WARN line(s) above): nothing changed. Repair or remove "
                    "them in the file first\r\n",
                    PASSWD_PATH_PREFIX, PASSWD_LFS, unreadable);
        return PASSWD_E_FORMAT;
    }

    /* Append for ADD/SET when the target wasn't present. */
    if ((mode == MODE_ADD || mode == MODE_SET) && !rc.replaced && rc.skipped == 0) {
        size_t w = format_line(new_entry, out_buf + rc.out_pos,
                               rc.out_cap - rc.out_pos);
        if (w == 0u) return PASSWD_E_FULL;
        rc.out_pos += w;
    }

    if (mode == MODE_DEL) {
        if (rc.skipped == 0)   return PASSWD_E_NOT_FOUND;
        if (rc.kept    == 0)   return PASSWD_E_LAST_USER;
    }
    if (mode == MODE_ADD && rc.replaced == 0 && rc.skipped > 0) {
        return PASSWD_E_EXISTS;
    }

    if (write_file_atomic(mnt, out_buf, rc.out_pos) != 0) return PASSWD_E_IO;
    return PASSWD_OK;
}

static int rebuild_locked(struct lfs_mount *mnt, const char *target,
                          const struct passwd_entry *new_entry,
                          enum modify_mode mode)
{
    /* Stack-local — see passwd_verify comment for the rationale. The
     * 4.6 KB combined budget (two PASSWD_FILE_MAX_BYTES buffers) is
     * comfortable on a 256 KB task stack. */
    struct rebuild_scratch w;
    int rc = rebuild_in(&w, mnt, target, new_entry, mode);
    wipe_scratch(&w, sizeof(w));
    return rc;
}

/* g_passwd_lock (defined above): one read-modify-write at a time. */
/*
 * *new_entry (the new salt and hash, in the caller's frame; NULL for a
 * removal) is wiped here on every way out, before kill_defer_exit(): with
 * a kill pending that call ends the task instead of returning, and a wipe
 * the caller does afterwards never runs (#1400 review round 4, C8).
 */
static int rebuild_and_persist(const char *target,
                               struct passwd_entry *new_entry,
                               enum modify_mode mode)
{
    struct lfs_mount *mnt;
    if (!store_open(&mnt)) {
        if (new_entry) wipe_scratch(new_entry, sizeof(*new_entry));
        return PASSWD_E_IO;
    }

    /* A kill-deferred section (kill_defer.h): a `kill` of this task between
     * two file operations left /etc/passwd.tmp open, one of the mount's four
     * file handles gone until a reboot. A kill now waits for the change to
     * end. Inside one operation the mount's pi_mutex already made task_kill()
     * refuse. A kill that is pending already: take nothing. */
    if (!kill_defer_enter()) {
        if (new_entry) wipe_scratch(new_entry, sizeof(*new_entry));
        return PASSWD_E_IO;
    }
    pi_mutex_lock(&g_passwd_lock);
    int rc = rebuild_locked(mnt, target, new_entry, mode);
    pi_mutex_unlock(&g_passwd_lock);
    if (new_entry) wipe_scratch(new_entry, sizeof(*new_entry));
    kill_defer_exit();
    return rc;
}

int passwd_adduser(const char *username, const char *password)
{
    if (!username || !password) return PASSWD_E_BAD_ARG;
    size_t un_len = strlen(username);
    if (un_len > PASSWD_MAX_USERNAME_LEN) return PASSWD_E_BAD_ARG;
    if (strlen(password) > PASSWD_MAX_PASSWORD_LEN) return PASSWD_E_BAD_ARG;
    /* A name whose line the store could not read back ("a:b", "#x", a
     * control byte): written, it would be an unreadable line, and since
     * #1400 round 5 (C7) one such line stops every later change. */
    if (!boot_pw_name_ok(username)) return PASSWD_E_BAD_ARG;

    struct passwd_entry e;
    memcpy(e.username, username, un_len + 1u);
    if (rng_get_bytes(e.salt, PASSWD_SALT_LEN) != 0) return PASSWD_E_KDF;
    e.log2_n = NEW_HASH_LOG2_N;
    e.r      = PASSWD_SCRYPT_R;
    e.p      = PASSWD_SCRYPT_P;
    int rc = derive_hash(password, e.salt, e.log2_n, e.r, e.p, e.hash);
    if (rc == PASSWD_OK) {
        rc = rebuild_and_persist(username, &e, MODE_ADD);   /* wipes e */
    } else {
        wipe_scratch(&e, sizeof(e));    /* the new salt and hash (C4) */
    }
    return rc;
}

int passwd_set(const char *username, const char *new_password)
{
    if (!username || !new_password) return PASSWD_E_BAD_ARG;
    /* Same bounds as passwd_adduser — without these `cmd_passwd` would
     * let a long argv overflow `e.username[33]` and corrupt kernel
     * stack. Reachable from any authenticated shell user (SSH /
     * console / telnet). */
    size_t un_len = strlen(username);
    if (un_len > PASSWD_MAX_USERNAME_LEN) return PASSWD_E_BAD_ARG;
    if (strlen(new_password) > PASSWD_MAX_PASSWORD_LEN) return PASSWD_E_BAD_ARG;
    /* As in passwd_adduser: no line the store cannot read back. */
    if (!boot_pw_name_ok(username)) return PASSWD_E_BAD_ARG;

    struct passwd_entry e;
    memcpy(e.username, username, un_len + 1u);
    if (rng_get_bytes(e.salt, PASSWD_SALT_LEN) != 0) return PASSWD_E_KDF;
    e.log2_n = NEW_HASH_LOG2_N;
    e.r      = PASSWD_SCRYPT_R;
    e.p      = PASSWD_SCRYPT_P;
    int rc = derive_hash(new_password, e.salt, e.log2_n, e.r, e.p, e.hash);
    if (rc == PASSWD_OK) {
        rc = rebuild_and_persist(username, &e, MODE_SET);   /* wipes e */
    } else {
        wipe_scratch(&e, sizeof(e));    /* the new salt and hash (C4) */
    }
    return rc;
}

int passwd_deluser(const char *username)
{
    if (!username) return PASSWD_E_BAD_ARG;
    return rebuild_and_persist(username, NULL, MODE_DEL);
}
