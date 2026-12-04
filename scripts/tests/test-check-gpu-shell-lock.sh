#!/bin/bash
#
# test-check-gpu-shell-lock.sh - Host-only test for scripts/check-gpu-shell-lock.py.
set -euo pipefail

CHECK="$(cd "$(dirname "$0")/.." && pwd)/check-gpu-shell-lock.py"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
fails=0

expect() {  # expect <name> <exit status> <grep pattern or "-">; source on stdin
    local name="$1" want="$2" pattern="$3" got=0 output
    cat > "$WORK/shell.c"
    output="$(python3 "$CHECK" "$WORK/shell.c" 2>&1)" || got=$?
    if [[ "$got" != "$want" ]]; then
        echo "FAIL: $name: exit $got, wanted $want"; echo "$output"
        fails=$((fails + 1))
    elif [[ "$pattern" != "-" ]] && ! grep -qE "$pattern" <<<"$output"; then
        echo "FAIL: $name: no match for '$pattern'"; echo "$output"
        fails=$((fails + 1))
    else
        echo "PASS: $name"
    fi
}

expect "call inside a locked callback passes" 0 - <<'C'
static int run_locked_cb(void *arg)
{
    return slm_oplib_dispatch(arg, 0, 0, 0);
}
int verb(void)
{
    return slm_gpu_call_locked(run_locked_cb, 0);
}
C

for fn in slm_oplib_dispatch slm_oplib_prepare_dispatch ga10b_bringup_launch_kernel \
          ga10b_bringup_read_pipeline_output ga10b_bringup_smoke_test \
          ga10b_bringup_smoke_test_compute ga10b_submit_and_poll \
          ga10b_dispatch_v7_pipeline_inline ga10b_bringup_set_input \
          ga10b_bringup_set_input_fill; do
    expect "direct call to $fn fails" 1 "$fn called from verb" <<C
int verb(void)
{
    return $fn(0);
}
C
done

expect "callback never passed to the lock fails" 1 "run_locked_cb isn't run" <<'C'
static int run_locked_cb(void *arg)
{
    return slm_oplib_dispatch(arg, 0, 0, 0);
}
int verb(void)
{
    return run_locked_cb(0);
}
C

expect "callback that isn't static int is still checked" 1 "run_locked_cb isn't run" <<'C'
int run_locked_cb(void *arg)
{
    return slm_oplib_dispatch(arg, 0, 0, 0);
}
C

expect "call in a helper that merely looks locked fails" 1 "called from run_locked" <<'C'
static int run_locked(void *arg)
{
    return ga10b_submit_and_poll(arg, 0, 0, 0);
}
C

expect "function returning a struct pointer ends the callback" 1 "called from verb" <<'C'
static int run_locked_cb(void *arg)
{
    return slm_gpu_call_locked(run_locked_cb, arg);
}
struct foo *verb(void)
{
    ga10b_submit_and_poll(0, 0, 0, 0);
    return 0;
}
C

expect "function with its name alone at column 0 ends the callback" 1 "called from verb" <<'C'
static int run_locked_cb(void *arg)
{
    return slm_gpu_call_locked(run_locked_cb, arg);
}
int
verb(void)
{
    return ga10b_submit_and_poll(0, 0, 0, 0);
}
C

expect "struct definition after a callback isn't a function" 0 - <<'C'
static int run_locked_cb(void *arg)
{
    return slm_oplib_dispatch(arg, 0, 0, 0);
}
struct run {
    int x;
};
int verb(void)
{
    return slm_gpu_call_locked(run_locked_cb, 0);
}
C

expect "direct call to a callback also run by the lock fails" 1 "run_locked_cb called directly" <<'C'
static int run_locked_cb(void *arg)
{
    return slm_oplib_dispatch(arg, 0, 0, 0);
}
int verb(void)
{
    (void)slm_gpu_call_locked(run_locked_cb, 0);
    return run_locked_cb(0);
}
C

for fn in shell_printf shell_puts uart_printf uart_puts; do
    expect "$fn inside a callback fails" 1 "run_locked_cb calls $fn" <<C
static int run_locked_cb(void *arg)
{
    $fn("x");
    return 0;
}
int verb(void)
{
    return slm_gpu_call_locked(run_locked_cb, 0);
}
C
done

expect "printing after the lock passes" 0 - <<'C'
static int run_locked_cb(void *arg)
{
    return slm_oplib_dispatch(arg, 0, 0, 0);
}
int verb(void)
{
    int rc = slm_gpu_call_locked(run_locked_cb, 0);
    shell_printf("rc=%d", rc);
    return rc;
}
C

expect "comments and strings don't count" 0 - <<'C'
/* slm_oplib_dispatch(b) used to be called here */
int verb(void)
{
    shell_puts("slm_oplib_dispatch(b) failed\r\n"); // ga10b_submit_and_poll(b)
    return 0;
}
C

if [[ "$fails" != 0 ]]; then
    echo "$fails test(s) failed"
    exit 1
fi
echo "All check-gpu-shell-lock tests passed"
