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

if [[ "$fails" != 0 ]]; then
    echo "$fails test(s) failed"
    exit 1
fi
echo "All check-gpu-lock-print tests passed"
