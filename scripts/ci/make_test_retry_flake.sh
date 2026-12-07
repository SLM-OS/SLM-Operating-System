#!/bin/bash
# make_test_retry_flake.sh <make test arguments>...
#
# Runs `make test <arguments>` for the gating qemu-test CI job, with the
# output in test-output.txt. If the run fails and the ONLY failing test in
# the suite's failure summary is a known flake listed below, it runs
# `make test` once more and says so in the log (a GitHub ::warning line,
# shown on the run's summary page). The first attempt's output is kept as
# test-output-attempt1.txt.
#
# Any other outcome is returned unchanged: a second failing test, a crash or
# timeout with no failure summary, or the flake failing twice all fail the
# job. The flake stays open in its issue; this only keeps it from failing an
# unrelated PR.
#
# Known flakes (one test name per entry, each with the issue that owns it):
#   test_litmus_patterns_pass   #1230  (QEMU TCG: mp_weak_rows=1 in ~3 of 20)
#
# MAKE (default: make) is overridable so scripts/ci/test_make_test_retry_flake.sh
# can run this against a fake make.

set -u

FLAKES="test_litmus_patterns_pass"
MAKE="${MAKE:-make}"
OUT=test-output.txt

run_once() {
    "$MAKE" test "$@" 2>&1 | tee "$OUT"
    return "${PIPESTATUS[0]}"
}

# Test names in the suite's failure summary:
#   FAILED - Test failures detected:
#     [FAIL] <test>
#   [FAIL] <n> test(s) failed
summary_failures() {
    tr -d '\r' < "$OUT" | awk '
        /^FAILED - Test failures detected:/ { on = 1; next }
        on && /^  \[FAIL\] / { sub(/^  \[FAIL\] /, ""); print; next }
        on { on = 0 }' | sort -u
}

run_once "$@"
rc=$?
[ "$rc" -eq 0 ] && exit 0

fails=$(summary_failures)
flaky=""
for f in $FLAKES; do
    [ "$fails" = "$f" ] && flaky="$f"
done
if [ -z "$flaky" ]; then
    exit "$rc"
fi

echo "::warning title=Known flake ${flaky} (#1230)::make test failed only in ${flaky} (#1230); re-running make test once. First attempt: test-output-attempt1.txt"
cp "$OUT" test-output-attempt1.txt
run_once "$@"
rc=$?
if [ "$rc" -eq 0 ]; then
    echo "::warning title=Known flake ${flaky} (#1230)::make test passed on the retry; ${flaky} failed on the first attempt only"
else
    echo "::error title=make test failed on the retry::make test failed again after a ${flaky} retry; see test-output.txt"
fi
exit "$rc"
