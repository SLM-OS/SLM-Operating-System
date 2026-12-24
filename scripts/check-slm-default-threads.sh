#!/bin/bash
# check-slm-default-threads.sh [config.h]
#
# #1170: SLM_DEFAULT_THREADS, the CPUs of `slm launch` without --threads, has
# the measured value on every platform. The kernel tests compare a session
# only with the macro, and run on QEMU, so they can't see a wrong Pi 5 value.
# The host preprocessor expands kernel/include/config.h (or the file given)
# once per platform, with the define that CMakeLists.txt passes for it.
#
# Exit 0 when every value matches, 1 when one doesn't, 2 when the check could
# not run (no compiler, unreadable file).
set -u
here="$(cd "$(dirname "$0")/.." && pwd)"
CC="${CC_HOST:-gcc}"
config="${1:-$here/kernel/include/config.h}"

command -v "$CC" > /dev/null || { echo "check-slm-default-threads: ERROR: $CC not found; the check did not run"; exit 2; }
[ -r "$config" ] || { echo "check-slm-default-threads: ERROR: can't read '$config'; the check did not run"; exit 2; }

failed=0
# expect <platform> <value> <why>
expect() {
    local out got
    out="$(printf '#include "%s"\nslm_default_threads_is SLM_DEFAULT_THREADS\n' "$config" |
        "$CC" -E -P -x c "-DPLATFORM_$1=1" - 2>&1)" || {
        echo "$out"
        echo "check-slm-default-threads: ERROR: $CC failed on $config for $1; the check did not run"
        exit 2
    }
    got="$(sed -n 's/^slm_default_threads_is //p' <<< "$out")"
    if [ "$got" != "$2" ]; then
        echo "check-slm-default-threads: FAIL: $1 has SLM_DEFAULT_THREADS $got, expected $2 ($3)"
        failed=1
    fi
}

expect RASPI5 3u "measured on a 27 W supply, docs/evidence/cpu-par-1170/pi-5-1-27w"
expect JETSON_ORIN_NANO 1u "no other default measured yet"
expect X86_64 1u "no other default measured yet"
expect QEMU_VIRT 4u "the test suite runs the threaded path"

[ "$failed" -eq 0 ] || exit 1
echo "check-slm-default-threads: OK (Pi 5 3, Jetson 1, x86-64 1, QEMU 4)"
