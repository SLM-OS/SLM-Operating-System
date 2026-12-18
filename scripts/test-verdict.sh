#!/bin/bash
# test-verdict.sh <qemu exit code> <pass exit code> <output file> <timeout s>
#
# The verdict of `make test`'s QEMU run, for both platforms (Makefile
# `test` recipe). The pass exit code is 0 on ARM64 (semihosting exit 0)
# and 1 on x86-64 (isa-debug-exit writes 0, QEMU exits (0 << 1) | 1).
#
# The pass exit code alone is not a pass (#1616 review): QEMU exits 1 when
# it cannot start at all (a missing ISO or kernel, a bad option), which is
# x86-64's pass code, and exits 0 when the guest powers off, which is
# ARM64's. A run passes only with the pass exit code AND the harness's
# final line, "[PASS] All test suites passed!" (test_harness_finish in
# kernel/tests/test_harness.c, printed for full and filtered runs).
#
# The failure lines are the ones scripts/ci/make_test_quarantine.sh reads:
# "FAILED - Test failures detected:" followed by every "[FAIL]" line.
# Exit status: 0 pass, 1 anything else.

set -u

if [ $# -ne 4 ]; then
    echo "usage: $0 <qemu exit code> <pass exit code> <output file> <timeout s>" >&2
    exit 2
fi
rc=$1
pass_rc=$2
out=$3
timeout_s=$4
PASS_LINE='[PASS] All test suites passed!'

has() { grep -aF "$1" "$out" > /dev/null 2>&1; }
all_passed() { tr -d '\r' < "$out" 2>/dev/null | grep -aqxF "$PASS_LINE"; }

echo ""
echo "Test Results:"
echo "============="
if [ "$rc" -eq 124 ]; then
    echo "TIMEOUT - Tests did not complete within ${timeout_s}s"
    echo "Last output:"
    tail -20 "$out" 2>/dev/null
    exit 1
elif [ "$rc" -eq "$pass_rc" ] && all_passed; then
    if [ "$pass_rc" -eq 1 ]; then
        echo "PASSED - All tests passed (isa-debug-exit code 1 = success)"
    else
        echo "PASSED - All tests passed (exit code 0)"
    fi
    exit 0
elif has "PAGE FAULT"; then
    echo "CRASHED - Kernel page fault detected"
    grep -aA 20 "PAGE FAULT" "$out" | head -25
    exit 1
elif has "KERNEL PANIC"; then
    echo "CRASHED - Kernel panic"
    grep -aA 20 "KERNEL PANIC" "$out" | head -25
    exit 1
elif has "[FAIL]"; then
    echo "FAILED - Test failures detected:"
    grep -aF "[FAIL]" "$out"
    exit 1
elif [ "$rc" -eq "$pass_rc" ]; then
    echo "FAILED - QEMU exited with the pass code ($rc) but the output has no"
    echo "\"$PASS_LINE\" line: QEMU did not start, or the kernel stopped"
    echo "before the end of the suite. Check $out for details"
    tail -30 "$out" 2>/dev/null
    exit 1
else
    echo "FAILED - Tests failed (exit code $rc)"
    echo "Check $out for details"
    tail -30 "$out" 2>/dev/null
    exit 1
fi
