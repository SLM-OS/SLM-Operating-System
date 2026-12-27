#!/usr/bin/env bash
#
# test-sshd-logins.sh — simultaneous SSH logins against sshd on QEMU ARM64
# (#1838).
#
# Boots a NET_SSHD=ON QEMU_VIRT kernel (direct -kernel load, as `make run`
# does) with the guest's port 2222 forwarded to a free port on 127.0.0.1,
# types `adduser` and `sshd start` on the console, and runs
# scripts/sshd-logins.py against it:
#
#   rounds   ROUNDS rounds of 2, 3, 4 logins with the right password at the
#            same moment (4 is SSHD_MAX_SESSIONS). Every login must succeed:
#            the password checks run one after the other.
#   guess    GUESSERS clients keep sending a wrong password, each one's next
#            guess as soon as its last one ended (--guess-pause 0), while
#            logins with the right password run; each must succeed within
#            the bound and within 60 s (sshd-logins.py's header), no guess
#            may get in, and the guesses must have been checked ("Permission
#            denied"), none of them "not checked".
#
# Every right-password login must also reach its prompt within 60 s, sshd's
# own limit for a login; sshd-logins.py fails the run otherwise.
#
# The console must not show a scrypt allocation failure
# ("[PASSWD] wc_scrypt failed") or a password that was not checked.
#
# Usage: scripts/test-sshd-logins.sh <slmos.elf> [rounds] [guessers] [out-dir]
#   rounds    default 51 (17 rounds of each size); 0 skips the rounds
#   guessers  default 3 (SSHD_MAX_SESSIONS - 1); 0 skips the guess part
# Exit status: 0 on a pass, 1 on a failure, 2 when a tool is missing.
#
# A password check at N=2^15 takes 7.8 to 14.5 s under TCG on the development
# host (on the boards: 0.2 to 0.4 s on a Jetson Orin Nano, 0.5 to 0.6 s on a
# Pi 5), so four logins at once need most of sshd's 60 s login
# deadline: the slowest of four took 28.8 to 57.4 s in the recorded runs, and
# a busier host can push one past 60 s, which fails the run (docs/testing.md
# "Simultaneous SSH logins"). The default run takes about an hour. QEMU runs under the systemd-run
# memory/CPU guard `make test` uses (CLAUDE.md "QEMU safeguards") when a
# user systemd session exists.

set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"

# verdict <console log> <sshd-logins.py status> <final `sshd status` status>
# Prints what is wrong on stderr; returns 0 only when nothing is. The final
# `sshd status` is part of the verdict: a server that no longer answers its
# console, or is no longer running, after the logins has failed whatever the
# logins themselves reported.
verdict() {
    local log="$1" bad=0 s
    if [ "$2" -ne 0 ]; then
        echo "test-sshd-logins: sshd-logins.py failed (exit status $2)" >&2
        bad=1
    fi
    if [ "$3" -ne 0 ]; then
        echo "test-sshd-logins: the final \`sshd status\` did not return: the console no longer answers" >&2
        bad=1
    elif ! grep -a -q "^sshd: running port=" "$log" &&
         ! grep -a -q "[^a-z]sshd: running port=" "$log"; then
        echo "test-sshd-logins: no \"sshd: running\" line from the final \`sshd status\`" >&2
        bad=1
    fi
    for s in "[PASSWD] wc_scrypt failed" "password not checked" \
             "pw_not_checked=" "[ERROR]" "PANIC"; do
        if grep -a -q -F -- "$s" "$log"; then
            echo "test-sshd-logins: the console must not show: $s" >&2
            grep -a -c -F -- "$s" "$log" | sed 's/^/test-sshd-logins:   times: /' >&2
            bad=1
        fi
    done
    return "$bad"
}

# --self-test: the verdict against made-up console logs, and
# sshd-logins.py's own self-test. No QEMU, no ssh.
if [ "${1:-}" = "--self-test" ]; then
    t="$(mktemp -d)"
    trap 'rm -rf "$t"' EXIT
    st=0
    expect() {  # expect <pass|fail> <name> <log> <logins rc> <status rc>
        local got=pass
        verdict "$3" "$4" "$5" 2>"$t/err" || got=fail
        if [ "$got" = "$1" ]; then
            echo "  ok  : $2"
        else
            echo "  FAIL: $2 (verdict $got, expected $1)"; cat "$t/err"; st=1
        fi
    }
    printf 'slmos> sshd status\r\nsshd: running port=2222 accepted=9 kex_ok=9 kex_fail=0 active=0\r\nslmos> ' >"$t/good"
    printf 'slmos> ' >"$t/nostatus"
    printf 'slmos> sshd status\r\nsshd: stopped port=0 accepted=9 kex_ok=9 kex_fail=0 active=0\r\nslmos> ' >"$t/stopped"
    { cat "$t/good"; printf '\r\n[PASSWD] wc_scrypt failed (-125)\r\n'; } >"$t/scrypt"
    { cat "$t/good"; printf '\r\n[SSHD] password not checked\r\n'; } >"$t/notchecked"
    printf 'slmos> sshd status\r\nsshd: running port=2222 accepted=9 kex_ok=9 kex_fail=0 active=0 pw_not_checked=1\r\nslmos> ' >"$t/counted"
    { cat "$t/good"; printf '\r\n[ERROR] something\r\n'; } >"$t/error"
    expect pass "logins passed, status read, clean console" "$t/good" 0 0
    expect fail "sshd-logins.py failed" "$t/good" 1 0
    expect fail "the final sshd status did not return" "$t/good" 0 1
    expect fail "the final sshd status printed no status line" "$t/nostatus" 0 0
    expect fail "sshd is stopped at the end" "$t/stopped" 0 0
    expect fail "a scrypt allocation failure on the console" "$t/scrypt" 0 0
    expect fail "a password not checked on the console" "$t/notchecked" 0 0
    expect fail "status counts a password not checked" "$t/counted" 0 0
    expect fail "an [ERROR] line on the console" "$t/error" 0 0
    python3 "$ROOT/scripts/sshd-logins.py" --self-test || st=1
    [ "$st" -eq 0 ] && echo "test-sshd-logins self-test: PASS" || echo "test-sshd-logins self-test: FAIL"
    exit "$st"
fi

ELF="${1:?usage: $0 <slmos.elf> [rounds] [guessers] [out-dir]}"
ROUNDS="${2:-51}"
GUESSERS="${3:-3}"
OUT_DIR="${4:-$ROOT/build/sshd-logins}"
BOOT_TIMEOUT="${BOOT_TIMEOUT:-300}"
RUN_TIMEOUT="${RUN_TIMEOUT:-7200}"
SIZES="${SIZES:-2,3,4}"
[ -f "$ELF" ] || { echo "test-sshd-logins: missing $ELF" >&2; exit 2; }
for t in qemu-system-aarch64 ssh sshpass python3; do
    command -v "$t" >/dev/null || { echo "test-sshd-logins: $t not found" >&2; exit 2; }
done
mkdir -p "$OUT_DIR"
LOG="$OUT_DIR/console.log"
RESULT="$OUT_DIR/logins.txt"
FIFO="$OUT_DIR/console.fifo"

GUARD=()
if command -v systemd-run >/dev/null 2>&1 && systemd-run --user --scope -q true >/dev/null 2>&1; then
    GUARD=(systemd-run --user --scope -q -p MemoryMax=3G -p CPUQuota=200%)
fi

PORT="$(python3 -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])')"
export SSHPASS="logins-$RANDOM-$RANDOM"

: >"$LOG"
rm -f "$FIFO"
mkfifo "$FIFO"
exec 9<>"$FIFO"
${GUARD[@]+"${GUARD[@]}"} timeout "$RUN_TIMEOUT" \
    qemu-system-aarch64 -machine virt -cpu cortex-a76 -smp cores=4 -m 1G \
        -nographic -accel tcg,tb-size=128 -no-reboot \
        -global virtio-mmio.force-legacy=false \
        -device virtio-net-device,netdev=net0 \
        -netdev "user,id=net0,hostfwd=tcp:127.0.0.1:$PORT-:2222" \
        -kernel "$ELF" >"$LOG" 2>&1 <&9 &
QEMU_PID=$!
cleanup() {
    kill "$QEMU_PID" 2>/dev/null || true
    wait "$QEMU_PID" 2>/dev/null || true
    exec 9>&- || true
    rm -f "$FIFO"
    # The password itself is on the console (the adduser line): keep it out
    # of what is left behind, on every way out.
    sed -i "s/$SSHPASS/<password>/g" "$LOG" 2>/dev/null || true
}
trap cleanup EXIT

prompts() { grep -a -c "slmos>" "$LOG" || true; }
wait_for() {  # wait_for <prompt count> <seconds>
    local end=$((SECONDS + $2))
    while kill -0 "$QEMU_PID" 2>/dev/null && [ "$SECONDS" -lt "$end" ]; do
        [ "$(prompts)" -ge "$1" ] && return 0
        sleep 0.5
    done
    return 1
}
type_cmd() {  # type_cmd <command> <seconds>
    local seen
    seen=$(prompts)
    printf '%s\r' "$1" >&9
    wait_for $((seen + 1)) "$2"
}

fail=0
wait_for 1 "$BOOT_TIMEOUT" || { echo "test-sshd-logins: no shell prompt — $LOG" >&2; exit 1; }
type_cmd "adduser tester $SSHPASS" 120 || { echo "test-sshd-logins: adduser did not return" >&2; exit 1; }
type_cmd "sshd start" 60 || { echo "test-sshd-logins: sshd start did not return" >&2; exit 1; }
grep -a -q -F "adduser tester: ok" "$LOG" || { echo "test-sshd-logins: adduser failed — $LOG" >&2; exit 1; }
grep -a -q -F "[SSHD] listening on port 2222" "$LOG" || { echo "test-sshd-logins: sshd is not listening — $LOG" >&2; exit 1; }

args=(127.0.0.1 -p "$PORT" -u tester --sizes "$SIZES")
[ "$ROUNDS" -gt 0 ] && args+=(--rounds "$ROUNDS")
[ "$GUESSERS" -gt 0 ] && args+=(--guessers "$GUESSERS" --timed 5 --guess-pause 0)
set +e
python3 "$ROOT/scripts/sshd-logins.py" "${args[@]}" 2>&1 | tee "$RESULT"
rc=${PIPESTATUS[0]}
set -e

status_rc=0
type_cmd "sshd status" 30 || status_rc=1
sleep 0.3

verdict "$LOG" "$rc" "$status_rc" || fail=1

if [ "$fail" -ne 0 ]; then
    echo "test-sshd-logins: FAIL — console in $LOG, logins in $RESULT" >&2
    exit 1
fi
echo "test-sshd-logins: PASS ($(grep -a -m1 '^logins at the same moment' "$RESULT" || echo 'no rounds'); console in $LOG)"
