#!/bin/bash
#
# test-check-tools.sh - Host-only test for scripts/check-tools.sh (#1484).
#
# Each case builds a directory of stub executables, runs the check with PATH
# set to that directory only, and compares the exit status and output. The
# last cases run `make check-tools` the same way, so the Makefile target is
# checked to pass the status through.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
CHECK="$ROOT/scripts/check-tools.sh"
BASH_BIN="$(command -v bash)"
MAKE_BIN="$(command -v make)"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
fails=0
# Under `make test` the inner `make check-tools` below would inherit the outer
# command-line variables (PLATFORM=X86_64, QEMU=...) and jobserver through
# MAKEFLAGS; the cases name their platform themselves.
unset MAKEFLAGS MFLAGS MAKELEVEL MAKEOVERRIDES

ARM_REQUIRED=(aarch64-none-elf-gcc cmake cargo python3 gcc qemu-system-aarch64)
X86_REQUIRED=(cmake cargo python3 gcc qemu-system-x86_64 grub-mkrescue)

stubs() {  # stubs <tool> ...: a fresh stub dir holding only these tools
    rm -rf "$WORK/bin"; mkdir -p "$WORK/bin"
    for t in "$@"; do
        printf '#!/bin/sh\nexit 0\n' > "$WORK/bin/$t"
        chmod +x "$WORK/bin/$t"
    done
}

without() {  # without <tool> <list...>: the list minus that tool
    local drop="$1"; shift
    for t in "$@"; do [[ "$t" == "$drop" ]] || echo "$t"; done
}

# expect <name> <exit status> <grep -E pattern or -> [<not-pattern>] -- <cmd...>
expect() {
    local name="$1" want="$2" pattern="$3" notpat="-" got=0 output
    shift 3
    if [[ "$1" != "--" ]]; then notpat="$1"; shift; fi
    shift
    output="$(PATH="$WORK/bin" "$@" 2>&1)" || got=$?
    if [[ "$got" != "$want" ]]; then
        echo "FAIL: $name: exit $got, wanted $want"; echo "$output"
        fails=$((fails + 1))
    elif [[ "$pattern" != "-" ]] && ! grep -qE -- "$pattern" <<<"$output"; then
        echo "FAIL: $name: no match for '$pattern'"; echo "$output"
        fails=$((fails + 1))
    elif [[ "$notpat" != "-" ]] && grep -qE -- "$notpat" <<<"$output"; then
        echo "FAIL: $name: unexpected match for '$notpat'"; echo "$output"
        fails=$((fails + 1))
    else
        echo "PASS: $name"
    fi
}

run() { "$BASH_BIN" "$CHECK" "$@"; }

stubs "${ARM_REQUIRED[@]}" clang-tidy systemd-run gdb-multiarch
expect "arm: everything present" 0 "All required tools found" "MISSING|WARN" -- \
    run QEMU_VIRT qemu-system-aarch64

stubs $(without aarch64-none-elf-gcc "${ARM_REQUIRED[@]}")
expect "arm: missing cross compiler fails" 1 \
    "^Missing required tool\(s\): aarch64-none-elf-gcc$" -- run QEMU_VIRT qemu-system-aarch64

stubs $(without cargo $(without python3 "${ARM_REQUIRED[@]}"))
expect "arm: every missing tool is listed" 1 \
    "^Missing required tool\(s\): cargo python3$" -- run RASPI5 qemu-system-aarch64

stubs $(without qemu-system-aarch64 "${ARM_REQUIRED[@]}")
expect "arm: missing QEMU fails" 1 "\[MISSING\] qemu-system-aarch64" -- \
    run JETSON_ORIN_NANO qemu-system-aarch64

stubs "${ARM_REQUIRED[@]}"
expect "arm: optional tools only warn" 0 \
    "\[WARN\] clang-tidy not found" "MISSING" -- \
    run QEMU_VIRT qemu-system-aarch64
expect "arm: missing debugger warns" 0 "\[WARN\] aarch64-none-elf-gdb/gdb-multiarch not found" -- \
    run QEMU_VIRT qemu-system-aarch64

stubs "${X86_REQUIRED[@]}"
expect "x86: no ARM toolchain needed" 0 "All required tools found" "aarch64" -- \
    run X86_64 qemu-system-x86_64

stubs $(without grub-mkrescue "${X86_REQUIRED[@]}")
expect "x86: missing grub-mkrescue fails" 1 \
    "^Missing required tool\(s\): grub-mkrescue$" -- run X86_64 qemu-system-x86_64

# The Makefile target passes the status through. make's recipe shell and
# the script need sh, bash and the tools the Makefile's parse-time
# $(shell ...) calls use; link those in beside the stubs.
link_host_tools() {
    for t in sh bash date uname dirname basename cat tr sed grep awk head nproc id \
             command test expr mkdir rm git; do
        local p
        p="$(PATH="$ORIG_PATH" command -v "$t" 2>/dev/null)" || continue
        [[ "$p" == /* ]] && ln -sf "$p" "$WORK/bin/$t"
    done
}
ORIG_PATH="$PATH"
stubs $(without cmake "${ARM_REQUIRED[@]}")
link_host_tools
expect "make check-tools: missing tool exits non-zero" 2 \
    "Missing required tool\(s\): cmake" -- "$MAKE_BIN" -s -C "$ROOT" check-tools PLATFORM=QEMU_VIRT
stubs "${ARM_REQUIRED[@]}"
link_host_tools
expect "make check-tools: all present exits 0" 0 "All required tools found" -- \
    "$MAKE_BIN" -s -C "$ROOT" check-tools PLATFORM=QEMU_VIRT
stubs $(without grub-mkrescue "${X86_REQUIRED[@]}")
link_host_tools
expect "make check-tools PLATFORM=X86_64 checks the x86 set" 2 \
    "Missing required tool\(s\): grub-mkrescue" -- \
    "$MAKE_BIN" -s -C "$ROOT" check-tools PLATFORM=X86_64

if (( fails > 0 )); then
    echo "test-check-tools: $fails case(s) FAILED"
    exit 1
fi
echo "test-check-tools: all cases passed"
