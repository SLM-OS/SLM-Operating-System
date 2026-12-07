#!/bin/bash
# Host test for scripts/ci/make_test_retry_flake.sh: runs it against a fake
# make that replays canned `make test` outcomes, and checks the exit status,
# the number of runs and the retry notice for each case.
# usage: scripts/ci/test_make_test_retry_flake.sh   (exit 0 = all cases pass)

set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
SCRIPT="$HERE/make_test_retry_flake.sh"
W="$(mktemp -d)"
trap 'rm -rf "$W"' EXIT

# Fake make: each call pops the next outcome from $W/outcomes and prints the
# matching suite tail. Outcomes: pass, litmus, litmus+other, other, timeout.
cat > "$W/fake-make" <<'EOF'
#!/bin/bash
W="$(dirname "$0")"
echo "$*" >> "$W/calls"
o=$(head -1 "$W/outcomes"); sed -i 1d "$W/outcomes"
case "$o" in
pass)    echo "All test suites passed"; exit 0 ;;
litmus)  printf 'FAILED - Test failures detected:\r\n  [FAIL] test_litmus_patterns_pass\r\n[FAIL] 1 test(s) failed\r\n'; exit 2 ;;
litmus+other) printf 'FAILED - Test failures detected:\n  [FAIL] test_litmus_patterns_pass\n  [FAIL] test_net_restart_each_service_accepts\n[FAIL] 2 test(s) failed\n'; exit 2 ;;
other)   printf 'FAILED - Test failures detected:\n  [FAIL] test_net_restart_each_service_accepts\n[FAIL] 1 test(s) failed\n'; exit 2 ;;
timeout) echo "qemu: terminating on signal 15"; exit 124 ;;
esac
EOF
chmod +x "$W/fake-make"

fail=0
# case <name> <expected rc> <expected runs> <expect retry notice 0|1> <outcomes>...
case_() {
    local name=$1 want_rc=$2 want_runs=$3 want_note=$4; shift 4
    rm -f "$W/calls" "$W/out" && printf '%s\n' "$@" > "$W/outcomes"
    (cd "$W" && MAKE="$W/fake-make" bash "$SCRIPT" NET_SSHD=ON TEST_TIMEOUT=600 > "$W/out" 2>&1)
    local rc=$? runs note=0
    runs=$(wc -l < "$W/calls")
    grep -q '^::warning title=Known flake' "$W/out" && note=1
    if [ "$rc" -ne "$want_rc" ] || [ "$runs" -ne "$want_runs" ] || [ "$note" -ne "$want_note" ]; then
        echo "FAIL $name: rc=$rc (want $want_rc) runs=$runs (want $want_runs) notice=$note (want $want_note)"
        fail=1
    else
        echo "ok   $name"
    fi
    if [ "$runs" -ge 1 ] && ! grep -qx 'test NET_SSHD=ON TEST_TIMEOUT=600' "$W/calls"; then
        echo "FAIL $name: make arguments not passed through"; fail=1
    fi
    rm -f "$W/test-output.txt" "$W/test-output-attempt1.txt"
}

case_ "pass first time"            0 1 0 pass
case_ "litmus only, then pass"     0 2 1 litmus pass
case_ "litmus only, twice"         2 2 1 litmus litmus
case_ "litmus plus another test"   2 1 0 litmus+other
case_ "another test only"          2 1 0 other
case_ "timeout, no summary"      124 1 0 timeout
case_ "litmus, then another test"  2 2 1 litmus other

exit "$fail"
