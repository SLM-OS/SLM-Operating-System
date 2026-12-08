#!/bin/bash
# Host test for scripts/ci/make_test_quarantine.sh: runs it against a fake
# make that replays a canned `make test` outcome, and checks the exit status,
# the number of runs and the quarantine notice for each case.
# usage: scripts/ci/test_make_test_quarantine.sh   (exit 0 = all cases pass)

set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
SCRIPT="$HERE/make_test_quarantine.sh"
W="$(mktemp -d)"
trap 'rm -rf "$W"' EXIT

# Fake make: prints the suite tail for $W/outcome.
cat > "$W/fake-make" <<'EOF'
#!/bin/bash
W="$(dirname "$0")"
echo "$*" >> "$W/calls"
case "$(cat "$W/outcome")" in
# Shapes follow the Makefile: "FAILED - Test failures detected:" then every
# output line containing "[FAIL]", in output order (per-test lines, each
# failing suite's count line, the total line).
pass)    echo "All test suites passed"; exit 0 ;;
litmus)  printf 'FAILED - Test failures detected:\r\n  [FAIL] test_litmus_patterns_pass\r\n[FAIL] 1 test(s) failed\r\n[FAIL] 1 total failure(s)\r\n'; exit 2 ;;
litmus+same-suite) printf 'FAILED - Test failures detected:\n  [FAIL] test_litmus_patterns_pass\n  [FAIL] test_litmus_rowtime\n[FAIL] 2 test(s) failed\n[FAIL] 2 total failure(s)\n'; exit 2 ;;
litmus-then-later-suite) printf 'FAILED - Test failures detected:\n  [FAIL] test_litmus_patterns_pass\n[FAIL] 1 test(s) failed\n  [FAIL] test_net_restart_each_service_accepts\n[FAIL] 1 test(s) failed\n[FAIL] 2 total failure(s)\n'; exit 2 ;;
earlier-suite-then-litmus) printf 'FAILED - Test failures detected:\n  [FAIL] test_pmm_alloc_basic\n[FAIL] 1 test(s) failed\n  [FAIL] test_litmus_patterns_pass\n[FAIL] 1 test(s) failed\n[FAIL] 2 total failure(s)\n'; exit 2 ;;
litmus+check-line) printf 'FAILED - Test failures detected:\n[INFO] [FAIL] row MP weak rows: 1\n  [FAIL] test_litmus_patterns_pass\n[FAIL] 1 test(s) failed\n[FAIL] 1 total failure(s)\n'; exit 2 ;;
other)   printf 'FAILED - Test failures detected:\n  [FAIL] test_net_restart_each_service_accepts\n[FAIL] 1 test(s) failed\n[FAIL] 1 total failure(s)\n'; exit 2 ;;
prefix)  printf 'FAILED - Test failures detected:\n  [FAIL] test_litmus_patterns_pass_extra\n[FAIL] 1 test(s) failed\n[FAIL] 1 total failure(s)\n'; exit 2 ;;
timeout) echo "  [FAIL] test_litmus_patterns_pass"; echo "qemu: terminating on signal 15"; exit 124 ;;
esac
EOF
chmod +x "$W/fake-make"

fail=0
# case_ <name> <outcome> <expected rc> <expect quarantine notice 0|1>
# With QLIST set, the script runs with QLIST as its quarantine list; with
# QLIST unset, with the script's own (empty) list.
case_() {
    local name=$1 outcome=$2 want_rc=$3 want_note=$4
    rm -f "$W/calls" && echo "$outcome" > "$W/outcome"
    if [ -n "${QLIST+x}" ]; then
        (cd "$W" && MAKE="$W/fake-make" MAKE_TEST_QUARANTINE="$QLIST" bash "$SCRIPT" \
            NET_SSHD=ON TEST_TIMEOUT=600 > "$W/out" 2>&1)
    else
        (cd "$W" && MAKE="$W/fake-make" bash "$SCRIPT" NET_SSHD=ON TEST_TIMEOUT=600 \
            > "$W/out" 2>&1)
    fi
    local rc=$? runs note=0
    runs=$(wc -l < "$W/calls")
    grep -q '^::warning title=Quarantined test failed: test_litmus_patterns_pass (#1230)' "$W/out" && note=1
    if [ "$rc" -ne "$want_rc" ] || [ "$runs" -ne 1 ] || [ "$note" -ne "$want_note" ]; then
        echo "FAIL $name: rc=$rc (want $want_rc) runs=$runs (want 1) notice=$note (want $want_note)"
        fail=1
    elif ! grep -qx 'test NET_SSHD=ON TEST_TIMEOUT=600' "$W/calls"; then
        echo "FAIL $name: make arguments not passed through"; fail=1
    elif [ ! -s "$W/test-output.txt" ]; then
        echo "FAIL $name: test-output.txt not written"; fail=1
    else
        echo "ok   $name"
    fi
    rm -f "$W/test-output.txt"
}

# The script's own list is empty since #1230 was fixed: a litmus failure
# now fails the job like any other test.
unset QLIST
case_ "own list: pass"                     pass                      0   0
case_ "own list: litmus fails the job"     litmus                    2   0
case_ "own list: timeout"                  timeout                 124   0

# The quarantine mechanism itself, with a one-entry list (the test name and
# issue the fake outcomes use).
QLIST="test_litmus_patterns_pass:1230"
case_ "pass"                               pass                      0   0
case_ "listed test only: quarantined"      litmus                    0   1
case_ "litmus plus another in its suite"   litmus+same-suite         2   0
case_ "litmus, then a later suite fails"   litmus-then-later-suite   2   0
case_ "earlier suite fails, then litmus"   earlier-suite-then-litmus 2   0
case_ "litmus plus another [FAIL] line"    litmus+check-line         2   0
case_ "another test only"                  other                     2   0
case_ "similar name is not quarantined"    prefix                    2   0
case_ "timeout, no failure summary"        timeout                 124   0

exit "$fail"
