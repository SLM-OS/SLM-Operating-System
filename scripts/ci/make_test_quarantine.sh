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
# Quarantined tests (one test name per entry, each with the issue that owns
# it; the issue stays open until the test is fixed and removed from here):
#   test_litmus_patterns_pass   #1230  (QEMU TCG: mp_weak_rows=1; ~3 of 20
#                                       locally, failed twice in a row on a
#                                       GitHub runner, so a retry is not enough)
#
# MAKE (default: make) is overridable so scripts/ci/test_make_test_quarantine.sh
# can run this against a fake make.

set -u

QUARANTINE="test_litmus_patterns_pass:1230"
MAKE="${MAKE:-make}"
OUT=test-output.txt

"$MAKE" test "$@" 2>&1 | tee "$OUT"
rc=${PIPESTATUS[0]}
[ "$rc" -eq 0 ] && exit 0

# Test names in the suite's failure summary:
#   FAILED - Test failures detected:
#     [FAIL] <test>
#   [FAIL] <n> test(s) failed
fails=$(tr -d '\r' < "$OUT" | awk '
    /^FAILED - Test failures detected:/ { on = 1; next }
    on && /^  \[FAIL\] / { sub(/^  \[FAIL\] /, ""); print; next }
    on { on = 0 }' | sort -u)

for q in $QUARANTINE; do
    name=${q%%:*}
    issue=${q#*:}
    if [ "$fails" = "$name" ]; then
        echo "::warning title=Quarantined test failed: ${name} (#${issue})::make test failed only in ${name}, quarantined for #${issue}; every other test passed. The job passes; see test-output.txt"
        exit 0
    fi
done
exit "$rc"
