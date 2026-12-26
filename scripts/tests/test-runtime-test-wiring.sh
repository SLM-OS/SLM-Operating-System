#!/usr/bin/env bash
# test-runtime-test-wiring.sh — dry-run checks that `make test` runs
# `make runtime-test` (#1365 L5) where it should, that every host
# `cargo test` it runs uses its own target dir instead of runtime/target,
# and that it runs the cheap host unit tests (test-ga10b-bringup and the
# #1470 group), each C one built under $(BUILD_DIR)/host-tools.
#
# Nothing is built: the checks read make's database (`make -pq`) and
# dry-run recipes (`make -n runtime-test`). Run from the repository root
# (`make check-runtime-test-wiring` does). Prints one [PASS]/[FAIL] line
# per check and exits non-zero if any check fails.
set -u

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# Run under a make that was given variables (CI runs
# `make test NET_SSHD=ON RUNTIME_TEST=OFF`), this script inherits them through
# MAKEFLAGS and the environment, and every make below would see them: start
# each one clean so only the arguments a check passes count.
MK=(env -u MAKEFLAGS -u MFLAGS -u MAKELEVEL -u MAKEOVERRIDES
    -u RUNTIME_TEST -u PLATFORM -u BUILD_DIR -u NET_SSHD -u STEAL_RACES
    make --no-print-directory -C "$ROOT" -f "$ROOT/Makefile")
fails=0

# A real cargo invocation in the dry-run recipe (not the echo lines):
# "cd runtime && [VAR=value ...] cargo test ...".
CARGO_RE='&& ([A-Z_]+=[^ ]+ )*cargo test '

pass() { echo "[PASS] $1"; }
fail() { echo "[FAIL] $1"; fails=$((fails + 1)); }

# Prerequisites of `test` as one word per line, for the given make args.
# check-deploy-configs is only a goal for -q to evaluate; -p prints the
# database and -q runs no recipe.
test_prereqs() {
    "${MK[@]}" -pq "$@" check-deploy-configs 2>/dev/null \
        | sed -n 's/^test: *//p' | tr ' ' '\n' | sed '/^$/d'
}

has_runtime_test() {   # has_runtime_test <make args>...
    test_prereqs "$@" | grep -qx 'runtime-test'
}

expect_in() {   # expect_in <label> <make args>...
    local label=$1; shift
    if has_runtime_test "$@"; then pass "$label"; else fail "$label"; fi
}
expect_out() {  # expect_out <label> <make args>...
    local label=$1; shift
    if has_runtime_test "$@"; then fail "$label"; else pass "$label"; fi
}

# 1. Which `make test` runs include runtime-test.
expect_in  "make test (ARM64 default) runs runtime-test"
expect_in  "make test PLATFORM=QEMU_VIRT runs runtime-test" PLATFORM=QEMU_VIRT
expect_out "make test PLATFORM=X86_64 does not run runtime-test" PLATFORM=X86_64
expect_out "make test RUNTIME_TEST=OFF does not run runtime-test" RUNTIME_TEST=OFF
expect_in  "make test PLATFORM=X86_64 RUNTIME_TEST=ON runs runtime-test" PLATFORM=X86_64 RUNTIME_TEST=ON
expect_in  "make test NET_SSHD=ON runs runtime-test" NET_SSHD=ON
expect_out "make test NET_SSHD=ON RUNTIME_TEST=OFF does not run runtime-test" NET_SSHD=ON RUNTIME_TEST=OFF
expect_out "make test STEAL_RACES=ON does not run runtime-test" STEAL_RACES=ON

# 2. A bad RUNTIME_TEST value stops make with an error.
if out=$("${MK[@]}" -n runtime-test RUNTIME_TEST=yes 2>&1); then
    fail "RUNTIME_TEST=yes is rejected (make exited 0)"
elif printf '%s\n' "$out" | grep -q 'RUNTIME_TEST must be ON or OFF'; then
    pass "RUNTIME_TEST=yes is rejected"
else
    fail "RUNTIME_TEST=yes is rejected (unexpected error: $out)"
fi

# 3. Every host cargo test in the recipe uses $(BUILD_DIR)/runtime-host-test,
#    as an absolute path (the recipe runs from runtime/).
check_target_dir() {   # check_target_dir <expected dir> <make args>...
    local want=$1; shift
    local recipe n_cargo n_dir
    recipe=$("${MK[@]}" -n runtime-test "$@" 2>&1)
    n_cargo=$(printf '%s\n' "$recipe" | grep -cE "$CARGO_RE")
    n_dir=$(printf '%s\n' "$recipe" | grep -E "$CARGO_RE" | grep -c -- "--target-dir $want ")
    if [ "$n_cargo" -eq 2 ] && [ "$n_dir" -eq 2 ]; then
        pass "both cargo test runs use --target-dir $want${1:+ ($*)}"
    else
        fail "both cargo test runs use --target-dir $want${1:+ ($*)} (cargo test lines: $n_cargo, with that dir: $n_dir)"
        printf '%s\n' "$recipe" | sed 's/^/    /'
    fi
}
check_target_dir "$ROOT/build/runtime-host-test"
check_target_dir "$ROOT/out-x/runtime-host-test" BUILD_DIR=out-x
check_target_dir "/tmp/slmos-wiring-check/runtime-host-test" BUILD_DIR=/tmp/slmos-wiring-check

# 4. No host cargo test anywhere in runtime-test's recipe falls back to
#    runtime/target (which the kernel's cargo build shares).
if "${MK[@]}" -n runtime-test 2>&1 | grep -E "$CARGO_RE" | grep -qv -- '--target-dir '; then
    fail "no cargo test in runtime-test without --target-dir"
else
    pass "no cargo test in runtime-test without --target-dir"
fi

# 5. Both feature sets still run.
recipe=$("${MK[@]}" -n runtime-test 2>&1)
for feats in "--features slm --" "--features slm,ai_eviction_models,weight_pager --"; do
    if printf '%s\n' "$recipe" | grep -qF -- "$feats --test-threads=1"; then
        pass "runtime-test runs cargo test $feats"
    else
        fail "runtime-test runs cargo test $feats"
    fi
done

# 6. Both runs build the test profile at opt-level 1 (unoptimized, the
#    numeric suites take ~120 s per feature set instead of ~15 s).
n_opt=$(printf '%s\n' "$recipe" | grep -E "$CARGO_RE" | grep -c 'CARGO_PROFILE_TEST_OPT_LEVEL=1 ')
if [ "$n_opt" -eq 2 ]; then
    pass "both cargo test runs build at CARGO_PROFILE_TEST_OPT_LEVEL=1"
else
    fail "both cargo test runs build at CARGO_PROFILE_TEST_OPT_LEVEL=1 (found $n_opt)"
fi

# 7. `make test` runs the cheap host unit tests on every platform and
#    option (they are host tests: GA10B drains #1345/#1371 and the #1470
#    group), and each C binary is built under $(BUILD_DIR), not a fixed
#    build/ path.
HOST_TESTS="test-event-wait test-ga10b-bringup test-vbios test-nvfw test-bringup test-falcon
            test-gsp-platform test-rpc test-gsp-extract test-check-braces test-ci-apt
            test-ci-cells test-bcm-mailbox test-ga10b-cg test-camrtc"
for args in "" "PLATFORM=X86_64" "RUNTIME_TEST=OFF" "NET_SSHD=ON RUNTIME_TEST=OFF"; do
    # shellcheck disable=SC2086
    prereqs=$(test_prereqs $args)
    for t in $HOST_TESTS; do
        if printf '%s\n' "$prereqs" | grep -qx "$t"; then
            pass "make test ${args:-(ARM64 default)} runs $t"
        else
            fail "make test ${args:-(ARM64 default)} runs $t"
        fi
    done
done
# test-oplib-shaders (#1479) runs in every `make test`; its real build is
# skipped, saying so, without nvcc.
for args in "" "PLATFORM=X86_64" "RUNTIME_TEST=OFF" "NET_SSHD=ON RUNTIME_TEST=OFF"; do
    # shellcheck disable=SC2086
    if test_prereqs $args | grep -qx test-oplib-shaders-if-nvcc; then
        pass "make test ${args:-(ARM64 default)} runs test-oplib-shaders-if-nvcc"
    else
        fail "make test ${args:-(ARM64 default)} runs test-oplib-shaders-if-nvcc"
    fi
done
recipe=$("${MK[@]}" -n test-oplib-shaders-if-nvcc 2>&1)
if printf '%s\n' "$recipe" | grep -q 'bash scripts/tests/test-oplib-shaders.sh' \
   && printf '%s\n' "$recipe" | grep -q 'real build SKIP: no nvcc' \
   && ! printf '%s\n' "$recipe" | grep -q 'command -v nvcc'; then
    pass "test-oplib-shaders-if-nvcc always runs scripts/tests/test-oplib-shaders.sh"
else
    fail "test-oplib-shaders-if-nvcc always runs scripts/tests/test-oplib-shaders.sh"
    printf '%s\n' "$recipe" | sed 's/^/    /'
fi
# target:binary for each C host test.
for tb in test-event-wait:test_event_wait \
          test-ga10b-bringup:test_ga10b_bringup test-vbios:test_nvidia_vbios \
          test-nvfw:test_nvfw test-bringup:test_bringup test-falcon:test_falcon \
          test-gsp-platform:test_nvidia_gsp_platform test-rpc:test_rpc \
          test-bcm-mailbox:test_bcm_mailbox_call test-ga10b-cg:test_ga10b_cg \
          test-camrtc:test_camrtc_late_reply; do
    t=${tb%%:*}; b=${tb#*:}
    recipe=$("${MK[@]}" -n "$t" BUILD_DIR=/tmp/slmos-wiring-check 2>&1)
    if printf '%s\n' "$recipe" | grep -q -- "-o /tmp/slmos-wiring-check/host-tools/$b " \
       && printf '%s\n' "$recipe" | grep -qx "/tmp/slmos-wiring-check/host-tools/$b" \
       && ! printf '%s\n' "$recipe" | grep -q 'build/host-tools'; then
        pass "$t builds and runs under \$(BUILD_DIR)/host-tools"
    else
        fail "$t builds and runs under \$(BUILD_DIR)/host-tools"
        printf '%s\n' "$recipe" | sed 's/^/    /'
    fi
done

if [ "$fails" -ne 0 ]; then
    echo "$fails check(s) failed"
    exit 1
fi
exit 0
