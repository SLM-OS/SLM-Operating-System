# shellcheck shell=sh
# qemu-slot.sh - wait for one of this host's TEST_CONCURRENCY QEMU test slots.
#
# Sourced, not run, by the Makefile's test recipes ($(QEMU_SLOT)) right before
# they start QEMU, so parallel `make test` runs in any worktree start at most
# TEST_CONCURRENCY QEMUs at once. A slot is an flock on a file in a fixed
# per-user directory under /tmp, shared by every worktree. The recipe's shell
# holds it on fd 8 and QEMU inherits fd 8, so the slot is free again when both
# have exited, however they ended; no stale lock can stay behind.
#
# The wait happens before the recipe's `timeout` starts, so it does not count
# against TEST_TIMEOUT. Messages go to stderr, outside the QEMU output file.
#
# In:  TEST_CONCURRENCY  number of slots; 0 = no lock
#      QEMU_SLOT_DIR     lock directory (for the test; default below)
# An invalid TEST_CONCURRENCY or an unusable directory exits the recipe with 2.
#
# fd 8, not 9: scripts/test-files-persist.sh reuses fd 9, which would drop
# the lock.

case "${TEST_CONCURRENCY:-}" in
''|*[!0-9]*)
    echo "qemu-slot: TEST_CONCURRENCY must be a number, 0 for no limit (got '${TEST_CONCURRENCY:-}')" >&2
    exit 2 ;;
esac

if [ "$TEST_CONCURRENCY" -gt 0 ]; then
    slot_dir=${QEMU_SLOT_DIR:-/tmp/slmos-qemu-slots-$(id -u)}
    mkdir -p "$slot_dir" && [ -w "$slot_dir" ] || {
        echo "qemu-slot: cannot write to $slot_dir (TEST_CONCURRENCY=0 runs without the limit)" >&2
        exit 2
    }
    slot_waited=0
    while :; do
        slot=1
        while [ "$slot" -le "$TEST_CONCURRENCY" ]; do
            exec 8>>"$slot_dir/$slot.lock"
            if flock -n 8; then
                break 2
            fi
            exec 8>&-
            slot=$((slot + 1))
        done
        if [ $((slot_waited % 60)) -eq 0 ]; then
            echo "qemu-slot: all $TEST_CONCURRENCY QEMU test slots on this host are in use (TEST_CONCURRENCY=$TEST_CONCURRENCY); waiting for a free one, ${slot_waited} s so far. In use by:" >&2
            slot=1
            while [ "$slot" -le "$TEST_CONCURRENCY" ]; do
                echo "  slot $slot: $(cat "$slot_dir/$slot.lock" 2>/dev/null)" >&2
                slot=$((slot + 1))
            done
            echo "  (if that process is gone, its QEMU still runs: fuser -v $slot_dir/*.lock)" >&2
        fi
        sleep 1
        slot_waited=$((slot_waited + 1))
        # make was killed while this recipe waited: don't start its QEMU later.
        kill -0 "$PPID" 2>/dev/null || {
            echo "qemu-slot: make is gone, giving up the wait" >&2
            exit 2
        }
    done
    # Who holds it, for the waiting message; it also keeps the file's date
    # fresh, so a /tmp cleaner does not remove it while it is held.
    echo "pid $$ in $(pwd)" > "$slot_dir/$slot.lock"
    if [ "$slot_waited" -gt 0 ]; then
        echo "qemu-slot: got slot $slot after ${slot_waited} s" >&2
    fi
fi
