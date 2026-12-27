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

# Fake QEMU: runs for 2 s, and for as long as the file "hold" exists and this
# test lives.
cat > "$WORK/qemu" <<EOF
#!/bin/sh
echo + >> "$WORK/events"
while [ -e "$WORK/hold" ] && kill -0 $$ 2> /dev/null; do sleep 0.1; done
sleep 2
echo - >> "$WORK/events"
EOF
chmod +x "$WORK/qemu"

# run <TEST_CONCURRENCY> [timeout s]: a recipe as make runs it (/bin/sh -c)
run() {
    TEST_CONCURRENCY=$1 /bin/sh -c ". '$SLOT'; timeout ${2:-60} '$WORK/qemu' > '$WORK/out' 2>&1"
}
# wait_lines <count> <pattern> <file>: until the file has that many matching
# lines. After 30 s that is a failure.
wait_lines() {
    local i
    for ((i = 0; i < 300; i++)); do
        [ "$(grep -c "$2" "$3")" -ge "$1" ] && return
        sleep 0.1
    done
    echo "  FAIL fewer than $1 lines with '$2' in ${3##*/} after 30 s"
    FAILS=$((FAILS + 1))
}
# peak: the most fake QEMUs that ran at once
peak() { awk '/\+/ { n++; if (n > m) m = n } /-/ { n-- } END { print m + 0 }' "$WORK/events"; }

# batch <TEST_CONCURRENCY> <runs> [first]: runs in parallel; OKS = how many
# exited 0. With [first], that many runs hold their slots until the others
# have printed the waiting message. The others start once the first QEMUs run:
# a slot's lock is taken a moment before its holder's name is in the file, and
# the name is there before QEMU starts (#1768).
batch() {
    local i pids=() first=${3:-0}
    : > "$WORK/events"
    : > "$WORK/err"
    OKS=0
    [ "$first" -eq 0 ] || touch "$WORK/hold"
    for ((i = 0; i < $2; i++)); do
        if [ "$first" -gt 0 ] && [ "$i" -eq "$first" ]; then
            wait_lines "$first" + "$WORK/events"
        fi
        run "$1" 2>> "$WORK/err" &
        pids+=($!)
    done
    if [ "$first" -gt 0 ]; then
        wait_lines $(($2 - first)) "if that process is gone" "$WORK/err"
        rm "$WORK/hold"
    fi
    for i in "${pids[@]}"; do
        wait "$i" && OKS=$((OKS + 1))
    done
}

echo "qemu-slot: the limit"
batch 2 4 2
check "4 runs with 2 slots: 2 at a time (peak $(peak))" [ "$(peak)" = 2 ]
check "  all pass" [ "$OKS" = 4 ]
check "  a waiting run says so" grep -q "all 2 QEMU test slots .* waiting" "$WORK/err"
check "  and names the holder" grep -q "slot 1: pid [0-9]* in " "$WORK/err"
check "  the message is not in the QEMU output" [ ! -s "$WORK/out" ]

# The only slot is held for 4 s while two recipes wait for it. One waits 4 s
# and runs 2 s under a 5 s timeout. The other's parent, standing in for make,
# is killed: its command must never run.
flock "$QEMU_SLOT_DIR/1.lock" sleep 4 &
while flock -n "$QEMU_SLOT_DIR/1.lock" true; do sleep 0.1; done
TEST_CONCURRENCY=1 bash -c "/bin/sh -c \". '$SLOT'; touch '$WORK/late'\" 2> '$WORK/orphan'; :" &
pid=$!
run 1 5 2> "$WORK/err" &
waiter=$!
while [ ! -s "$WORK/orphan" ]; do sleep 0.1; done
kill -KILL "$pid"
wait "$pid" 2> /dev/null
wait "$waiter"
check "the wait does not count against the timeout" [ $? -eq 0 ]
check "  and there was one" grep -q "got slot 1 after" "$WORK/err"
check "a recipe whose make was killed stops waiting" grep -q "giving up" "$WORK/orphan"
check "  and never runs its command" [ ! -e "$WORK/late" ]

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
${tab}bash scripts/test-l1-panic.sh \$(KERNEL_TEST_ELF) \$(USER_COPIES_PANIC_TIMEOUT) \\
${tab}QEMU_GUARD=\"\$(QEMU_GUARD)\" bash scripts/test-files-persist.sh \\"
# The fourth is test-user-copies' expected-panic run (#1673), not part of
# make test; it boots a QEMU of its own and takes a slot like the others.
check "the recipe lines that start make test's QEMUs, and the panic run's, take a slot" [ "$wired" = "$want" ]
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
