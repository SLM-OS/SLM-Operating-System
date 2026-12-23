#!/bin/bash
# Tests for scripts/test-verdict.sh, `make test`'s QEMU verdict (#1616
# review): QEMU's pass exit code is not a pass without the suite's final
# "[PASS] All test suites passed!" line. A fake QEMU stands in for the real
# one, run the way the Makefile recipe runs it; where qemu-system-x86_64 is
# installed, a real QEMU that cannot start (no ISO) is checked too. Also
# checks that the Makefile's `test` recipe gives both platforms' runs to the
# script with the right pass code, that `make test-task-current-ri` fails when
# its tests did not run (#1629), and the TEST_TIMEOUT defaults (#1628).
# Needs no root, no kernel, no network.
set -u

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
VERDICT=$ROOT/scripts/test-verdict.sh
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
FAILS=0
PASS_LINE='[PASS] All test suites passed!'

check() {   # check <description> <command>...
    local what=$1
    shift
    if "$@"; then
        echo "  PASS: $what"
    else
        echo "  FAIL: $what"
        FAILS=$((FAILS + 1))
    fi
}

# fake_qemu <exit code> <output text>: a stand-in QEMU that prints the text
# (printf %b, so \r\n can be given) and exits with the code.
fake_qemu() {
    printf '#!/bin/bash\nprintf %%b %q\nexit %s\n' "$2" "$1" > "$WORK/qemu"
    chmod +x "$WORK/qemu"
}

# run <pass code>: runs the fake QEMU as the recipe does and gives the verdict
# its exit code. Verdict output in $WORK/verdict, its status in $VRC.
run() {
    "$WORK/qemu" > "$WORK/out" 2>&1
    bash "$VERDICT" $? "$1" "$WORK/out" 120 > "$WORK/verdict" 2>&1
    VRC=$?
}
passed() { [ "$VRC" -eq 0 ] && grep -q '^PASSED - All tests passed' "$WORK/verdict"; }
failed() { [ "$VRC" -ne 0 ] && ! grep -q '^PASSED' "$WORK/verdict"; }
says() { grep -qF "$1" "$WORK/verdict"; }

echo "test-verdict: x86-64 (pass code 1)"
fake_qemu 1 ""
run 1
check "exit 1 with no output fails (QEMU did not start)" failed
check "  and says the all-passed line is missing" says "\"$PASS_LINE\" line: QEMU did not start"
fake_qemu 1 "SeaBIOS\\r\\nBooting from DVD/CD...\\r\\n"
run 1
check "exit 1 without the all-passed line fails" failed
fake_qemu 1 "Tests: 3  Passed: 3  Failed: 0\\r\\n$PASS_LINE\\r\\n"
run 1
check "exit 1 with the all-passed line (CRLF) passes" passed
fake_qemu 1 "  [PASS] All test suites passed! (not the line)\\n"
run 1
check "a line that only contains the text does not pass" failed
fake_qemu 3 "  [FAIL] test_x\\n[FAIL] 1 test(s) failed\\n[FAIL] 1 total failure(s)\\n"
run 1
check "a failing test fails" failed
check "  with the summary make_test_quarantine.sh reads" \
    bash -c "sed -n '/^FAILED - Test failures detected:/,\$p' '$WORK/verdict' | grep -qx '  \\[FAIL\\] test_x'"
fake_qemu 0 "$PASS_LINE\\n"
run 1
check "ARM64's pass code does not pass x86-64" failed
fake_qemu 124 "booting\\n"
run 1
check "a timeout fails" failed
check "  and says TIMEOUT" says "TIMEOUT - Tests did not complete within 120s"
for crash in "KERNEL PANIC:Kernel panic" "PAGE FAULT:Kernel page fault detected"; do
    fake_qemu 3 "${crash%%:*}: x\\n"
    run 1
    check "a ${crash%%:*} fails" failed
    check "  and says so" says "CRASHED - ${crash#*:}"
done

echo "test-verdict: ARM64 (pass code 0)"
fake_qemu 0 ""
run 0
check "exit 0 with no output fails (the guest powered off)" failed
fake_qemu 0 "x [FAIL] y printed by a test\\n$PASS_LINE\\n[INFO] Exiting via semihosting...\\n"
run 0
check "exit 0 with the all-passed line passes" passed
fake_qemu 1 "  [FAIL] test_y\\n[FAIL] 1 total failure(s)\\n"
run 0
check "semihosting exit 1 fails" failed

if command -v qemu-system-x86_64 > /dev/null; then
    echo "test-verdict: a real QEMU that cannot start"
    timeout 30 qemu-system-x86_64 -machine q35 -display none -nodefaults \
        -cdrom "$WORK/missing.iso" > "$WORK/out" 2>&1
    rc=$?
    check "qemu-system-x86_64 with no ISO exits 1, x86-64's pass code (rc=$rc)" [ "$rc" -eq 1 ]
    bash "$VERDICT" "$rc" 1 "$WORK/out" 120 > "$WORK/verdict" 2>&1
    VRC=$?
    check "  and the verdict fails" failed
else
    echo "test-verdict: real QEMU check SKIP: qemu-system-x86_64 not installed"
fi

echo "test-verdict: Makefile wiring"
mk=$ROOT/Makefile
# Whole lines, tab included (#1630): a `|| true` after the verdict or a `-`
# before the recipe line would make a failed run pass.
line_count() { grep -cxF "$1" "$mk"; }   # line_count <whole Makefile line>
tab=$'\t'
check "x86-64 run goes to the verdict with pass code 1" \
    [ "$(line_count "${tab}bash scripts/test-verdict.sh \$\$? 1 \$(TEST_OUTPUT) \$(TEST_TIMEOUT)")" = 1 ]
check "ARM64 run goes to the verdict with pass code 0" \
    [ "$(line_count "${tab}bash scripts/test-verdict.sh \$\$? 0 \$(TEST_OUTPUT) \$(TEST_TIMEOUT)")" = 1 ]
check "make does not ignore either run's exit status" \
    [ "$(grep -xF -A1 "${tab}@\$(QEMU_SLOT); \\" "$mk" | grep -cxF "${tab}\$(QEMU_GUARD) timeout \$(TEST_TIMEOUT) \$(QEMU) \\")" = 2 ]
check "the output goes to the verdict's file, nothing between the two" \
    [ "$(grep -xF -A1 "${tab}${tab}> \$(TEST_OUTPUT) 2>&1; \\" "$mk" | grep -c "^${tab}bash scripts/test-verdict.sh ")" = 2 ]
check "no other PASSED verdict left in the Makefile" \
    bash -c "! grep -q 'PASSED - ' '$mk'"

# make test-task-current-ri (#1629): the real recipe with the fake QEMU.
# MAKE=true stands in for its `$(MAKE) kernel-test` step, so nothing is built.
echo "test-verdict: make test-task-current-ri"
ri() {   # ri <exit code> <output text>: recipe output in $WORK/verdict, status in $VRC
    fake_qemu "$1" "$2"
    rm -rf "$WORK/build"
    mkdir "$WORK/build"
    env -u MAKEFLAGS -u MAKEOVERRIDES -u MFLAGS -u MAKELEVEL -u PLATFORM \
        make -C "$ROOT" --no-print-directory -s test-task-current-ri MAKE=true \
        QEMU="$WORK/qemu" QEMU_GUARD= BUILD_DIR="$WORK/build" > "$WORK/verdict" 2>&1
    VRC=$?
}
ri_line() { echo "[FILTER] $1 test_x: runs=20 passed=$2 failed=$3 ignored=$4 us min=1 avg=1 max=1\\n"; }
ri 0 ""
check "exit 0 with no output fails (the guest powered off)" failed
ri 0 "$(ri_line '[PASS]' 20 0 0)"
check "exit 0 without the all-passed line fails" failed
ri 0 "$(ri_line '[PASS]' 20 0 0)$PASS_LINE\\n"
check "a run whose tests passed passes" passed
check "  and shows the per-test lines" says "[FILTER] [PASS] test_x: runs=20 passed=20"
ri 0 "$(ri_line '[PASS]' 0 0 20)$PASS_LINE\\n"
check "a run whose tests were ignored fails" [ "$VRC" -ne 0 ]
check "  and says so" says "FAILED - ignored"
ri 1 "$(ri_line '[PASS]' 20 0 0)$PASS_LINE\\n"
check "exit 1 fails even with the all-passed line" failed
ri 1 "$(ri_line '[FAIL]' 19 1 0)[FAIL] 1 total failure(s)\\n"
check "a failing test fails" failed

# The hang guard's defaults (#1446, #1628): 240 s on both platforms, 400 s
# with NET_SSHD=ON. x86-64 had 120 s, about 7 s above its suite's run time.
tt() {   # tt <make variable assignments>...: the TEST_TIMEOUT make would use
    # Drop what an outer make passes down (`make test TEST_TIMEOUT=600`, as CI
    # runs it, reaches here through MAKEFLAGS) so only the defaults are seen.
    env -u MAKEFLAGS -u MAKEOVERRIDES -u MFLAGS -u MAKELEVEL \
        -u PLATFORM -u NET_SSHD -u TEST_TIMEOUT \
        make -C "$ROOT" --no-print-directory -s \
        --eval 'tt-print: ; @echo $(TEST_TIMEOUT)' tt-print "$@"
}
check "TEST_TIMEOUT default 240 s on ARM64" [ "$(tt)" = 240 ]
check "TEST_TIMEOUT default 240 s on x86-64 (#1628)" [ "$(tt PLATFORM=X86_64)" = 240 ]
check "TEST_TIMEOUT 400 s with NET_SSHD=ON on x86-64" \
    [ "$(tt PLATFORM=X86_64 NET_SSHD=ON)" = 400 ]

if [ "$FAILS" -ne 0 ]; then
    echo "test-verdict: $FAILS check(s) failed"
    exit 1
fi
echo "test-verdict: all checks passed"
