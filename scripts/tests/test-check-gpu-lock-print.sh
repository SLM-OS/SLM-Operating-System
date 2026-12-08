#!/bin/bash
#
# test-check-gpu-lock-print.sh - Host-only test for scripts/check-gpu-lock-print.py.
#
# Each case writes a small tree (one or more C files) and an allowlist, runs
# the check on the tree and compares the exit status and, optionally, the
# output against a pattern.
set -euo pipefail

CHECK="$(cd "$(dirname "$0")/.." && pwd)/check-gpu-lock-print.py"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
fails=0

# expect <name> <exit status> <grep pattern or "-">
# Files come from $WORK/case (written by the caller); allowlist from
# $WORK/allow (empty unless written).
expect() {
    local name="$1" want="$2" pattern="$3" got=0 output
    output="$(python3 "$CHECK" --allowlist "$WORK/allow" "$WORK/case" 2>&1)" || got=$?
    if [[ "$got" != "$want" ]]; then
        echo "FAIL: $name: exit $got, wanted $want"; echo "$output"
        fails=$((fails + 1))
    elif [[ "$pattern" != "-" ]] && ! grep -qE -- "$pattern" <<<"$output"; then
        echo "FAIL: $name: no match for '$pattern'"; echo "$output"
        fails=$((fails + 1))
    else
        echo "PASS: $name"
    fi
    rm -rf "$WORK/case"; : > "$WORK/allow"
}

file() {  # file <name>; source on stdin
    mkdir -p "$WORK/case"
    cat > "$WORK/case/$1"
}

: > "$WORK/allow"

file a.c <<'C'
static spinlock_t g_gpu_dispatch_lock;
static int quiet(void) { return 0; }
int run(void)
{
    irq_flags_t irq = spin_lock_irqsave(&g_gpu_dispatch_lock);
    int rc = quiet();
    spin_unlock_irqrestore(&g_gpu_dispatch_lock, irq);
    uart_printf("rc=%d\n", rc);
    return rc;
}
C
expect "print after the release passes" 0 -

file a.c <<'C'
int run(void)
{
    irq_flags_t irq = spin_lock_irqsave(&g_gpu_dispatch_lock);
    uart_printf("under the lock\n");
    spin_unlock_irqrestore(&g_gpu_dispatch_lock, irq);
    return 0;
}
C
expect "print inside a lock section fails" 1 "a.c:4: uart_printf in run.*lock section"

file a.c <<'C'
int run(void)
{
    irq_flags_t irq;
    if (!dispatch_lock_acquire(&irq)) return -1;
    int rc = step();
    dispatch_lock_release(irq);
    return rc;
}
C
file b.c <<'C'
static void deeper(int x)
{
    if (x) {
        uart_puts("deep\n");
    }
}
int step(void)
{
    deeper(1);
    return 0;
}
C
expect "print two calls deep in another file fails, with its chain" 1 \
    "b.c:4: uart_puts in deeper, reached under g_gpu_dispatch_lock via run \(lock section, .*a.c:5\) -> step -> deeper"

file a.c <<'C'
int run(int bad)
{
    irq_flags_t irq = dispatch_lock_take();
    if (bad) {
        dispatch_lock_release(irq);
        return -1;
    }
    shell_printf("still held\n");
    dispatch_lock_release(irq);
    return 0;
}
C
expect "early-exit release in a branch doesn't end the section" 1 "shell_printf in run"

file a.c <<'C'
static int run_try(void)
{
    irq_flags_t irq = irq_save();
    if (!spin_trylock(&g_gpu_dispatch_lock)) {
        irq_restore(irq);
        return -1;
    }
    uart_putc('x');
    spin_unlock(&g_gpu_dispatch_lock);
    irq_restore(irq);
    return 0;
}
C
expect "try-lock section counts" 1 "uart_putc in run_try"

file a.c <<'C'
static int verb_locked_cb(void *arg)
{
    helper();
    return 0;
}
static void helper(void) { uart_printf_unlocked("x"); }
C
expect "print reached from a *_locked_cb fails" 1 "uart_printf_unlocked in helper.*verb_locked_cb \(\*_locked_cb\)"

file a.c <<'C'
static int publish(void *arg)
{
    uart_vprintf("x", 0);
    return 0;
}
int go(void) { return slm_gpu_call_locked(publish, 0); }
C
expect "print in a slm_gpu_call_locked callback with any name fails" 1 \
    "uart_vprintf in publish.*slm_gpu_call_locked callback"

file a.c <<'C'
#define LOG(fmt, ...) \
    uart_printf("[x] " fmt "\n", ##__VA_ARGS__)
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    LOG("hi");
    dispatch_lock_release(irq);
    return 0;
}
C
expect "print through a function-like macro fails" 1 "a.c:2: uart_printf in LOG"

file a.c <<'C'
static void log_it(void) { }
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    log_it();
    dispatch_lock_release(irq);
    return 0;
}
C
file b.c <<'C'
static void log_it(void) { uart_puts("other file's static\n"); }
C
expect "a static in the caller's file shadows another file's static" 0 -

file a.c <<'C'
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    log_it();
    dispatch_lock_release(irq);
    return 0;
}
C
file b.c <<'C'
static void log_it(void) { uart_puts("b\n"); }
C
file c.c <<'C'
void log_it(void) { uart_puts("c\n"); }
C
expect "a call resolves to non-static definitions only, across files" 1 "c.c:1: uart_puts in log_it"

file a.c <<'C'
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    /* uart_printf("commented out"); */
    shell_puts_hint("uart_puts(in a string)");   // uart_putc('x');
    dispatch_lock_release(irq);
    return 0;
}
C
expect "comments and strings don't count" 0 -

file a.c <<'C'
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    if (broken) panic("dispatch state corrupt");
    dispatch_lock_release(irq);
    return 0;
}
void panic(const char *m) { uart_puts(m); }
C
expect "panic is a crash report, not followed" 0 -

file a.c <<'C'
int run(struct shell_io *io)
{
    irq_flags_t irq = dispatch_lock_take();
    io->write(io, "x", 1);
    dispatch_lock_release(irq);
    return 0;
}
C
expect "known blind spot: a call through a function pointer is not seen" 0 -

file a.c <<'C'
void unrelated(void) { uart_puts("never under the lock\n"); }
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    dispatch_lock_release(irq);
    return 0;
}
C
expect "print in a function the lock never reaches passes" 0 -

file a.c <<'C'
#include "helpers.h"
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    int v = is_ready(1);
    dispatch_lock_release(irq);
    return v;
}
C
file helpers.h <<'C'
static inline int is_ready(int x)
{
    if (!x) {
        uart_puts("not ready\n");
    }
    return x;
}
C
expect "print in a static inline header function called under the lock fails" 1 \
    "helpers.h:4: uart_puts in is_ready"

file a.c <<'C'
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    int v = is_ready(1);
    dispatch_lock_release(irq);
    return v;
}
C
file helpers.h <<'C'
static inline int is_ready(int x) { noisy(); return x; }
C
file noisy.c <<'C'
void noisy(void) { uart_printf("reached through a header inline\n"); }
C
expect "print reached only through a static inline header function fails" 1 \
    "noisy.c:1: uart_printf in noisy, .* -> is_ready -> noisy"

file a.c <<'C'
void finished(void)
{
    irq_flags_t irq = spin_lock_irqsave(
        &g_gpu_dispatch_lock);
    uart_puts("split acquire\n");
    spin_unlock_irqrestore(
        &g_gpu_dispatch_lock, irq);
    uart_puts("after the split release\n");
}
C
expect "acquire and release split over lines are matched, line numbers kept" 1 \
    "a.c:5: uart_puts in finished.*lock section"
file a.c <<'C'
void finished(void)
{
    irq_flags_t irq = spin_lock_irqsave(
        &g_gpu_dispatch_lock);
    spin_unlock_irqrestore(
        &g_gpu_dispatch_lock, irq);
    uart_puts("after the split release\n");
}
C
expect "print after a release split over lines passes" 0 -

file a.c <<'C'
static int my_probe(void *a) { (void)a; uart_puts("probe\n"); return 0; }
static void my_verb(void) { (void)slm_gpu_call_locked(
        my_probe, NULL); }
C
expect "slm_gpu_call_locked callback on the next line is a root" 1 \
    "uart_puts in my_probe.*slm_gpu_call_locked callback"

file a.c <<'C'
static spinlock_t g_gpu_dispatch_lock;
static irq_flags_t my_lock(void) { return spin_lock_irqsave(&g_gpu_dispatch_lock); }
static void my_unlock(irq_flags_t f) { spin_unlock_irqrestore(&g_gpu_dispatch_lock, f); }
void finished(void)
{
    irq_flags_t irq = my_lock();
    uart_puts("under a wrapper\n");
    my_unlock(irq);
    uart_puts("after the wrapper release\n");
}
C
expect "a new take/release wrapper of the lock is found and opens a section" 1 \
    "a.c:7: uart_puts in finished.*lock section"
file a.c <<'C'
static spinlock_t g_gpu_dispatch_lock;
static irq_flags_t my_lock(void) { return spin_lock_irqsave(&g_gpu_dispatch_lock); }
static void my_unlock(irq_flags_t f) { spin_unlock_irqrestore(&g_gpu_dispatch_lock, f); }
void finished(void)
{
    irq_flags_t irq = my_lock();
    my_unlock(irq);
    uart_puts("after the wrapper release\n");
}
C
expect "print after a wrapper release passes" 0 -

file a.c <<'C'
int stage(void)
{
    irq_flags_t irq = dispatch_lock_take();
    int rc = pool_stage();
    dispatch_lock_release(irq);
    return rc;
}
C
file oplib_weights_pool.c <<'C'
int pool_stage(void) { uart_printf("staging\n"); return 0; }
C
expect "a hand-written file with 'weights' in its name is read" 1 "uart_printf in pool_stage"

file a.c <<'C'
int stage(void)
{
    irq_flags_t irq = dispatch_lock_take();
    int rc = table_lookup();
    dispatch_lock_release(irq);
    return rc;
}
C
file ai_weights_mlp.c <<'C'
int table_lookup(void) { uart_printf("generated table, not read\n"); return 0; }
C
expect "the generated ai_weights_{mlp,mlp_real,ppo}.c tables are not read (stated)" 0 -

file a.c <<'C'
void finished(struct shell_io *io)
{
    irq_flags_t irq = dispatch_lock_take();
    shell_io_printf(io, "x\n");
    dispatch_lock_release(irq);
}
C
expect "shell_io_printf is a print call itself" 1 "shell_io_printf in finished"

# Round 3 (#1365 L4): release helpers, attribute heads, macro helpers,
# slm_gpu_call_locked argument forms, header context, extern "C".

file a.c <<'C'
static spinlock_t g_gpu_dispatch_lock;
static void dispatch_lock_release(irq_flags_t irq)
{
    uart_puts("still held\n");
    spin_unlock_irqrestore(&g_gpu_dispatch_lock, irq);
    uart_puts("released\n");
}
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    dispatch_lock_release(irq);
    return 0;
}
C
expect "print in the release helper before its unlock fails (only that one)" 1 \
    "dispatch_lock_release: 1 print call\(s\)"

file a.c <<'C'
static spinlock_t g_gpu_dispatch_lock;
static bool releasing(void) { uart_printf("note\n"); return false; }
static void dispatch_lock_release(irq_flags_t irq)
{
    bool r = releasing();
    spin_unlock_irqrestore(&g_gpu_dispatch_lock, irq);
    (void)r;
}
C
expect "print in a callee of the release helper, before the unlock, fails" 1 \
    "uart_printf in releasing, reached under g_gpu_dispatch_lock via dispatch_lock_release \(lock section"

file a.c <<'C'
static void done(irq_flags_t f)
{
    uart_puts("bye\n");
    dispatch_lock_release(f);
}
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    done(irq);
    uart_puts("after\n");
    return 0;
}
C
expect "a new release wrapper is scanned with the lock held on entry" 1 \
    "a.c:3: uart_puts in done, reached under g_gpu_dispatch_lock via done \(lock section"

file a.c <<'C'
static void __attribute__((noinline)) noisy(void)
{
    uart_puts("x\n");
}
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    noisy();
    dispatch_lock_release(irq);
    return 0;
}
C
expect "a definition with __attribute__((..)) before its name is parsed" 1 \
    "a.c:3: uart_puts in noisy"

file a.c <<'C'
#define MY_LOCK() spin_lock_irqsave(&g_gpu_dispatch_lock)
#define MY_UNLOCK(f) spin_unlock_irqrestore(&g_gpu_dispatch_lock, (f))
int run(void)
{
    irq_flags_t irq = MY_LOCK();
    uart_puts("held\n");
    MY_UNLOCK(irq);
    uart_puts("free\n");
    return 0;
}
C
expect "a lock taken and dropped through function-like macros opens a section" 1 \
    "run: 1 print call"

file a.c <<'C'
static int probe(void *a) { (void)a; uart_puts("x\n"); return 0; }
int verb(void) { return slm_gpu_call_locked(&probe, NULL); }
C
expect "slm_gpu_call_locked(&fn, ..) roots fn" 1 "uart_puts in probe.*slm_gpu_call_locked callback"

file a.c <<'C'
static int probe(void *a) { (void)a; uart_puts("x\n"); return 0; }
int verb(void) { return slm_gpu_call_locked((int (*)(void *))probe, NULL); }
C
expect "slm_gpu_call_locked((cast)fn, ..) roots fn" 1 "uart_puts in probe.*slm_gpu_call_locked callback"

file a.c <<'C'
int slm_gpu_call_locked(int (*fn)(void *), void *arg);
static int fn(void *a) { (void)a; uart_puts("x\n"); return 0; }
int other(void) { return fn(NULL); }
C
expect "a slm_gpu_call_locked declaration roots nothing" 0 -

file trace.h <<'C'
#define TRACE(x) trace_impl(x)
C
file a.c <<'C'
static void trace_impl(int x) { (void)x; uart_puts("x\n"); }
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    TRACE(1);
    dispatch_lock_release(irq);
    return 0;
}
C
expect "a header macro's call resolves to a static of the including .c" 1 \
    "uart_puts in trace_impl.*TRACE -> trace_impl"

file h.h <<'C'
#ifdef __cplusplus
extern "C" {
#endif
static inline int next(int v)
{
    uart_printf("x\n");
    return v + 1;
}
#ifdef __cplusplus
}
#endif
C
file a.c <<'C'
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    int v = next(1);
    dispatch_lock_release(irq);
    return v;
}
C
expect "a header inline inside extern \"C\" { } is parsed" 1 "h.h:6: uart_printf in next"

file a.c <<'C'
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    dispatch_lock_release((uart_puts("x\n"), irq));
    return 0;
}
C
expect "a print in the release call's own arguments fails" 1 "a.c:4: uart_puts in run"

file a.c <<'C'
#define LOG uart_printf
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    LOG("x\n");
    dispatch_lock_release(irq);
    return 0;
}
C
expect "an object-like alias of a print name is followed" 1 "uart_printf in LOG"

file a.c <<'C'
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    printf("x\n");
    dispatch_lock_release(irq);
    return 0;
}
C
expect "printf (Lua stubs) is a print call itself" 1 "a.c:4: printf in run"

file a.c <<'C'
#define SET(r, v) \
    do { /* write, \
            then read back */ \
        wr((r), (v)); \
    } while (0)
static void noisy(void) { uart_puts("x\n"); }
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    noisy();
    dispatch_lock_release(irq);
    SET(1, 2);
    return 0;
}
C
expect "a backslash inside a comment in a #define doesn't hide later code" 1 "a.c:6: uart_puts in noisy"

file a.c <<'C'
static spinlock_t g_gpu_dispatch_lock;
static bool maybe_take(irq_flags_t *out)
{
    irq_flags_t f = spin_lock_irqsave(&g_gpu_dispatch_lock);
    if (ready()) {
        *out = f;
        return true;
    }
    spin_unlock_irqrestore(&g_gpu_dispatch_lock, f);
    return false;
}
int run(void)
{
    irq_flags_t irq;
    if (!maybe_take(&irq)) return -1;
    uart_puts("x\n");
    dispatch_lock_release(irq);
    return 0;
}
C
expect "an acquire helper held on some paths only: its caller becomes a release helper" 1 "a.c:16: uart_puts in run"

# Round 4 (#1365 L4): goto error paths, the report under the lock, head
# names, parenthesised lock, brace-less early exits.

file a.c <<'C'
void finished(int bad)
{
    irq_flags_t irq = dispatch_lock_take();
    if (bad) goto fail;
    dispatch_lock_release(irq);
    return;
fail:
    uart_puts("error path\n");
    dispatch_lock_release(irq);
}
C
expect "a print on a goto error path after a same-depth release fails" 1 \
    "a.c:8: uart_puts in finished.*lock section"

file a.c <<'C'
static spinlock_t g_gpu_dispatch_lock;
void finished(int bad)
{
    irq_flags_t irq = spin_lock_irqsave(&g_gpu_dispatch_lock);
    if (bad) goto fail;
    spin_unlock_irqrestore(&g_gpu_dispatch_lock, irq);
    return;
fail:
    uart_puts("error path\n");
    spin_unlock_irqrestore(&g_gpu_dispatch_lock, irq);
}
C
expect "the same goto error path with the raw spinlock calls fails" 1 "a.c:9: uart_puts in finished"

file a.c <<'C'
static void say(void) { uart_puts("error path\n"); }
void finished(int bad)
{
    irq_flags_t irq = dispatch_lock_take();
    if (bad) goto fail;
    dispatch_lock_release(irq);
    return;
fail:
    say();
    dispatch_lock_release(irq);
}
C
expect "a callee reached only from the goto label code fails" 1 \
    "uart_puts in say, reached under g_gpu_dispatch_lock via finished \(lock section"

file a.c <<'C'
void finished(int bad)
{
    irq_flags_t irq = dispatch_lock_take();
    if (bad) goto fail;
    dispatch_lock_release(irq);
    return;
fail:
    dispatch_lock_release(irq);
}
int run(void)
{
    finished(0);
    uart_puts("not under the lock\n");
    return 0;
}
C
expect "a function with a goto error path is not a release helper" 0 -

file a.c <<'C'
void two_sections(void)
{
    irq_flags_t irq = dispatch_lock_take();
    dispatch_lock_release(irq);
    uart_puts("between\n");
    irq = dispatch_lock_take();
    dispatch_lock_release(irq);
    uart_puts("after\n");
}
C
expect "prints between two real sections and after the last one pass" 0 -

file a.c <<'C'
void finished(int x)
{
    irq_flags_t irq = dispatch_lock_take();
    if (x)
        dispatch_lock_release(irq);
    else {
        uart_puts("else arm\n");
        dispatch_lock_release(irq);
    }
}
C
expect "a print in the else arm after a brace-less releasing if arm fails" 1 "a.c:7: uart_puts in finished"

file a.c <<'C'
void finished(int x)
{
    irq_flags_t irq = dispatch_lock_take();
    if (x) return dispatch_lock_release(irq);
    uart_puts("still held\n");
    dispatch_lock_release(irq);
}
C
expect "a brace-less 'if (x) return release()' is an early exit" 1 "a.c:5: uart_puts in finished"

file a.c <<'C'
static spinlock_t g_gpu_dispatch_lock;
void finished(void)
{
    irq_flags_t irq = spin_lock_irqsave(&(g_gpu_dispatch_lock));
    uart_puts("held\n");
    spin_unlock_irqrestore(&(g_gpu_dispatch_lock), irq);
}
C
expect "the lock in extra parentheses is matched" 1 "a.c:5: uart_puts in finished"

file a.c <<'C'
static spinlock_t g_gpu_dispatch_lock;
void lockdep_gpu_uart_report(const void *r) { (void)r; uart_printf("LOCKDEP: ...\n"); }
static void dispatch_lock_release(irq_flags_t irq)
{
    int rep = 0;
    lockdep_gpu_uart_report(&rep);
    spin_unlock_irqrestore(&g_gpu_dispatch_lock, irq);
}
C
expect "the LOCKDEP report called before the unlock fails" 1 \
    "uart_printf in lockdep_gpu_uart_report, reached under g_gpu_dispatch_lock via dispatch_lock_release"

file a.c <<'C'
static spinlock_t g_gpu_dispatch_lock;
void lockdep_gpu_uart_report(const void *r) { (void)r; uart_printf("LOCKDEP: ...\n"); }
static void dispatch_lock_release(irq_flags_t irq)
{
    int rep = 0;
    spin_unlock_irqrestore(&g_gpu_dispatch_lock, irq);
    lockdep_gpu_uart_report(&rep);
}
C
expect "the LOCKDEP report called after the unlock passes" 0 -

file a.c <<'C'
#define TAG(x)
#define SECTION(s)
TAG(gpu)
static void tagged(void) { uart_puts("x\n"); }
static SECTION(".text.hot") void placed(void) { uart_puts("y\n"); }
static int (*pick(void))(void *) { uart_puts("z\n"); return 0; }
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    tagged();
    placed();
    (void)pick();
    dispatch_lock_release(irq);
    return 0;
}
C
expect "head names: after a macro call, a macro in the head, a function-pointer return" 1 \
    "a.c:4: uart_puts in tagged"
file a.c <<'C'
#define SECTION(s)
static SECTION(".text.hot") void placed(void) { uart_puts("y\n"); }
static int (*pick(void))(void *) { uart_puts("z\n"); return 0; }
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    placed();
    (void)pick();
    dispatch_lock_release(irq);
    return 0;
}
C
expect "head names: a macro in the head and a function-pointer return" 1 \
    "placed: 1 print call"
file a.c <<'C'
static int (*pick(void))(void *) { uart_puts("z\n"); return 0; }
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    (void)pick();
    dispatch_lock_release(irq);
    return 0;
}
C
expect "head names: a function returning a function pointer" 1 "a.c:1: uart_puts in pick"

file a.c <<'C'
static void relax(irq_flags_t *f) { uart_puts("x\n"); dispatch_lock_release(*f); *f = dispatch_lock_take(); }
void fin(void)
{
    irq_flags_t irq = dispatch_lock_take();
    relax(&irq);
    dispatch_lock_release(irq);
}
C
expect "a drop-and-retake helper's print before the drop fails" 1 "a.c:1: uart_puts in relax"

file a.c <<'C'
void finished(int x)
{
    irq_flags_t irq = dispatch_lock_take();
    if (x)
        dispatch_lock_release(irq);
    uart_puts("held when !x\n");
}
C
expect "known blind spot: a brace-less release arm on its own line with no later release" 0 -

# Stated blind spots (see "What it can't see"): pinned so a change shows.

file a.c <<'C'
int run(void)
{
    spinlock_t *l = &g_gpu_dispatch_lock;
    irq_flags_t irq = spin_lock_irqsave(l);
    uart_puts("x\n");
    spin_unlock_irqrestore(l, irq);
    return 0;
}
C
expect "known blind spot: the lock through a pointer is not seen" 0 -

file a.c <<'C'
#define SAY uart_puts("x\n")
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    SAY;
    dispatch_lock_release(irq);
    return 0;
}
C
expect "known blind spot: an object-like macro expanding to a print" 0 -

file a.c <<'C'
#define OUT(kind, s) uart_##kind(s)
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    OUT(puts, "x\n");
    dispatch_lock_release(irq);
    return 0;
}
C
expect "known blind spot: a print name built by token pasting" 0 -

file a.c <<'C'
#define WITH_LOCK(stmt) do { irq_flags_t f_ = dispatch_lock_take(); stmt; \
    dispatch_lock_release(f_); } while (0)
int run(void)
{
    WITH_LOCK(uart_puts("x\n"));
    return 0;
}
C
expect "known blind spot: the statement argument of a take-and-drop macro" 0 -

file a.c <<'C'
static int probe(void *a) { (void)a; uart_puts("x\n"); return 0; }
static int call(int (*fn)(void *), void *a) { return slm_gpu_call_locked(fn, a); }
int verb(void) { return call(probe, NULL); }
C
expect "known blind spot: a callback passed through a wrapper of slm_gpu_call_locked" 0 -

file a.c <<'C'
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    uart_puts
        ("x\n");
    dispatch_lock_release(irq);
    return 0;
}
C
expect "known blind spot: a call whose name and ( are on different lines" 0 -

file a.c <<'C'
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    lib_helper();
    dispatch_lock_release(irq);
    return 0;
}
C
mkdir -p "$WORK/case/lib"
cat > "$WORK/case/lib/third_party.c" <<'C'
void lib_helper(void) { uart_puts("x\n"); }
C
expect "known blind spot: kernel/lib/ is not read" 0 -

file a.c <<'C'
/* Caller holds g_gpu_dispatch_lock. */
void step_held(void) { uart_puts("x\n"); }
C
expect "known blind spot: a 'caller holds the lock' function no section reaches" 0 -

file a.c <<'C'
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    if (0) {
        uart_puts("never\n");
    }
    dispatch_lock_release(irq);
    return 0;
}
C
expect "known false positive: a dead branch under the lock counts" 1 "a.c:5: uart_puts in run"

file a.c <<'C'
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    {
        dispatch_lock_release(irq);
    }
    uart_puts("x\n");
    return 0;
}
C
expect "known false positive: a release in a nested block doesn't end the section" 1 "a.c:7: uart_puts in run"

file a.c <<'C'
#if 0
static void off(void) { uart_puts("x\n"); }
#endif
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    off();
    dispatch_lock_release(irq);
    return 0;
}
C
expect "known false positive: code in a compiled-out #if branch counts" 1 "uart_puts in off"

file a.c <<'C'
void finished(int bad)
{
    irq_flags_t irq = dispatch_lock_take();
    if (bad) goto fail;
out:
    dispatch_lock_release(irq);
    return;
fail:
    uart_puts("error path\n");
    goto out;
}
C
expect "known blind spot: a backward goto to the unlock" 0 -

file a.c <<'C'
void finished(int bad)
{
    irq_flags_t irq = dispatch_lock_take();
    if (bad) goto out_unlock;
    dispatch_lock_release(irq);
    uart_puts("done\n");
    return;
out_unlock:
    dispatch_lock_release(irq);
}
C
expect "known false positive: a print after the success unlock, with an error label's unlock below" 1 \
    "a.c:6: uart_puts in finished"

# Allowlist behaviour.
two_prints() {
    file a.c <<'C'
static void diag(void)
{
    uart_puts("one\n");
    uart_puts("two\n");
}
int run(void)
{
    irq_flags_t irq = dispatch_lock_take();
    diag();
    dispatch_lock_release(irq);
    return 0;
}
C
}
two_prints; echo "diag 2 failure diagnostics, #1140" > "$WORK/allow"
expect "allowlisted function with its exact count passes" 0 -
two_prints; echo "diag 1 failure diagnostics, #1140" > "$WORK/allow"
expect "one print more than allowlisted fails" 1 "diag: 2 print call\(s\) reachable.*allowlist has 1"
two_prints; echo "diag 3 failure diagnostics, #1140" > "$WORK/allow"
expect "allowlist count too high fails" 1 "diag: allowlist has 3, only 2 reachable now; lower the entry"
two_prints; printf 'diag 2 #1140\nghost 1 gone, #1140\n' > "$WORK/allow"
expect "allowlist entry with nothing reachable fails" 1 "ghost: allowlisted \(1\) but no print call"
two_prints; echo "diag 2 no issue named" > "$WORK/allow"
expect "allowlist entry without an issue is a usage error" 2 "names no issue"

# #1458: putc() is a print call, and a member call out->putc() is not a call
# of the global putc.
file a.c <<'C'
int putc(int c, void *f) { return fputc(c, f); }
int run(void)
{
    irq_flags_t irq = spin_lock_irqsave(&g_gpu_dispatch_lock);
    putc('x', 0);
    spin_unlock_irqrestore(&g_gpu_dispatch_lock, irq);
    return 0;
}
C
expect "putc() under the lock fails" 1 "putc"

file a.c <<'C'
int putc(int c, void *f) { return fputc(c, f); }
struct out { void (*putc)(struct out *o, char c); };
static void emit(struct out *o) { o->putc(o, 'x'); o -> putc(o, 'y'); }
int run(struct out *o)
{
    irq_flags_t irq = spin_lock_irqsave(&g_gpu_dispatch_lock);
    emit(o);
    spin_unlock_irqrestore(&g_gpu_dispatch_lock, irq);
    return 0;
}
C
expect "member call o->putc() is not the global putc (function-pointer blind spot)" 0 -

if [[ "$fails" != 0 ]]; then
    echo "$fails test(s) failed"
    exit 1
fi
echo "All check-gpu-lock-print tests passed"
