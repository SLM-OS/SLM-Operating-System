/*
 * shell_session.h - Per-session shell state
 *
 * A shell_session ties a shell REPL to a specific shell_io backend and
 * carries per-session state (cwd, Lua interpreter, future peer info).
 * The console session is created at boot; additional sessions are
 * allocated from a fixed pool when a TCP connection is accepted
 * (Phase 1.3, future).
 *
 * Every shell task has exactly one session bound to it via
 * shell_session_bind(); shell_session_current() returns that session
 * for the running task. Background tasks (net_pump, idle, driver ISRs)
 * have no session and must use uart_* directly.
 */

#ifndef SHELL_SESSION_H
#define SHELL_SESSION_H

#include <stdint.h>
#include <stdbool.h>
#include "config.h"
#include "session_reap.h"
#include "vfs.h"
#include "shell.h"
#include "shell_io.h"

/* Forward declaration. Full definition lives in littlefs_slm.h; this
 * header only needs the pointer for `shell_xput_session::mnt` and
 * doesn't otherwise depend on littlefs. */
struct lfs_mount;

/* Maximum number of non-console sessions (e.g. TCP). Kept fixed so the
 * session/task/ring-buffer footprint stays statically bounded. Each slot
 * costs roughly 64 KB task stack + 8 KB ring buffers = ~72 KB, so 16 TCP
 * sessions reserve about 1.125 MB before any future per-session Lua state. */
#define MAX_TCP_SHELL_SESSIONS 16

struct task;

/* Forward-declare without pulling in <lua.h>. The field is void * so
 * this header stays lua-agnostic; lua_shell.c casts when it assigns. */
struct lua_State;

/* Default terminal size if NAWS hasn't been negotiated. Matches the
 * venerable 80x24 fallback for a VT100. */
#define SHELL_DEFAULT_COLS 80
#define SHELL_DEFAULT_ROWS 24

/* Max terminal-type string (mirrors telnet.h's TELNET_TTYPE_MAX but
 * this header doesn't pull in telnet.h). */
#define SHELL_TERM_TYPE_MAX 32

struct shell_xput_session {
    bool     active;
    char     path[VFS_MAX_PATH];
    uint32_t expected_size;
    uint32_t received_size;
    uint32_t checksum;
    /* File handle held open across all `xput chunk` calls between
     * `xput begin` and `xput finish`/`xput abort` (#588 follow-up).
     * Per-chunk open/close + seek+write+close is unsafe for bulk
     * uploads: a 1 GB transfer is ~2.25M chunk cycles at the 497 B
     * shell-line cap. Each cycle (a) leaks a LittleFS file handle
     * if the session task is torn down mid-call (LFS_SLM_MAX_FILES
     * = 4, so 4 such teardowns wedge the mount), and (b) churns LFS
     * COW metadata to the point where opens fail entirely.
     *
     * `fd` is -1 in the no-handle state (0 is a valid handle; a
     * handle is never negative, #1707). Test `mnt != NULL`, not
     * `fd`, for "is a handle held". */
    int      fd;
    /* Mount that owns `fd`, AND the "fd is held" signal. NULL
     * means no fd is open. Cached at begin so chunks don't have to
     * re-resolve `xput->path` on every write. */
    struct lfs_mount *mnt;
};

/* Per-session command-history ring. Sized at 32 × 128 = 4 KB of payload
 * plus three byte-sized counters; the entire suite (16 TCP slots +
 * console) fits in ~64 KB of BSS. Indexed newest-first by browse
 * cursor: cursor 0 selects the most recently added entry, cursor
 * count-1 selects the oldest, cursor -1 means the user is on the
 * live edit buffer (no recall). See docs/archive/plans/shell-command-history-plan.md. */
struct shell_history {
    char     entries[SHELL_HISTORY_DEPTH][SHELL_HISTORY_LINE_MAX];
    uint8_t  count;     /* valid entries (saturates at SHELL_HISTORY_DEPTH) */
    uint8_t  head;      /* slot the next add() overwrites (modulo DEPTH) */
    int8_t   cursor;    /* -1 = live edit buffer; 0..count-1 = recalled */
};

struct shell_session {
    uint32_t         id;                  /* 0 = console; 1..N = TCP */
    struct shell_io *io;                  /* input/output backend */
    char             cwd[VFS_MAX_PATH];   /* current working directory */
    struct task     *owner_task;          /* task running this session (NULL if unbound) */
    bool             in_use;              /* pool slot occupancy */

    /* Per-session Lua interpreter slot. Lazily allocated on first
     * `lua` command use in this session and torn down when the
     * session closes. Access via void * to avoid pulling <lua.h>
     * into this header. */
    void            *lua;

    /* Terminal metadata.
     *
     * For TCP sessions these are populated from telnet NAWS /
     * TERMINAL-TYPE negotiation. For the console session they stay
     * at the 80x24 defaults (UART has no way to learn window size).
     * Commands like `top` use these dimensions to lay out output;
     * term_type lets commands decide whether to emit ANSI colours.
     * Updated from net_pump context on subneg, read by the shell
     * task — volatile on the 16-bit fields so the reader doesn't
     * need a barrier.
     *
     * term_type is a multi-byte buffer without a lock. In practice
     * clients send a single TERMINAL-TYPE IS early in the session
     * and never update it, so readers observe a stable string. A
     * pathological client that re-sends TTYPE mid-session could
     * cause a torn read on one iteration; the next read sees a
     * consistent string. Callers that care (e.g. `top` checking
     * "xterm*") may want a `strncpy` into a local buffer before
     * acting on the contents. */
    volatile uint16_t window_cols;
    volatile uint16_t window_rows;
    char              term_type[SHELL_TERM_TYPE_MAX];

    /* Interrupt request (telnet IAC IP / Ctrl+C). Set from the
     * net_pump tcp_recv callback when a telnet client sends IP;
     * long-running shell commands can poll shell_interrupt_requested()
     * and bail out cleanly. shell_read_line also treats this like a
     * ^C at the prompt. Cleared by shell_clear_interrupt() once the
     * command has acted on it. */
    volatile bool     interrupt_requested;

    /* Per-session framed upload state for `xput`. Scoped to the shell
     * connection so concurrent operators cannot clobber each other's
     * transfers. */
    struct shell_xput_session xput;

    /* Per-session command history (#434). The REPL line reader pushes
     * each non-blank, non-duplicate command in here, and up / down
     * arrow recall walks the ring. Console + each TCP session has its
     * own copy so two operators editing in parallel cannot see each
     * other's recall buffer. */
    struct shell_history history;

    /* Line-edit prefetch buffer (#597 throughput perf).
     *
     * Unread input that comes before anything still in the backend. Every
     * reader drains it first (#1872): use the shell_* input functions of
     * shell.h, never io->read_char. Only the session's own task
     * (shell_session_is_mine) reads or writes it, so there is no lock.
     *
     * `shell_read_command` reads from `read_prefetch[read_prefetch_pos
     * .. read_prefetch_len)` first and only refills it from the backend
     * (shell_io_read_buf) when the local range is empty. On the TCP
     * backend this collapses ~32K per-char vtable+lock cycles per
     * `xput chunk` into ~32 batched-drain cycles, recovering the
     * ~32 ms/chunk per-char overhead identified in #597's cost breakdown.
     *
     * Lives on the session (not as a stack-local in
     * `shell_read_command`) so unconsumed bytes from a multi-line
     * paste survive across `shell_read_command` calls. Without this,
     * a paste of "cmd1\ncmd2\n" into the shell would lose `cmd2`
     * the first time `shell_read_command` returned at the first
     * newline.
     *
     * Sized to amortise the lock cycle without a stack-busting
     * allocation: 1 KB drains 8× a typical SHELL_MAX_LINE-bound
     * `xput chunk` line in 8 lock cycles, vs. 32K with the per-char
     * path. On the console the read_buf fallback yields one byte at a
     * time, so only type-ahead that shell_session_poll_interrupt saved
     * during a long command stays in it. */
    char     read_prefetch[1024];
    uint16_t read_prefetch_pos;     /* Next byte to consume in [pos, len) */
    uint16_t read_prefetch_len;     /* Bytes currently in prefetch */
    bool     read_after_cr;         /* Last text byte was CR: skip a LF */

    /* What a kill of the session's task releases by (#1802, #1578): the task
     * (kill_defer_task_token(), 0 before it has bound the session) and the
     * node that hands the session to the release task. */
    uint64_t            task_token;
    struct session_reap reap;
};

/*
 * Who releases a session. Only its own task does, at its end, or, if that
 * task was killed, the release task (session_reap.h). The creator has the
 * task watched (session_reap_watch()) before it can run; the task ends that in
 * the same IRQs-off step in which it gives the session back. If it is killed,
 * the watch's killed() calls shell_session_task_killed() and posts a node whose release() calls
 * shell_session_close_resources() and then gives the session back. A kill can
 * stop the task's own release at any point, so each step may be done twice.
 */

/* The task that runs `s` was killed: drop its Lua states, without their
 * finalizers. For the killed() of its watch; never sleeps. */
void shell_session_task_killed(struct shell_session *s);

/* Close what `s` and its task hold open: the file of a framed upload, a
 * binary transfer, the Lua state. Sleeps. Leaves the io and the pool slot. */
void shell_session_close_resources(struct shell_session *s);

/* Get the singleton console session (UART-backed). Always non-NULL
 * once the shell subsystem has been initialized. */
struct shell_session *shell_session_console(void);

/* Allocate a session from the TCP pool. Returns NULL if the pool is
 * exhausted. The returned session has id > 0, cwd set to "/", and
 * io/owner_task left NULL for the caller to populate. */
struct shell_session *shell_session_alloc(void);

/* Return a session previously obtained from shell_session_alloc to
 * the pool. Safe to call with NULL or the console session (no-op in
 * both cases). The caller is responsible for closing the shell_io
 * before freeing. Closes the session's resources first if they still are
 * open; does not sleep after shell_session_close_resources(). */
void shell_session_free(struct shell_session *s);

/* Pool slots currently allocated (#1392 leak counter). */
uint32_t shell_session_pool_in_use(void);

/* shell_session_bind calls that could not record a binding: the task
 * stayed on the console session (#1392 leak counter). */
uint32_t shell_session_bind_refused(void);

/* Task-table slot of `t` (the inverse of task_slot()), or MAX_TASKS if
 * `t` is NULL or not a task_table entry. The per-task session map is
 * indexed by this, not by t->id, which passes MAX_TASKS (#1392). */
uint32_t shell_session_task_slot(const struct task *t);

/* Defensive cleanup for an in-flight xput upload that's still
 * active when its owning session is torn down (peer RST, killed
 * task). Closes the LittleFS file handle held in
 * `s->xput.fd` if any, preventing a leak in the
 * LFS_SLM_MAX_FILES = 4 pool. Sleeps. Implementation in shell_fs.c. */
void shell_xput_session_close_for(struct shell_session *s);

/* End the xput-bin and xget-bin transfers that the killed task `token`
 * (kill_defer_task_token()) was in: close the file, then let the next
 * transfer start. Sleeps. Implementation in shell_fs.c. */
void shell_bin_xfer_release_task(uint64_t token);

/* Initialize the console session. Must be called once before any
 * shell_session_current() call. Safe to call multiple times — only
 * the first call has effect. */
void shell_session_init(void);

/* Bind a session to a task so shell_session_current() finds it when
 * that task is running. */
void shell_session_bind(struct task *t, struct shell_session *s);

/* Remove any binding for this task. */
void shell_session_unbind(struct task *t);

/* Return the session bound to the currently running task, or the
 * console session if no binding exists. Lazily initializes the
 * console session so test harnesses that call into shell command
 * dispatch without first calling shell_init() still get a valid
 * session. Never returns NULL. */
struct shell_session *shell_session_current(void);

/* True only when the running task is bound to the console session by
 * shell_session_bind(): the serial console's shell task, and code it calls
 * in that task (a Lua script it runs, `slm.shell_exec`). False for a telnet
 * or SSH session, and for every task without a binding, although
 * shell_session_current() gives such a task the console session: a task
 * started from a network session (`slm.task_create`) has no binding, and
 * must not pass for the console. Commands reserved for the console check
 * this (#1518: adduser, passwd, deluser). */
bool shell_session_on_console(void);

/* The session `t` is bound to by shell_session_bind(), or NULL when it has
 * none (shell_session_current() gives such a task the console session).
 * For code that changes a task's binding and must put back exactly what
 * was there, "none" included (`ktest`, test helpers). */
struct shell_session *shell_session_bound(struct task *t);

/* Puts back a binding read with shell_session_bound(): binds `t` to `was`,
 * or unbinds it when `was` is NULL. Nothing changes when the binding is
 * already `was`; otherwise owner_task follows as in shell_session_bind()
 * and shell_session_unbind(). */
void shell_session_rebind(struct task *t, struct shell_session *was);

#if defined(ENABLE_BOOT_TESTS)
/* Test kernels only: while `s` is set, a task bound to that pool session
 * counts as the serial console for shell_session_on_console(), so a test
 * can run a console-only command with its output captured without touching
 * the live console session. NULL clears it. */
void shell_session_test_set_console_stand_in(struct shell_session *s);
#else
/* Production kernels compile the test files too, but have no stand-in. */
static inline void shell_session_test_set_console_stand_in(struct shell_session *s)
{
    (void)s;
}
#endif

/* True if the calling task runs `s`, not merely falls back to it. Checks the
 * binding's generation too: a killed shell task leaves owner_task pointing at
 * a slot that a later task can reuse. */
bool shell_session_is_mine(const struct shell_session *s);

/* True if the current session has a pending interrupt request that
 * hasn't been cleared yet. Long-running commands should poll this
 * at convenient yield points and bail out early when set. */
bool shell_interrupt_requested(void);

/* Clear the current session's interrupt flag. Call after acting on
 * a detected interrupt so the next one can re-fire. */
void shell_clear_interrupt(void);

#endif /* SHELL_SESSION_H */
