#!/bin/bash
# Self-test for scripts/check-slm-default-threads.sh (#1170): the real
# config.h passes; a copy with a Pi 5 value of 2 or 4, a QEMU value of 1, a
# Jetson and x86-64 value of 4 or no macro fails and names the platform; a
# missing compiler or file exits 2.
set -u
here="$(cd "$(dirname "$0")/../.." && pwd)"
chk="$here/scripts/check-slm-default-threads.sh"
config="$here/kernel/include/config.h"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

if ! bash "$chk" > "$tmp/out" 2>&1; then
    echo "FAIL: the real config.h was rejected"; cat "$tmp/out"; exit 1
fi

# mutant <name> <sed expression> <expected text>...: every text must appear
mutant() {
    local text
    sed "$2" "$config" > "$tmp/$1.h"
    if cmp -s "$config" "$tmp/$1.h"; then
        echo "FAIL: mutation $1 did not change config.h"; exit 1
    fi
    bash "$chk" "$tmp/$1.h" > "$tmp/out" 2>&1
    local rc=$?
    for text in "${@:3}"; do
        if [ "$rc" -ne 1 ] || ! grep -qF "$text" "$tmp/out"; then
            echo "FAIL: mutation $1: exit $rc, expected 1 with '$text'"; cat "$tmp/out"; exit 1
        fi
    done
}

mutant pi5-2 's/^\(#define SLM_DEFAULT_THREADS  *\)3u$/\12u/' \
    "FAIL: RASPI5 has SLM_DEFAULT_THREADS 2u, expected 3u"
mutant pi5-4 's/^\(#define SLM_DEFAULT_THREADS  *\)3u$/\14u/' \
    "FAIL: RASPI5 has SLM_DEFAULT_THREADS 4u, expected 3u"
mutant qemu-1 's/^\(#define SLM_DEFAULT_THREADS  *\)4u$/\11u/' \
    "FAIL: QEMU_VIRT has SLM_DEFAULT_THREADS 1u, expected 4u"
# The Jetson and x86-64 share one line of config.h.
mutant jetson-x86-4 's/^\(#define SLM_DEFAULT_THREADS  *\)1u$/\14u/' \
    "FAIL: JETSON_ORIN_NANO has SLM_DEFAULT_THREADS 4u, expected 1u" \
    "FAIL: X86_64 has SLM_DEFAULT_THREADS 4u, expected 1u"
mutant no-macro '/^#define SLM_DEFAULT_THREADS /d' \
    "FAIL: RASPI5 has SLM_DEFAULT_THREADS SLM_DEFAULT_THREADS, expected 3u"

# could_not_run <name>: the last run must have ended with exit 2 and said so.
could_not_run() {
    if [ "$2" -ne 2 ] || ! grep -qF "the check did not run" "$tmp/out"; then
        echo "FAIL: $1: exit $2, expected 2"; cat "$tmp/out"; exit 1
    fi
}
CC_HOST="$tmp/no-such-gcc" bash "$chk" > "$tmp/out" 2>&1; could_not_run "missing compiler" $?
CC_HOST=false bash "$chk" > "$tmp/out" 2>&1; could_not_run "failing compiler" $?
bash "$chk" "$tmp/no-such.h" > "$tmp/out" 2>&1; could_not_run "missing file" $?

echo "check-slm-default-threads self-test passed"
