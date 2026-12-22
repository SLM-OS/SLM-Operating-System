#!/bin/bash
# Tests for scripts/qemu-slot.sh, the host-wide limit on `make test`'s QEMU
# runs, with a fake QEMU that logs its start and end, in a lock directory of
# its own; and for the Makefile wiring.
# usage: scripts/tests/test-qemu-slot.sh   (exit 0 = all checks pass)

set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
SLOT="$ROOT/scripts/qemu-slot.sh"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
export QEMU_SLOT_DIR="$WORK/slots"
FAILS=0

check() {   # check <what> <command>...
    local what=$1
    shift
    if "$@"; then
        echo "  ok   $what"
    else
        echo "  FAIL $what"
        FAILS=$((FAILS + 1))
    fi
}

# Fake QEMU: runs for 2 s.
cat > "$WORK/qemu" <<EOF
#!/bin/sh
echo + >> "$WORK/events"
sleep 2
echo - >> "$WORK/events"
EOF
chmod +x "$WORK/qemu"

# run <TEST_CONCURRENCY>: a recipe as make runs it (/bin/sh -c), with a
# 3 s timeout that a run which waited inside it would exceed.
run() {
    TEST_CONCURRENCY=$1 /bin/sh -c ". '$SLOT'; timeout 3 '$WORK/qemu' > '$WORK/out' 2>&1"
}
# peak: the most fake QEMUs that ran at once
peak() { awk '/\+/ { n++; if (n > m) m = n } /-/ { n-- } END { print m + 0 }' "$WORK/events"; }

# batch <TEST_CONCURRENCY> <runs>: runs in parallel; OKS = how many exited 0
batch() {
    local i pids=()
    : > "$WORK/events"
    : > "$WORK/err"
    OKS=0
    for ((i = 0; i < $2; i++)); do
        run "$1" 2>> "$WORK/err" &
        pids+=($!)
    done
    for i in "${pids[@]}"; do
        wait "$i" && OKS=$((OKS + 1))
    done
}

echo "qemu-slot: the limit"
batch 2 5
check "5 runs with 2 slots: 2 at a time (peak $(peak))" [ "$(peak)" = 2 ]
check "  all pass, so the wait is outside the timeout" [ "$OKS" = 5 ]
check "  a waiting run says so" grep -q "all 2 QEMU test slots .* waiting" "$WORK/err"
check "  and names the holder" grep -q "slot 1: pid [0-9]* in " "$WORK/err"
check "  the message is not in the QEMU output" [ ! -s "$WORK/out" ]
batch 1 2
check "2 runs with 1 slot: 1 at a time (peak $(peak))" [ "$(peak)" = 1 ]
batch 0 3
check "TEST_CONCURRENCY=0: no limit (peak $(peak))" [ "$(peak)" = 3 ]
check "  and no message" [ ! -s "$WORK/err" ]

echo "qemu-slot: release"
# The recipe's shell is killed while its QEMU lives on: the slot stays taken.
: > "$WORK/events"
TEST_CONCURRENCY=1 /bin/sh -c ". '$SLOT'; '$WORK/qemu'; :" 2> /dev/null &
pid=$!
while [ ! -s "$WORK/events" ]; do sleep 0.1; done
kill -KILL "$pid"
wait "$pid" 2> /dev/null
check "a QEMU that outlives its recipe keeps the slot" \
    bash -c "! flock -n '$QEMU_SLOT_DIR/1.lock' true"
run 1 2> /dev/null
check "  and frees it when it ends (peak $(peak))" [ "$(peak)" = 1 ]
check "a free slot is taken without a message" [ -z "$(run 1 2>&1)" ]

echo "qemu-slot: bad settings"
for v in "" abc -1; do
    run "$v" 2> /dev/null
    check "TEST_CONCURRENCY='$v' stops the recipe with 2" [ $? -eq 2 ]
done
touch "$WORK/file"
QEMU_SLOT_DIR="$WORK/file" run 1 2> /dev/null
check "an unusable lock directory stops the recipe with 2" [ $? -eq 2 ]

echo "qemu-slot: Makefile wiring"
mk=$ROOT/Makefile
tab=$'\t'
# The line after each $(QEMU_SLOT) line, in Makefile order.
wired=$(grep -xF -A1 "${tab}@\$(QEMU_SLOT); \\" "$mk" | grep -v -e '^--$' -e 'QEMU_SLOT)')
want="${tab}\$(QEMU_GUARD) timeout \$(TEST_TIMEOUT) \$(QEMU) \\
${tab}\$(QEMU_GUARD) timeout \$(TEST_TIMEOUT) \$(QEMU) \\
${tab}\$(QEMU_GUARD) timeout \$(SCHED_WAKE_TIMEOUT) \$(QEMU) \\
${tab}QEMU_GUARD=\"\$(QEMU_GUARD)\" bash scripts/test-files-persist.sh \\"
check "every QEMU run of make test takes a slot" [ "$wired" = "$want" ]
conc() {   # conc <make variable assignments>...
    env -u MAKEFLAGS -u MAKEOVERRIDES -u MFLAGS -u MAKELEVEL -u TEST_CONCURRENCY \
        make -C "$ROOT" --no-print-directory -s \
        --eval 'conc-print: ; @echo $(TEST_CONCURRENCY)' conc-print "$@"
}
check "TEST_CONCURRENCY defaults to 2" [ "$(conc)" = 2 ]
check "  and can be set" [ "$(conc TEST_CONCURRENCY=0)" = 0 ]
check "test-files-persist.sh leaves the slot's fd 8 alone" \
    bash -c "! grep -q '8[<>]' '$ROOT/scripts/test-files-persist.sh'"

if [ "$FAILS" -ne 0 ]; then
    echo "qemu-slot: $FAILS check(s) failed"
    exit 1
fi
echo "qemu-slot: all checks passed"
