/*
 * test_shell_session.c - Unit tests for shell_session + shell_io + per-task lookup
 *
 * Covers:
 *   - Console session singleton (always reachable, sensible defaults)
 *   - TCP pool alloc / free / exhaustion
 *   - Per-task binding and shell_session_current() resolution
 *   - Fallback to console when no binding exists
 *   - Idempotence of free (including safe no-op on the console)
 *   - shell_io helpers (shell_io_puts, shell_io_printf, shell_io_vprintf)
 *     via a capturing mock backend
 *   - shell_puts / shell_printf routing through the bound session
 */

#include "unity.h"
#include "test_harness.h"
#include "test_filter.h"
#include "../include/shell.h"
#include "../include/shell_session.h"
#include "../include/shell_io.h"
#include "../include/task.h"
#include "../include/sched.h"
#include "../include/timer.h"
#include "../include/spinlock.h"
#include "../include/string.h"
#include "../include/vfs.h"
#include "../include/littlefs_slm.h"
#include "../include/telnet.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

/* Provided by lua_stubs.c (kernel does not pull libc string.h, but
 * strstr is exported for Lua and other in-kernel substring users).
 * Declared extern here to keep the test self-contained — same pattern
 * as test_shell.c. */
extern char *strstr(const char *haystack, const char *needle);

static void write_lfs_file(const char *path, const char *contents)
{
    const char *subpath = NULL;
    struct lfs_mount *mnt = (struct lfs_mount *)vfs_get_mount_ctx(path, &subpath);
    TEST_ASSERT_NOT_NULL(mnt);

    int fd = littlefs_file_open(mnt, subpath, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
    TEST_ASSERT_TRUE(fd >= 0);
    TEST_ASSERT_TRUE(littlefs_file_write(mnt, fd, contents, (int)strlen(contents)) >= 0);
    TEST_ASSERT_EQUAL_INT(0, littlefs_file_close(mnt, fd));
}

/* ============================================================================
 * Capturing shell_io mock — records everything written so helpers can be
 * asserted byte-for-byte.
 * ============================================================================ */

#define CAPTURE_BUF_SIZE 512

struct capture_ctx {
    char     buf[CAPTURE_BUF_SIZE];
    size_t   len;
    uint32_t flush_count;
    uint32_t close_count;
    bool     open;
    int      next_rx;           /* single-char queue; -1 = empty */
};

static int capture_read_char(struct shell_io *io)
{
    struct capture_ctx *c = (struct capture_ctx *)io->ctx;
    int v = c->next_rx;
    c->next_rx = -1;
    return v;
}

static int capture_try_read_char(struct shell_io *io)
{
    return capture_read_char(io);
}

static void capture_write(struct shell_io *io, const char *buf, size_t len)
{
    struct capture_ctx *c = (struct capture_ctx *)io->ctx;
    for (size_t i = 0; i < len && c->len + 1 < CAPTURE_BUF_SIZE; i++) {
        c->buf[c->len++] = buf[i];
    }
    c->buf[c->len] = '\0';
}

static void capture_flush(struct shell_io *io)
{
    struct capture_ctx *c = (struct capture_ctx *)io->ctx;
    c->flush_count++;
}

static void capture_close(struct shell_io *io)
{
    struct capture_ctx *c = (struct capture_ctx *)io->ctx;
    c->close_count++;
    c->open = false;
}

static bool capture_is_open(struct shell_io *io)
{
    struct capture_ctx *c = (struct capture_ctx *)io->ctx;
    return c->open;
}

static void capture_init(struct shell_io *io, struct capture_ctx *c)
{
    c->len         = 0;
    c->buf[0]      = '\0';
    c->flush_count = 0;
    c->close_count = 0;
    c->open        = true;
    c->next_rx     = -1;

    /* Optional hooks (echo_enabled, read_buf, ...) must be NULL, not
     * stack garbage (#237). */
    memset(io, 0, sizeof(*io));
    io->read_char     = capture_read_char;
    io->try_read_char = capture_try_read_char;
    io->write         = capture_write;
    io->flush         = capture_flush;
    io->close         = capture_close;
    io->is_open       = capture_is_open;
    io->ctx           = c;
}

/* ============================================================================
 * Console session
 * ============================================================================ */

static void test_console_session_is_singleton(void)
{
    struct shell_session *a = shell_session_console();
    struct shell_session *b = shell_session_console();
    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_EQUAL_PTR(a, b);
}

static void test_console_session_has_defaults(void)
{
    struct shell_session *c = shell_session_console();
    TEST_ASSERT_EQUAL_UINT32(0, c->id);          /* reserved console id */
    TEST_ASSERT_NOT_NULL(c->io);                  /* UART backend wired */
    TEST_ASSERT_TRUE(c->in_use);                  /* always "in use" */
    TEST_ASSERT_NOT_NULL(c->cwd);
    TEST_ASSERT_NOT_EQUAL('\0', c->cwd[0]);       /* non-empty cwd */
}

/* ============================================================================
 * Pool alloc / free
 * ============================================================================ */

static void test_alloc_returns_fresh_session(void)
{
    struct shell_session *s = shell_session_alloc();
    TEST_ASSERT_NOT_NULL(s);
    TEST_ASSERT_TRUE(s->in_use);
    TEST_ASSERT_NOT_EQUAL(0, s->id);              /* id > 0 distinguishes from console */
    TEST_ASSERT_NULL(s->io);                      /* caller wires io */
    TEST_ASSERT_NULL(s->owner_task);
    TEST_ASSERT_EQUAL_STRING("/", s->cwd);        /* reset to root */
    shell_session_free(s);
}

static void test_alloc_returns_distinct_slots(void)
{
    struct shell_session *a = shell_session_alloc();
    struct shell_session *b = shell_session_alloc();
    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_NOT_NULL(b);
    TEST_ASSERT_NOT_EQUAL(a, b);
    TEST_ASSERT_NOT_EQUAL(a->id, b->id);
    shell_session_free(a);
    shell_session_free(b);
}

static void test_pool_exhaustion_returns_null(void)
{
    struct shell_session *slots[MAX_TCP_SHELL_SESSIONS];
    for (uint32_t i = 0; i < MAX_TCP_SHELL_SESSIONS; i++) {
        slots[i] = shell_session_alloc();
        TEST_ASSERT_NOT_NULL(slots[i]);
    }
    /* One past capacity must fail. */
    TEST_ASSERT_NULL(shell_session_alloc());
    /* Free and retry — slot should be available again. */
    shell_session_free(slots[0]);
    struct shell_session *s = shell_session_alloc();
    TEST_ASSERT_NOT_NULL(s);
    shell_session_free(s);
    for (uint32_t i = 1; i < MAX_TCP_SHELL_SESSIONS; i++) {
        shell_session_free(slots[i]);
    }
}

static void test_free_console_is_noop(void)
{
    struct shell_session *c = shell_session_console();
    bool was_in_use = c->in_use;
    shell_session_free(c);
    /* Free of the console singleton must not mark it released. */
    TEST_ASSERT_EQUAL(was_in_use, c->in_use);
    TEST_ASSERT_NOT_NULL(c->io);
}

static void test_free_null_is_noop(void)
{
    /* Must not crash. */
    shell_session_free(NULL);
}

/* ============================================================================
 * Per-task binding
 * ============================================================================ */

static void test_current_falls_back_to_console(void)
{
    /* No explicit bind — shell_session_current must resolve to the
     * console session for the (unbound) test task. */
    struct shell_session *cur = shell_session_current();
    TEST_ASSERT_EQUAL_PTR(shell_session_console(), cur);
}

static void test_bind_unbind_round_trip(void)
{
    struct task *t = task_current();
    struct shell_session *s = shell_session_alloc();
    TEST_ASSERT_NOT_NULL(s);

    shell_session_bind(t, s);
    TEST_ASSERT_EQUAL_PTR(s, shell_session_current());
    TEST_ASSERT_EQUAL_PTR(t, s->owner_task);

    shell_session_unbind(t);
    TEST_ASSERT_EQUAL_PTR(shell_session_console(), shell_session_current());

    shell_session_free(s);
}

static void test_bind_overrides_prior_binding(void)
{
    struct task *t = task_current();
    struct shell_session *first  = shell_session_alloc();
    struct shell_session *second = shell_session_alloc();
    TEST_ASSERT_NOT_NULL(first);
    TEST_ASSERT_NOT_NULL(second);

    shell_session_bind(t, first);
    TEST_ASSERT_EQUAL_PTR(first, shell_session_current());

    shell_session_bind(t, second);
    TEST_ASSERT_EQUAL_PTR(second, shell_session_current());

    shell_session_unbind(t);
    shell_session_free(first);
    shell_session_free(second);
}

/* #1392: task ids are monotonic and pass MAX_TASKS once a few dozen tasks
 * have come and gone (each network session is one). The map used to be
 * indexed by id and dropped such a bind, so the session task fell back to
 * the console: its banner went to the UART and it never freed its slot. */
static void test_bind_works_for_task_id_past_max_tasks(void)
{
    struct task *t = task_current();
    struct shell_session *s = shell_session_alloc();
    TEST_ASSERT_NOT_NULL(s);
    uint32_t saved_id = t->id;
    uint32_t refused_before = shell_session_bind_refused();

    /* IRQs masked while the running task carries a fake id, so no tick
     * can preempt it and requeue it in that state. */
    irq_flags_t flags = irq_save();
    t->id = MAX_TASKS + 37;
    shell_session_bind(t, s);
    struct shell_session *seen = shell_session_current();
    shell_session_unbind(t);
    struct shell_session *after = shell_session_current();
    t->id = saved_id;
    irq_restore(flags);

    shell_session_free(s);
    TEST_ASSERT_EQUAL_PTR(s, seen);
    TEST_ASSERT_EQUAL_PTR(shell_session_console(), after);
    TEST_ASSERT_EQUAL_UINT32(refused_before, shell_session_bind_refused());
}

/* A task-table slot is reused by later tasks: a binding left by the slot's
 * previous task (generation differs) must not be inherited. */
static void test_binding_not_inherited_by_recycled_slot(void)
{
    struct task *t = task_current();
    struct shell_session *s = shell_session_alloc();
    TEST_ASSERT_NOT_NULL(s);
    uint32_t saved_gen = t->generation;

    shell_session_bind(t, s);
    /* IRQs masked while the running task carries a fake generation: the
     * steal deque and the zombie reaper compare it, so no tick may preempt
     * and requeue the task in that state. */
    irq_flags_t flags = irq_save();
    t->generation = saved_gen + 1;  /* as task_destroy + task_create would */
    struct shell_session *seen = shell_session_current();
    /* owner_task still names the slot, but not this task: it must not read
     * input left in the previous task's prefetch (#1872). */
    const bool recycled_is_mine = shell_session_is_mine(s);
    t->generation = saved_gen;
    irq_restore(flags);
    struct shell_session *own = shell_session_current();
    const bool own_is_mine = shell_session_is_mine(s);
    shell_session_unbind(t);
    const bool unbound_is_mine = shell_session_is_mine(s);

    shell_session_free(s);
    TEST_ASSERT_EQUAL_PTR(shell_session_console(), seen);
    TEST_ASSERT_EQUAL_PTR(s, own);
    TEST_ASSERT_FALSE(recycled_is_mine);
    TEST_ASSERT_TRUE(own_is_mine);
    TEST_ASSERT_FALSE(unbound_is_mine);
}

static void test_session_task_slot_inverts_task_slot(void)
{
    for (uint32_t i = 0; i < MAX_TASKS; i++) {
        TEST_ASSERT_EQUAL_UINT32(i, shell_session_task_slot(task_slot(i)));
    }
    TEST_ASSERT_EQUAL_UINT32(MAX_TASKS, shell_session_task_slot(NULL));
    struct task outside;
    TEST_ASSERT_EQUAL_UINT32(MAX_TASKS, shell_session_task_slot(&outside));
    const struct task *mid =
        (const struct task *)((const char *)task_slot(1) + 8);
    TEST_ASSERT_EQUAL_UINT32(MAX_TASKS, shell_session_task_slot(mid));
}

static void test_unbind_null_task_is_noop(void)
{
    /* Must not crash. */
    shell_session_unbind(NULL);
}

/* ============================================================================
 * cwd isolation between sessions (regression for §1.2 migration)
 * ============================================================================ */

static void test_cwd_isolated_per_session(void)
{
    struct shell_session *a = shell_session_alloc();
    struct shell_session *b = shell_session_alloc();
    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_NOT_NULL(b);

    strcpy(a->cwd, "/alpha");
    strcpy(b->cwd, "/beta");

    TEST_ASSERT_EQUAL_STRING("/alpha", a->cwd);
    TEST_ASSERT_EQUAL_STRING("/beta",  b->cwd);

    /* Console unchanged by the above. */
    struct shell_session *c = shell_session_console();
    TEST_ASSERT_NOT_EQUAL(0, c->cwd[0]);   /* still non-empty */

    shell_session_free(a);
    shell_session_free(b);
}

/* ============================================================================
 * shell_io helpers (shell_io_puts / shell_io_printf / shell_io_vprintf)
 * ============================================================================ */

static void test_io_puts_writes_string(void)
{
    struct shell_io io;
    struct capture_ctx cap;
    capture_init(&io, &cap);

    shell_io_puts(&io, "hello");
    TEST_ASSERT_EQUAL_STRING("hello", cap.buf);
    TEST_ASSERT_EQUAL_UINT32(5, cap.len);
}

static void test_io_puts_null_string_is_noop(void)
{
    struct shell_io io;
    struct capture_ctx cap;
    capture_init(&io, &cap);

    shell_io_puts(&io, NULL);
    TEST_ASSERT_EQUAL_UINT32(0, cap.len);
}

static void test_io_puts_null_io_is_noop(void)
{
    /* Must not crash. */
    shell_io_puts(NULL, "ignored");
}

static void test_io_printf_formats_correctly(void)
{
    struct shell_io io;
    struct capture_ctx cap;
    capture_init(&io, &cap);

    int n = shell_io_printf(&io, "val=%d hex=0x%X s=%s", 42, 0xCAFE, "abc");
    TEST_ASSERT_EQUAL_STRING("val=42 hex=0xCAFE s=abc", cap.buf);
    TEST_ASSERT_EQUAL_INT((int)cap.len, n);
}

/* Thin trampoline for exercising shell_io_vprintf directly. */
static int wrapped_vprintf(struct shell_io *io, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    int n = shell_io_vprintf(io, fmt, args);
    va_end(args);
    return n;
}

static void test_io_vprintf_formats_correctly(void)
{
    struct shell_io io;
    struct capture_ctx cap;
    capture_init(&io, &cap);

    int n = wrapped_vprintf(&io, "%s:%u", "port", 2323u);
    TEST_ASSERT_EQUAL_STRING("port:2323", cap.buf);
    TEST_ASSERT_EQUAL_INT((int)cap.len, n);
}

static void test_io_printf_null_inputs_are_noop(void)
{
    struct capture_ctx cap = { 0 };
    cap.open = true;

    /* NULL io must not crash and must report zero. */
    TEST_ASSERT_EQUAL_INT(0, shell_io_printf(NULL, "%d", 1));

    struct shell_io io;
    capture_init(&io, &cap);
    TEST_ASSERT_EQUAL_INT(0, shell_io_printf(&io, NULL));
    TEST_ASSERT_EQUAL_UINT32(0, cap.len);
}

static void test_io_printf_truncates_long_output_gracefully(void)
{
    /* shell_io_printf has an internal SHELL_IO_PRINTF_BUF-sized buffer
     * (~1 KB). A format that expands to > that size must not corrupt
     * memory — the helper is documented to clamp. We assert only that
     * *something* made it through and nothing crashed. */
    struct shell_io io;
    struct capture_ctx cap;
    capture_init(&io, &cap);

    /* %s with a 2048-char input blows past the 1024-byte buffer. */
    static char big[2048];
    for (size_t i = 0; i < sizeof(big) - 1; i++) big[i] = 'x';
    big[sizeof(big) - 1] = '\0';

    shell_io_printf(&io, "%s", big);
    TEST_ASSERT_TRUE(cap.len > 0);
    TEST_ASSERT_TRUE(cap.len < CAPTURE_BUF_SIZE);
}

/* ============================================================================
 * Session routing — shell_puts / shell_printf go through the bound session
 * ============================================================================ */

static void test_shell_puts_routes_to_bound_session(void)
{
    struct task *t = task_current();
    struct shell_session *s = shell_session_alloc();
    TEST_ASSERT_NOT_NULL(s);

    struct shell_io io;
    struct capture_ctx cap;
    capture_init(&io, &cap);
    s->io = &io;

    shell_session_bind(t, s);
    shell_puts("routed\r\n");
    shell_printf("n=%d\n", 7);
    TEST_ASSERT_EQUAL_STRING("routed\r\nn=7\n", cap.buf);

    shell_session_unbind(t);
    s->io = NULL;
    shell_session_free(s);
}

static void test_shell_putc_routes_to_bound_session(void)
{
    struct task *t = task_current();
    struct shell_session *s = shell_session_alloc();
    TEST_ASSERT_NOT_NULL(s);

    struct shell_io io;
    struct capture_ctx cap;
    capture_init(&io, &cap);
    s->io = &io;

    shell_session_bind(t, s);
    shell_putc('X');
    shell_putc('Y');
    TEST_ASSERT_EQUAL_STRING("XY", cap.buf);

    shell_session_unbind(t);
    s->io = NULL;
    shell_session_free(s);
}

static void test_shell_getc_reads_from_bound_session(void)
{
    struct task *t = task_current();
    struct shell_session *s = shell_session_alloc();
    TEST_ASSERT_NOT_NULL(s);

    struct shell_io io;
    struct capture_ctx cap;
    capture_init(&io, &cap);
    cap.next_rx = 'Z';
    s->io = &io;

    shell_session_bind(t, s);
    int c = shell_try_getc();
    TEST_ASSERT_EQUAL_INT('Z', c);
    /* Drained — next_rx is now -1 */
    int c2 = shell_try_getc();
    TEST_ASSERT_EQUAL_INT(-1, c2);

    shell_session_unbind(t);
    s->io = NULL;
    shell_session_free(s);
}

/* ============================================================================
 * Input that arrives in one batch with a command (#1872)
 *
 * The backend hands over everything it has in one read_buf call, as TCP and
 * SSH do, so what follows the command line lands in the session's prefetch.
 * ========================================================================== */

struct paste_fixture {
    struct shell_io       io;
    struct capture_ctx    cap;
    struct shell_session *s;
    const char           *rx;       /* not yet handed to the session */
};

static struct paste_fixture paste;
static bool paste_delivers_crlf;    /* as SSH; false: as telnet */

static int paste_try_read_char(struct shell_io *io)
{
    (void)io;
    return *paste.rx != '\0' ? (int)(uint8_t)*paste.rx++ : -1;
}

static int paste_read_buf(struct shell_io *io, char *dst, int max_len)
{
    (void)io;
    int n = 0;
    while (n < max_len && *paste.rx != '\0') {
        dst[n++] = *paste.rx++;
    }
    return n > 0 ? n : -1;          /* empty: the session closed */
}

/* Paste `input`, and read and run its first line as the REPL does. Returns
 * the command's result; `next` gets the command line the shell reads after
 * it, or "<closed>". */
static int paste_run(const char *input, char *next, int next_len)
{
    char line[64];
    memset(&paste, 0, sizeof(paste));
    capture_init(&paste.io, &paste.cap);
    paste.io.read_char = paste_try_read_char;   /* never waits: -1 = closed */
    paste.io.try_read_char = paste_try_read_char;
    paste.io.read_buf = paste_read_buf;
    paste.io.delivers_crlf = paste_delivers_crlf;
    paste.rx = input;
    paste.s = shell_session_alloc();
    if (paste.s == NULL) {
        return -100;
    }
    paste.s->io = &paste.io;
    shell_session_bind(task_current(), paste.s);

    int rc = -101;
    if (shell_read_command("", line, (int)sizeof(line)) > 0) {
        rc = shell_execute(line);
    }
    if (shell_read_command("", next, next_len) < 0) {
        strcpy(next, "<closed>");
    }

    shell_session_unbind(task_current());
    paste.s->io = NULL;
    shell_session_free(paste.s);
    return rc;
}

static void test_pasted_text_goes_to_slm_stream(void)
{
    char next[32];
    /* No such session: the prompt is read, then refused. */
    (void)paste_run("slm stream 99\rhello there\r\rversion\r", next, (int)sizeof(next));
    TEST_ASSERT_NULL(strstr(paste.cap.buf, "session closed"));
    TEST_ASSERT_NOT_NULL(strstr(paste.cap.buf, "hello there"));
    TEST_ASSERT_EQUAL_STRING("version", next);
}

static void test_pasted_text_goes_to_lua_readers(void)
{
    char next[32];
    TEST_ASSERT_EQUAL_INT(0, paste_run(
        "lua -e \"assert(slm.read_line()=='abc')\"\rabc\rversion\r",
        next, (int)sizeof(next)));
    TEST_ASSERT_EQUAL_STRING("version", next);

    TEST_ASSERT_EQUAL_INT(0, paste_run(
        "lua -e \"assert(slm.try_getc()=='k')\"\rkversion\r",
        next, (int)sizeof(next)));
    TEST_ASSERT_EQUAL_STRING("version", next);

    TEST_ASSERT_EQUAL_INT(0, paste_run(
        "lua\rslm.print(6*7)\rexit\rversion\r", next, (int)sizeof(next)));
    TEST_ASSERT_NOT_NULL(strstr(paste.cap.buf, "42"));
    TEST_ASSERT_EQUAL_STRING("version", next);
}

static void test_pasted_key_quits_top(void)
{
    char next[32];
    /* Two refreshes at most, so a missed key ends too. */
    TEST_ASSERT_EQUAL_INT(0, paste_run("top -n 2\rqversion\r", next, (int)sizeof(next)));
    TEST_ASSERT_EQUAL_STRING("version", next);
}

/* SSH: the LF of the command's CR LF is not a blank line for the command, and
 * a raw reader still gets every byte. */
static void test_pasted_crlf_is_one_enter(void)
{
    char next[32];
    paste_delivers_crlf = true;
    const int rc = paste_run(
        "lua -e \"assert(slm.read_line()=='abc')\"\r\nabc\r\nversion\r\n",
        next, (int)sizeof(next));
    paste_delivers_crlf = false;
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_STRING("version", next);

    struct shell_session *s = shell_session_alloc();
    TEST_ASSERT_NOT_NULL(s);
    capture_init(&paste.io, &paste.cap);
    paste.io.read_buf = paste_read_buf;
    paste.io.delivers_crlf = true;
    paste.rx = "put\r\nX\n\n";
    s->io = &paste.io;
    shell_session_bind(task_current(), s);
    char raw[8] = { 0 };
    const int n_line = shell_read_command("", next, (int)sizeof(next));
    const int n_raw = shell_session_read_raw(raw, (int)sizeof(raw));
    shell_session_unbind(task_current());
    s->io = NULL;
    shell_session_free(s);
    TEST_ASSERT_EQUAL_INT(3, n_line);
    TEST_ASSERT_EQUAL_INT(4, n_raw);
    TEST_ASSERT_EQUAL_INT(0, memcmp(raw, "\nX\n\n", 4));
}

#if defined(ENABLE_NETWORKING)
static char   telnet_text[128];
static size_t telnet_text_len;

static void telnet_text_rx(void *ctx, uint8_t byte)
{
    (void)ctx;
    if (telnet_text_len + 1u < sizeof(telnet_text)) {
        telnet_text[telnet_text_len++] = (char)byte;
        telnet_text[telnet_text_len] = '\0';
    }
}

/* Telnet: the parser drops the LF of a CR LF, so the bare LF after it is the
 * blank line that ends the prompt, and is not dropped a second time. */
static void test_pasted_blank_lf_ends_stream_over_telnet(void)
{
    static const char wire[] = "slm stream 99\r\nhello\r\n\nversion\r\n";
    struct telnet_ops ops = { .inject_rx = telnet_text_rx };
    struct telnet_parser tp;
    char next[32];

    telnet_text_len = 0;
    telnet_init(&tp, &ops);
    telnet_rx(&tp, (const uint8_t *)wire, sizeof(wire) - 1u);
    TEST_ASSERT_EQUAL_STRING("slm stream 99\rhello\r\nversion\r", telnet_text);

    (void)paste_run(telnet_text, next, (int)sizeof(next));
    TEST_ASSERT_EQUAL_STRING("version", next);
}
#endif

/* A task that is not the session's owner (a Lua task that falls back to the
 * console) reads the backend and leaves the owner's prefetch alone; its
 * interrupt poll takes no key. A pool session stands in for the console, so
 * the running shell task never sees the mock. */
static void test_non_owner_leaves_the_prefetch_alone(void)
{
    struct shell_session *s = shell_session_alloc();
    TEST_ASSERT_NOT_NULL(s);
    capture_init(&paste.io, &paste.cap);
    s->io = &paste.io;
    shell_session_bind(task_current(), s);
    s->read_prefetch[0] = 'P';
    s->read_prefetch_pos = 0;
    s->read_prefetch_len = 1;

    s->owner_task = NULL;
    paste.cap.next_rx = 0x03;
    const bool interrupted = shell_session_poll_interrupt();
    const int left = paste.cap.next_rx;
    paste.cap.next_rx = 'B';
    const int other = shell_try_getc();
    const int other_empty = shell_try_getc();
    char raw = 0;
    paste.cap.next_rx = 'R';
    const int raw_n = shell_session_read_raw(&raw, 1);

    s->owner_task = task_current();
    const int own = shell_try_getc();
    paste.cap.next_rx = 0x03;
    const bool own_interrupted = shell_session_poll_interrupt();

    shell_session_unbind(task_current());
    s->io = NULL;
    shell_session_free(s);

    TEST_ASSERT_FALSE(interrupted);
    TEST_ASSERT_EQUAL_INT(0x03, left);
    TEST_ASSERT_EQUAL_INT('B', other);
    TEST_ASSERT_EQUAL_INT(-1, other_empty);
    TEST_ASSERT_EQUAL_INT(1, raw_n);
    TEST_ASSERT_EQUAL_INT('R', raw);
    TEST_ASSERT_EQUAL_INT('P', own);
    TEST_ASSERT_TRUE(own_interrupted);
}

/* ============================================================================
 * Nested dispatch — regression for the pi_mutex self-deadlock
 *
 * Background: `dispatch_cmd` acquires shell_mutex (a non-recursive
 * pi_mutex) around mutating commands. Before the fix, a mutating
 * handler that reached into shell_execute() for another mutating
 * command would try to acquire a mutex it already held — deadlock.
 * After the fix, pi_mutex_held_by_self() lets the dispatcher skip
 * the nested acquire while preserving the outer lock.
 *
 * This test registers two external commands, has the outer one call
 * shell_execute() on the inner, and asserts the inner handler ran.
 * If the deadlock regressed, the test task would block here and the
 * whole make-test timeout would fire.
 * ============================================================================ */

static volatile bool nested_inner_ran;
static volatile int  nested_depth_on_inner;

static int nested_inner_cmd(int argc, char *argv[])
{
    (void)argc;
    (void)argv;
    /* Both outer and inner are mutating; if dispatch_cmd didn't skip
     * the nested acquire we would never reach this line. Count and
     * set the flag so the test can assert both. */
    nested_depth_on_inner++;
    nested_inner_ran = true;
    return 0;
}

static int nested_outer_cmd(int argc, char *argv[])
{
    (void)argc;
    (void)argv;
    return shell_execute("t_nested_inner");
}

static void test_nested_mutating_dispatch_no_deadlock(void)
{
    shell_cmd_t inner = {
        .name = "t_nested_inner",
        .handler = nested_inner_cmd,
        .help = "regression: inner mutating command",
        .mutates = true,
        .category = SHELL_CAT_SHELL,  /* test fixture; category irrelevant */
    };
    shell_cmd_t outer = {
        .name = "t_nested_outer",
        .handler = nested_outer_cmd,
        .help = "regression: outer mutating command",
        .mutates = true,
        .category = SHELL_CAT_SHELL,  /* test fixture; category irrelevant */
    };
    TEST_ASSERT_EQUAL_INT(0, shell_register_command(&inner));
    TEST_ASSERT_EQUAL_INT(0, shell_register_command(&outer));

    nested_inner_ran       = false;
    nested_depth_on_inner  = 0;

    int rc = shell_execute("t_nested_outer");
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_TRUE(nested_inner_ran);
    TEST_ASSERT_EQUAL_INT(1, nested_depth_on_inner);
}


/* ============================================================================
 * Blocking input releases shell_mutex (#1103)
 *
 * A boosted holder polling for input with yield() would stay ahead of the
 * IDLE tasks on its CPU, so input waits run without the lock.
 * ========================================================================== */

static bool mutex_held_at_read;
static uint32_t mutex_probe_reads;

static bool shell_mutex_held(void)
{
    bool held = shell_mutation_pause();
    shell_mutation_resume(held);
    return held;
}

static volatile bool lock_waiter_ran;

static void lock_waiter_task(void *arg)
{
    (void)arg;
    const bool locked = shell_mutation_lock();
    lock_waiter_ran = true;
    shell_mutation_unlock(locked);
    task_exit();
}

static bool lock_wanted_becomes(bool want)
{
    for (uint32_t t = 0; t < 5000u && shell_mutation_lock_wanted() != want; t += 10u) {
        sleep_ms(10);
    }
    return shell_mutation_lock_wanted() == want;
}

/* #1814: the lock is wanted only while a live task waits for the caller's. */
static void test_shell_lock_wanted(void)
{
    const bool free_wanted = shell_mutation_lock_wanted();
    const bool locked = shell_mutation_lock();
    const bool alone = shell_mutation_lock_wanted();
    bool seen[2] = { false, false };
    bool gone = false;
    int rc_kill = -1;

    for (int i = 0; i < 2; i++) {       /* the first one is killed */
        struct task *t = task_create("lock-waiter", lock_waiter_task, NULL);
        if (t == NULL) {
            break;
        }
        const uint32_t generation = t->generation;
        lock_waiter_ran = false;
        scheduler_add_task(t);
        seen[i] = lock_wanted_becomes(true);
        if (i == 0) {
            rc_kill = task_kill(t, generation);
            gone = lock_wanted_becomes(false);
        }
    }
    shell_mutation_unlock(locked);
    for (uint32_t t = 0; t < 5000u && !lock_waiter_ran; t += 10u) {
        sleep_ms(10);
    }

    TEST_ASSERT_TRUE(locked);
    TEST_ASSERT_FALSE(free_wanted);
    TEST_ASSERT_FALSE(alone);
    TEST_ASSERT_TRUE(seen[0]);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, rc_kill);
    TEST_ASSERT_TRUE(gone);
    TEST_ASSERT_TRUE(seen[1]);
    TEST_ASSERT_TRUE(lock_waiter_ran);
    TEST_ASSERT_FALSE(shell_mutation_lock_wanted());
}

static int mutex_probe_read_char(struct shell_io *io)
{
    (void)io;
    mutex_held_at_read = shell_mutex_held();
    mutex_probe_reads++;
    return '\n';
}

/* Through a pointer: x86-64 GCC otherwise rewrites getchar() as getc(stdin). */
static int (*volatile input_getchar)(void) = getchar;

static bool held_before_input;
static bool held_at_getchar;
static bool held_after_getchar;
static bool held_at_read_raw;
static bool held_after_read_raw;

static int input_probe_cmd(int argc, char *argv[])
{
    (void)argc;
    (void)argv;
    char c;

    held_before_input = shell_mutex_held();
    (void)input_getchar();
    held_at_getchar = mutex_held_at_read;
    held_after_getchar = shell_mutex_held();
    (void)shell_session_read_raw(&c, 1);
    held_at_read_raw = mutex_held_at_read;
    held_after_read_raw = shell_mutex_held();
    return 0;
}

static void test_blocking_input_releases_shell_mutex(void)
{
    shell_cmd_t probe = {
        .name = "t_input_probe",
        .handler = input_probe_cmd,
        .help = "regression: input wait under the shell mutex",
        .mutates = true,
        .category = SHELL_CAT_SHELL,  /* test fixture; category irrelevant */
    };
    TEST_ASSERT_EQUAL_INT(0, shell_register_command(&probe));

    struct task *t = task_current();
    struct shell_session *s = shell_session_alloc();
    TEST_ASSERT_NOT_NULL(s);
    struct shell_io io;
    struct capture_ctx cap;
    capture_init(&io, &cap);
    io.read_char = mutex_probe_read_char;
    io.try_read_char = mutex_probe_read_char;
    s->io = &io;
    shell_session_bind(t, s);

    mutex_held_at_read = true;
    int rc_cmd = shell_execute("t_input_probe");

    /* Control: a non-blocking read keeps the lock, so the probe can see it. */
    mutex_held_at_read = false;
    mutex_probe_reads = 0;
    int rc_try = shell_execute("lua-admin -e slm.try_getc()");
    bool try_reads = mutex_probe_reads == 1;
    bool held_at_try = mutex_held_at_read;

    mutex_held_at_read = true;
    mutex_probe_reads = 0;
    int rc_line = shell_execute("lua-admin -e slm.read_line()");
    bool line_reads = mutex_probe_reads == 1;
    bool held_at_line = mutex_held_at_read;

    /* A blank line ends the prompt before any session is looked up. */
    mutex_held_at_read = true;
    mutex_probe_reads = 0;
    int rc_stream = shell_execute("slm stream 0");
    bool stream_reads = mutex_probe_reads == 1;
    bool held_at_stream = mutex_held_at_read;

    shell_session_unbind(t);
    s->io = NULL;
    shell_session_free(s);

    TEST_ASSERT_EQUAL_INT(0, rc_cmd);
    TEST_ASSERT_TRUE(held_before_input);
    TEST_ASSERT_FALSE(held_at_getchar);
    TEST_ASSERT_TRUE(held_after_getchar);
    TEST_ASSERT_FALSE(held_at_read_raw);
    TEST_ASSERT_TRUE(held_after_read_raw);

    TEST_ASSERT_EQUAL_INT(0, rc_try);
    TEST_ASSERT_TRUE(try_reads);
    TEST_ASSERT_TRUE(held_at_try);

    TEST_ASSERT_EQUAL_INT(0, rc_line);
    TEST_ASSERT_TRUE(line_reads);
    TEST_ASSERT_FALSE(held_at_line);

    TEST_ASSERT_EQUAL_INT(0, rc_stream);
    TEST_ASSERT_TRUE(stream_reads);
    TEST_ASSERT_FALSE(held_at_stream);
}

static void test_getchar_reads_the_prefetch_first(void)
{
    char line[16];
    struct shell_session *s = shell_session_alloc();
    TEST_ASSERT_NOT_NULL(s);
    capture_init(&paste.io, &paste.cap);
    paste.io.read_buf = paste_read_buf;
    paste.cap.next_rx = 'B';            /* the backend's next byte */
    paste.rx = "cmd\rP";
    s->io = &paste.io;
    shell_session_bind(task_current(), s);
    (void)shell_read_command("", line, (int)sizeof(line));
    const int first = input_getchar();
    const int second = input_getchar();
    shell_session_unbind(task_current());
    s->io = NULL;
    shell_session_free(s);
    TEST_ASSERT_EQUAL_INT('P', first);
    TEST_ASSERT_EQUAL_INT('B', second);
}

/* ============================================================================
 * Lua shell command regressions
 * ============================================================================ */

/* The rest of this file's `lua -e` assertions only mean something if a Lua
 * error comes back as a failure and quoted code really runs (#1136). */
static void test_lua_command_reports_errors_and_runs_quoted_code(void)
{
    TEST_ASSERT_EQUAL_INT(0, shell_execute("lua -e \"assert(1 + 1 == 2)\""));
    TEST_ASSERT_NOT_EQUAL(0, shell_execute("lua -e \"assert(1 + 1 == 3)\""));
    TEST_ASSERT_NOT_EQUAL(0, shell_execute("lua -e \"error('boom')\""));
    TEST_ASSERT_NOT_EQUAL(0, shell_execute("lua -e \"this is not lua\""));
    TEST_ASSERT_EQUAL_INT(0, shell_execute("lua -e 'assert(\"a b\" == \"a b\")'"));
    /* A script that fails. */
    write_lfs_file("/mnt/files/lua_fails.lua", "error('boom')");
    TEST_ASSERT_NOT_EQUAL(0, shell_execute("lua /mnt/files/lua_fails.lua"));
}

static void test_lua_command_non_repl_state_does_not_persist_per_session(void)
{
    struct task *cur = task_current();
    TEST_ASSERT_NOT_NULL(cur);

    struct shell_session *s = shell_session_alloc();
    TEST_ASSERT_NOT_NULL(s);

    shell_session_bind(cur, s);
    TEST_ASSERT_EQUAL_INT(0, shell_execute("lua -e \"session_value = 11\""));
    TEST_ASSERT_EQUAL_INT(0, shell_execute("lua -e \"assert(session_value == nil)\""));
    TEST_ASSERT_NULL(s->lua);

    shell_session_unbind(cur);
    shell_session_free(s);
}

static void test_lua_command_state_does_not_persist_on_console(void)
{
    struct task *cur = task_current();
    TEST_ASSERT_NOT_NULL(cur);

    shell_session_unbind(cur);
    struct shell_session *console = shell_session_console();
    TEST_ASSERT_NOT_NULL(console);
    console->lua = NULL;

    TEST_ASSERT_EQUAL_INT(0, shell_execute("lua -e \"console_value = 11\""));
    TEST_ASSERT_NULL(console->lua);
    TEST_ASSERT_EQUAL_INT(0, shell_execute("lua -e \"assert(console_value == nil)\""));
    TEST_ASSERT_NULL(console->lua);
}

static void test_lua_command_arg_table_rebuilt_per_invocation(void)
{
    struct task *cur = task_current();
    TEST_ASSERT_NOT_NULL(cur);

    write_lfs_file("/mnt/files/lua_args_first.lua",
                   "assert(arg[0]=='/mnt/files/lua_args_first.lua');"
                   "assert(arg[1]=='foo');assert(arg[2]=='bar')");
    write_lfs_file("/mnt/files/lua_args_second.lua",
                   "assert(arg[0]=='/mnt/files/lua_args_second.lua');"
                   "assert(arg[1]==nil);assert(arg[2]==nil)");

    struct shell_session *s = shell_session_alloc();
    TEST_ASSERT_NOT_NULL(s);
    shell_session_bind(cur, s);

    TEST_ASSERT_EQUAL_INT(0, shell_execute("lua /mnt/files/lua_args_first.lua foo bar"));
    TEST_ASSERT_EQUAL_INT(0, shell_execute("lua /mnt/files/lua_args_second.lua"));
    TEST_ASSERT_EQUAL_INT(0, shell_execute("lua -e \"assert(arg == nil)\""));

    shell_session_unbind(cur);
    shell_session_free(s);
}

static void test_lua_command_relative_path_uses_session_cwd(void)
{
    struct task *cur = task_current();
    TEST_ASSERT_NOT_NULL(cur);

    write_lfs_file("/mnt/files/lua_relative.lua",
                   "relative_ok = 'yes'");

    struct shell_session *s = shell_session_alloc();
    TEST_ASSERT_NOT_NULL(s);
    shell_session_bind(cur, s);
    strcpy(s->cwd, "/mnt/files");

    TEST_ASSERT_EQUAL_INT(0, shell_execute("lua lua_relative.lua"));
    TEST_ASSERT_NULL(s->lua);

    shell_session_unbind(cur);
    shell_session_free(s);
}

static void test_lua_default_surface_excludes_admin_bindings(void)
{
    struct task *cur = task_current();
    TEST_ASSERT_NOT_NULL(cur);

    struct shell_session *s = shell_session_alloc();
    TEST_ASSERT_NOT_NULL(s);
    shell_session_bind(cur, s);

    TEST_ASSERT_EQUAL_INT(0,
        shell_execute("lua -e \"assert(slm.shell_exec == nil); assert(slm.telnetd_start == nil); assert(slm.task_kill == nil)\""));
    TEST_ASSERT_EQUAL_INT(0,
        shell_execute("lua-admin -e \"assert(type(slm.shell_exec) == 'function'); assert(type(slm.task_kill) == 'function')\""));

    shell_session_unbind(cur);
    shell_session_free(s);
}

/* ============================================================================
 * help <cmd> routing — regression for the uart_puts vs shell_puts bug
 *
 * `help_show` originally wrote the help text via `uart_puts` and the
 * "No help available" line via `uart_printf`, which bypassed per-session
 * I/O routing. UART users got correct output by accident (uart_puts
 * still hits the same console). Telnet users got nothing — the help
 * text went to the physical UART, not their socket.
 *
 * These tests bind a capture-mode shell_io to the current task and run
 * `help cp` / `help nonexistent`, asserting the captured buffer is what
 * the user sees. If `help_show` ever regresses to uart_puts, the
 * capture buffer stays empty and the tests fail loudly.
 * ============================================================================ */

static void test_help_show_routes_to_bound_session(void)
{
    struct task *t = task_current();
    struct shell_session *s = shell_session_alloc();
    TEST_ASSERT_NOT_NULL(s);

    struct shell_io io;
    struct capture_ctx cap;
    capture_init(&io, &cap);
    s->io = &io;

    shell_session_bind(t, s);
    int rc = shell_execute("help cp");
    shell_session_unbind(t);
    s->io = NULL;
    shell_session_free(s);

    TEST_ASSERT_EQUAL_INT(0, rc);
    /* Capture must contain the body of the cp help entry, not be empty.
     * The leading line "cp - Copy files" is unique to that entry, so a
     * substring check is enough to prove routing landed in the session. */
    TEST_ASSERT_NOT_EQUAL(0, cap.len);
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "cp - Copy files"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "Usage:"));
}

static void test_help_show_unknown_command_routes_to_bound_session(void)
{
    struct task *t = task_current();
    struct shell_session *s = shell_session_alloc();
    TEST_ASSERT_NOT_NULL(s);

    struct shell_io io;
    struct capture_ctx cap;
    capture_init(&io, &cap);
    s->io = &io;

    shell_session_bind(t, s);
    int rc = shell_execute("help nonexistent_xyz");
    shell_session_unbind(t);
    s->io = NULL;
    shell_session_free(s);

    /* Unknown command path returns -1 from help_show, propagated by
     * cmd_help. The "No help available" diagnostic must reach the
     * session, not silently disappear into the UART. */
    TEST_ASSERT_EQUAL_INT(-1, rc);
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "No help available"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "nonexistent_xyz"));
}

/* ============================================================================
 * Entry point
 * ============================================================================ */

/* ============================================================================
 * #1518: `ktest` gives its caller back the session binding it had.
 *
 * The tests run in the caller's task and bind and unbind it. The binding
 * decides who is the serial console (shell_session_on_console), so each of
 * the three callers below must come out as it went in, whatever the tests
 * did in between. The runs stand in for a test run: one leaves the task
 * unbound, the other leaves it bound to the console session.
 * ============================================================================ */

static int ks_leave_unbound(void)
{
    shell_session_unbind(task_current());
    return 0;
}

static int ks_leave_on_console(void)
{
    shell_session_bind(task_current(), shell_session_console());
    return 0;
}

/* What the test task and the console session had before a ks_ test. */
struct ks_saved {
    struct shell_session *bound;
    struct task *console_owner;
    uint64_t console_token;     /* shell_session_bind() writes it too */
};

static struct ks_saved ks_save(void)
{
    struct ks_saved s = {
        .bound = shell_session_bound(task_current()),
        .console_owner = shell_session_console()->owner_task,
        .console_token = shell_session_console()->task_token,
    };
    return s;
}

static void ks_restore(struct ks_saved s)
{
    shell_session_rebind(task_current(), s.bound);
    shell_session_console()->owner_task = s.console_owner;
    shell_session_console()->task_token = s.console_token;
}

/* A telnet or SSH session that runs ktest stays on its own session. */
static void test_ktest_keeps_network_session_binding(void)
{
    const struct ks_saved saved = ks_save();
    struct task *self = task_current();
    struct shell_session *net = shell_session_alloc();
    if (net == NULL) {
        ks_restore(saved);
        TEST_FAIL_MESSAGE("no free shell session");
        return;
    }
    shell_session_bind(self, net);
    (void)test_harness_run_keeping_session(ks_leave_unbound);
    struct shell_session *after_unbind = shell_session_bound(self);
    (void)test_harness_run_keeping_session(ks_leave_on_console);
    struct shell_session *after_console = shell_session_bound(self);
    const bool passes_for_console = shell_session_on_console();
    shell_session_unbind(self);
    shell_session_free(net);
    ks_restore(saved);

    TEST_ASSERT_TRUE_MESSAGE(after_unbind == net,
                             "a network session's task was left without its session");
    TEST_ASSERT_TRUE_MESSAGE(after_console == net,
                             "a network session's task was left on the console session");
    TEST_ASSERT_FALSE_MESSAGE(passes_for_console,
                              "a network session's task passes for the console");
}

/* A task with no session of its own has none afterwards: bound to the
 * console session it would pass for the console. */
static void test_ktest_keeps_unbound_task_unbound(void)
{
    const struct ks_saved saved = ks_save();
    struct task *self = task_current();
    shell_session_unbind(self);
    (void)test_harness_run_keeping_session(ks_leave_on_console);
    struct shell_session *after = shell_session_bound(self);
    const bool passes_for_console = shell_session_on_console();
    ks_restore(saved);

    TEST_ASSERT_TRUE_MESSAGE(after == NULL, "a task without a session was given one");
    TEST_ASSERT_FALSE_MESSAGE(passes_for_console,
                              "a task without a session passes for the console");
}

/* The console's shell task is the console again. */
static void test_ktest_keeps_console_binding(void)
{
    const struct ks_saved saved = ks_save();
    struct task *self = task_current();
    shell_session_bind(self, shell_session_console());
    (void)test_harness_run_keeping_session(ks_leave_unbound);
    const bool on_console = shell_session_on_console();
    ks_restore(saved);

    TEST_ASSERT_TRUE_MESSAGE(on_console, "the console lost its binding");
}

/* A `ktest` typed while a test run is in progress (this one: the boot run,
 * or the `ktest` that runs this test) is refused as busy, and the filter
 * and its statistics are as they were. Without the guard the second run
 * replaced both, and Unity's state, under the first: the SSH-session
 * refusal test gives up the shell mutation lock while it waits, so that
 * lock does not keep a second session's `ktest` out. */
static void test_ktest_refuses_second_run(void)
{
    static char a0[] = "ktest", a1[] = "test_ktest_keeps_console_binding";
    static test_filter_t filter_before;
    static test_filter_stats_t stats_before[TEST_FILTER_MAX_NAMES];
    char *argv[] = { a0, a1 };
    memcpy(&filter_before, &g_test_filter, sizeof(filter_before));
    memcpy(stats_before, g_test_filter_stats, sizeof(stats_before));
    const bool busy = test_harness_run_busy();

    const int rc = test_harness_ktest(2, argv);

    const bool busy_after = test_harness_run_busy();
    const bool filter_same =
        memcmp(&filter_before, &g_test_filter, sizeof(filter_before)) == 0;
    const bool stats_same =
        memcmp(stats_before, g_test_filter_stats, sizeof(stats_before)) == 0;

    TEST_ASSERT_TRUE_MESSAGE(busy, "no run is marked in progress while a test runs");
    TEST_ASSERT_EQUAL_INT(TEST_HARNESS_KTEST_BUSY, rc);
    TEST_ASSERT_TRUE_MESSAGE(busy_after, "the refused ktest ended the first run's guard");
    TEST_ASSERT_TRUE_MESSAGE(filter_same, "the refused ktest changed the test filter");
    TEST_ASSERT_TRUE_MESSAGE(stats_same, "the refused ktest changed the filter statistics");
}

/* A run whose task was killed part-way does not keep the guard until the
 * next boot (it did: every later `ktest` answered busy, and what the dead
 * run's fixtures had changed stayed changed). While the owner lives a
 * second run is refused and nothing is reset; once it is killed the next
 * run takes the guard over and the reset runs once, with the guard held;
 * a run that ended leaves the guard free, with no reset. The guard here is
 * the test's own, of the type the harness uses for its one guard. */
static struct {
    struct test_run_guard guard;
    volatile bool taken;
    int           begin_rc;
    uint32_t      resets;
    bool          held_at_reset;
} dead_guard;

static void dead_guard_reset(void)
{
    dead_guard.resets++;
    dead_guard.held_at_reset = dead_guard.guard.owner == task_current();
}

static void dead_guard_task(void *arg)
{
    (void)arg;
    dead_guard.begin_rc = test_run_guard_begin(&dead_guard.guard, dead_guard_reset);
    dead_guard.taken = true;
    for (;;) {                  /* a test that waits, with no lock held */
        sleep_ms(10);
    }
}

static void test_ktest_guard_reclaimed_from_killed_run(void)
{
    memset(&dead_guard, 0, sizeof(dead_guard));
    struct task *t = task_create_with_priority("dead_guard", dead_guard_task, NULL,
                                               TASK_PRIORITY_NORMAL);
    if (t == NULL) {
        TEST_FAIL_MESSAGE("no task");
    }
    const uint32_t gen = t->generation;
    scheduler_add_task(t);
    for (uint32_t ms = 0; ms < 2000u && !dead_guard.taken; ms += 10u) {
        sleep_ms(10);
    }
    const bool taken = dead_guard.taken;
    const int first_rc = dead_guard.begin_rc;
    const bool busy_alive = test_run_guard_busy(&dead_guard.guard);
    const int second_rc = test_run_guard_begin(&dead_guard.guard, dead_guard_reset);
    const uint32_t resets_alive = dead_guard.resets;

    const int kill_rc = task_kill(t, gen);
    for (uint32_t ms = 0; ms < 2000u && !task_is_over(t, gen); ms += 10u) {
        sleep_ms(10);
    }
    const bool over = task_is_over(t, gen);
    const bool busy_dead = test_run_guard_busy(&dead_guard.guard);
    const int reclaim_rc = test_run_guard_begin(&dead_guard.guard, dead_guard_reset);
    const uint32_t resets_reclaim = dead_guard.resets;
    const bool held_at_reset = dead_guard.held_at_reset;
    const bool busy_mine = test_run_guard_busy(&dead_guard.guard);
    test_run_guard_end(&dead_guard.guard);
    const bool busy_ended = test_run_guard_busy(&dead_guard.guard);
    const int again_rc = test_run_guard_begin(&dead_guard.guard, dead_guard_reset);
    const uint32_t resets_again = dead_guard.resets;
    test_run_guard_end(&dead_guard.guard);
    if (!over) {
        scheduler_terminate_task(t);
    }
    (void)task_destroy_gen(t, gen);

    TEST_ASSERT_TRUE(taken);
    TEST_ASSERT_EQUAL_INT(TEST_RUN_TAKEN, first_rc);
    TEST_ASSERT_TRUE(busy_alive);
    TEST_ASSERT_EQUAL_INT(TEST_RUN_BUSY, second_rc);
    TEST_ASSERT_EQUAL_UINT32(0, resets_alive);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, kill_rc);
    TEST_ASSERT_TRUE(over);
    TEST_ASSERT_FALSE_MESSAGE(busy_dead, "a killed run still counts as in progress");
    TEST_ASSERT_TRUE_MESSAGE(reclaim_rc == TEST_RUN_RECLAIMED,
                             "the guard of a killed run was not taken over");
    TEST_ASSERT_EQUAL_UINT32(1, resets_reclaim);
    TEST_ASSERT_TRUE_MESSAGE(held_at_reset, "the reset ran without the guard held");
    TEST_ASSERT_TRUE(busy_mine);
    TEST_ASSERT_FALSE(busy_ended);
    TEST_ASSERT_EQUAL_INT(TEST_RUN_TAKEN, again_rc);
    TEST_ASSERT_EQUAL_UINT32(1, resets_again);
}

/* A run typed as `ktest` is told from the boot run by its filter: tests
 * that must leave an operator's state alone (the network-cycling tests of
 * test_sshd_hostkey_retry.c) ask test_harness_run_is_ktest(). Checked on a
 * filter of the test's own, marked the way cmd_ktest() marks its filter:
 * a second `ktest` cannot be started from inside a run. */
static void test_ktest_run_is_told_from_boot_run(void)
{
    test_filter_t f;
    memset(&f, 0, sizeof(f));
    const bool unmarked = test_harness_filter_is_ktest(&f);
    f.active = true;
    f.source = "build";                 /* a TEST_FILTER= boot run */
    const bool boot_filtered = test_harness_filter_is_ktest(&f);
    test_harness_filter_mark_ktest(&f);
    const bool marked = test_harness_filter_is_ktest(&f);
    const bool active_when_marked = f.active;
    f.active = false;                   /* the run has ended */
    const bool ended = test_harness_filter_is_ktest(&f);

    TEST_ASSERT_FALSE_MESSAGE(unmarked, "an unfiltered boot run counts as ktest");
    TEST_ASSERT_FALSE_MESSAGE(boot_filtered, "a filtered boot run counts as ktest");
    TEST_ASSERT_TRUE_MESSAGE(marked, "a ktest run is not recognised");
    TEST_ASSERT_TRUE(active_when_marked);
    TEST_ASSERT_FALSE_MESSAGE(ended, "an ended ktest run still counts");
    /* The live answer agrees with the live filter. */
    TEST_ASSERT_TRUE(test_harness_run_is_ktest() ==
                     test_harness_filter_is_ktest(&g_test_filter));
}

int test_suite_shell_session(void)
{
    UNITY_BEGIN();

    RUN_TEST(test_ktest_refuses_second_run);
    RUN_TEST(test_ktest_guard_reclaimed_from_killed_run);
    RUN_TEST(test_ktest_run_is_told_from_boot_run);
    RUN_TEST(test_ktest_keeps_network_session_binding);
    RUN_TEST(test_ktest_keeps_unbound_task_unbound);
    RUN_TEST(test_ktest_keeps_console_binding);

    RUN_TEST(test_console_session_is_singleton);
    RUN_TEST(test_console_session_has_defaults);

    RUN_TEST(test_alloc_returns_fresh_session);
    RUN_TEST(test_alloc_returns_distinct_slots);
    RUN_TEST(test_pool_exhaustion_returns_null);
    RUN_TEST(test_free_console_is_noop);
    RUN_TEST(test_free_null_is_noop);

    RUN_TEST(test_current_falls_back_to_console);
    RUN_TEST(test_bind_unbind_round_trip);
    RUN_TEST(test_bind_overrides_prior_binding);
    RUN_TEST(test_bind_works_for_task_id_past_max_tasks);
    RUN_TEST(test_binding_not_inherited_by_recycled_slot);
    RUN_TEST(test_session_task_slot_inverts_task_slot);
    RUN_TEST(test_unbind_null_task_is_noop);

    RUN_TEST(test_cwd_isolated_per_session);

    RUN_TEST(test_io_puts_writes_string);
    RUN_TEST(test_io_puts_null_string_is_noop);
    RUN_TEST(test_io_puts_null_io_is_noop);
    RUN_TEST(test_io_printf_formats_correctly);
    RUN_TEST(test_io_vprintf_formats_correctly);
    RUN_TEST(test_io_printf_null_inputs_are_noop);
    RUN_TEST(test_io_printf_truncates_long_output_gracefully);

    RUN_TEST(test_shell_puts_routes_to_bound_session);
    RUN_TEST(test_shell_putc_routes_to_bound_session);
    RUN_TEST(test_shell_getc_reads_from_bound_session);
    RUN_TEST(test_pasted_text_goes_to_slm_stream);
    RUN_TEST(test_pasted_key_quits_top);
    RUN_TEST(test_pasted_text_goes_to_lua_readers);
    RUN_TEST(test_pasted_crlf_is_one_enter);
#if defined(ENABLE_NETWORKING)
    RUN_TEST(test_pasted_blank_lf_ends_stream_over_telnet);
#endif
    RUN_TEST(test_non_owner_leaves_the_prefetch_alone);

    RUN_TEST(test_help_show_routes_to_bound_session);
    RUN_TEST(test_help_show_unknown_command_routes_to_bound_session);

    RUN_TEST(test_nested_mutating_dispatch_no_deadlock);
    RUN_TEST(test_shell_lock_wanted);
    RUN_TEST(test_blocking_input_releases_shell_mutex);
    RUN_TEST(test_getchar_reads_the_prefetch_first);
    RUN_TEST(test_lua_command_reports_errors_and_runs_quoted_code);
    RUN_TEST(test_lua_command_non_repl_state_does_not_persist_per_session);
    RUN_TEST(test_lua_command_state_does_not_persist_on_console);
    RUN_TEST(test_lua_command_arg_table_rebuilt_per_invocation);
    RUN_TEST(test_lua_command_relative_path_uses_session_cwd);
    RUN_TEST(test_lua_default_surface_excludes_admin_bindings);

    return UNITY_END();
}
