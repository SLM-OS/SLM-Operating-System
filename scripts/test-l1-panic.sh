#!/usr/bin/env bash
#
# test-l1-panic.sh — the kernel panics when an empty kernel level-1 slot is
# filled after the first user process (#1673, ADR 0019 section 3.2,
# kernel/include/vmm.h "closed").
#
# Boots a QEMU ARM64 boot-test kernel built with
# TEST_FILTER=test_late_l1_fill_panics. That test (kernel/tests/
# test_uaccess.c) makes a user process, prints the slot it is about to fill
# and calls vmm_ensure_kernel_l2_table() for it with no test hook set. The
# default suite's test puts a hook in the panic's place, so it cannot tell a
# panic from an error return; this run can.
#
# Expected on the console, in this order:
#   [uaccess] L1-PANIC-TEST: filling empty kernel slot <N> ...
#   KERNEL PANIC, with
#   vmm: kernel level-1 slot <N> filled after the first user process
# and after the panic, for SETTLE seconds: no "L1-PANIC-TEST: RETURNED", no
# [FILTER] result or summary line and no test-suite summary (the test's
# task and the harness run on the CPU that panicked, which halts; the other
# CPUs keep running, so other output may follow). QEMU must still be
# running then: a panic halts, it does not reset or exit.
#
# Usage: scripts/test-l1-panic.sh <slmos.elf> [timeout-seconds] [log]
# Exit status: 0 when the console shows all of it, 1 otherwise, 2 for a
# usage or host problem. QEMU runs under the systemd-run memory/CPU guard
# `make test` uses when a user systemd session exists.

set -euo pipefail

ELF="${1:?usage: $0 <slmos.elf> [timeout] [log]}"
TIMEOUT="${2:-240}"
LOG="${3:-$(dirname "$ELF")/l1-panic.log}"
SETTLE="${L1_PANIC_SETTLE:-5}"
[ -f "$ELF" ] || { echo "test-l1-panic: missing $ELF" >&2; exit 2; }
command -v qemu-system-aarch64 >/dev/null || { echo "qemu-system-aarch64 not found" >&2; exit 2; }
mkdir -p "$(dirname "$LOG")"

GUARD=()
if command -v systemd-run >/dev/null 2>&1 && systemd-run --user --scope -q true >/dev/null 2>&1; then
    GUARD=(systemd-run --user --scope -q -p MemoryMax=3G -p CPUQuota=200%)
fi

: >"$LOG"
${GUARD[@]+"${GUARD[@]}"} timeout "$TIMEOUT" \
    qemu-system-aarch64 -machine virt -cpu cortex-a76 -smp cores=4 -m 1G \
        -nographic -semihosting -accel tcg,tb-size=128 -nic none \
        -kernel "$ELF" >"$LOG" 2>&1 </dev/null &
pid=$!

fail() {
    echo "[FAIL] test-l1-panic: $1 ($LOG)"
    kill "$pid" 2>/dev/null || true
    wait "$pid" 2>/dev/null || true
    exit 1
}

PANIC='vmm: kernel level-1 slot [0-9]+ filled after the first user process'
waited=0
until grep -aqE "$PANIC" "$LOG"; do
    if ! kill -0 "$pid" 2>/dev/null; then
        wait "$pid" 2>/dev/null && rc=0 || rc=$?
        fail "QEMU ended (rc=$rc) without the panic"
    fi
    grep -aq 'L1-PANIC-TEST: RETURNED' "$LOG" && fail "the late fill returned: no panic"
    sleep 1
    waited=$((waited + 1))
    [ "$waited" -lt "$TIMEOUT" ] || fail "no panic within $TIMEOUT s"
done

sleep "$SETTLE"
kill -0 "$pid" 2>/dev/null || fail "QEMU ended after the panic: a panic must halt"
kill "$pid" 2>/dev/null || true
wait "$pid" 2>/dev/null || true

marker_line=$(grep -an 'L1-PANIC-TEST: filling empty kernel slot' "$LOG" | head -1 | cut -d: -f1)
banner_line=$(grep -an 'KERNEL PANIC' "$LOG" | head -1 | cut -d: -f1)
panic_line=$(grep -anE "$PANIC" "$LOG" | head -1 | cut -d: -f1)
[ -n "$marker_line" ] || fail "the test never announced the fill"
[ -n "$banner_line" ] || fail "no KERNEL PANIC banner"
[ "$marker_line" -lt "$panic_line" ] || fail "the panic came before the test's fill"

want_slot=$(sed -n "${marker_line}p" "$LOG" | sed -E 's/.*empty kernel slot ([0-9]+).*/\1/')
got_slot=$(sed -n "${panic_line}p" "$LOG" | sed -E 's/.*level-1 slot ([0-9]+) filled.*/\1/')
[ "$want_slot" = "$got_slot" ] || fail "the panic names slot $got_slot, the test filled slot $want_slot"

after=$(tail -n "+$panic_line" "$LOG")
if printf '%s\n' "$after" | grep -aqE 'L1-PANIC-TEST: RETURNED|\[FILTER\] (\[|Summary)|Test Suite Summary|test_late_l1_fill_panics.*(PASS|FAIL)'; then
    fail "the test or the harness ran on after the panic"
fi

grep -aE 'L1-PANIC-TEST|KERNEL PANIC' "$LOG" || true
grep -aE "$PANIC" "$LOG" | head -1
echo "[PASS] test-l1-panic: slot $got_slot, panic, nothing of the test after it for $SETTLE s ($LOG)"
