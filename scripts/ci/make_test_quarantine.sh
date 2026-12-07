#!/bin/bash
# make_test_quarantine.sh <make test arguments>...
#
# Runs `make test <arguments>` for the gating qemu-test CI job, with the
# output in test-output.txt, and quarantines known flakes: if the run fails
# and the ONLY failing test in the suite's failure summary is a quarantined
# test listed below, the job passes anyway, with a GitHub ::warning line in
# the log and on the run's summary page naming the test and its issue.
#
# Every other test still runs and still gates (a failed test does not stop
# the suite; the summary lists every failure). Any other outcome is returned
# unchanged: a second failing test, a timeout or crash with no failure
# summary, or a quarantined test failing together with another one.
#
# Quarantined tests: QUARANTINE below, space-separated `<test>:<issue>`
# entries; each issue stays open until its test is fixed and removed from
# here. The list is empty. History:
#   test_litmus_patterns_pass   #1230  quarantined by #1428 (QEMU TCG:
#                                       mp_weak_rows > 0 under host load);
#                                       removed when the MP writer hold made
#                                       the MP-progress check independent of
#                                       when the reader vCPU runs
#
# MAKE (default: make) and MAKE_TEST_QUARANTINE (default: QUARANTINE) are
# overridable so scripts/ci/test_make_test_quarantine.sh can run this
# against a fake make and a test list of its own.

set -u

QUARANTINE=""
QUARANTINE="${MAKE_TEST_QUARANTINE-$QUARANTINE}"
MAKE="${MAKE:-make}"
OUT=test-output.txt

"$MAKE" test "$@" 2>&1 | tee "$OUT"
rc=${PIPESTATUS[0]}
[ "$rc" -eq 0 ] && exit 0

# The Makefile's failure summary is "FAILED - Test failures detected:"
# followed by EVERY line of the run that contains "[FAIL]" (grep -F), in
# output order: per-test lines ("  [FAIL] <test>"), each failing suite's
# "[FAIL] <n> test(s) failed", the final "[FAIL] <n> total failure(s)", and
# any other line a test printed with "[FAIL]" in it. Quarantine only the
# exact single-failure shape:
#     [FAIL] <quarantined test>
#   [FAIL] 1 test(s) failed
#   [FAIL] 1 total failure(s)
# Any other [FAIL] line anywhere in the summary means something else failed.
summary=$(tr -d '\r' < "$OUT" | sed -n '/^FAILED - Test failures detected:/,$p' | sed 1d | grep -F '[FAIL]')
shape_ok() {   # shape_ok <test name>
    [ -n "$summary" ] || return 1
    [ "$(printf '%s\n' "$summary" | grep -c -F '[FAIL]')" -eq 3 ] || return 1
    printf '%s\n' "$summary" | grep -qx "  \[FAIL\] $1" || return 1
    printf '%s\n' "$summary" | grep -qx '\[FAIL\] 1 test(s) failed' || return 1
    printf '%s\n' "$summary" | grep -qx '\[FAIL\] 1 total failure(s)' || return 1
}

for q in $QUARANTINE; do
    name=${q%%:*}
    issue=${q#*:}
    if shape_ok "$name"; then
        echo "::warning title=Quarantined test failed: ${name} (#${issue})::make test failed only in ${name}, quarantined for #${issue}; every other test passed. The job passes; see test-output.txt"
        exit 0
    fi
done
exit "$rc"
