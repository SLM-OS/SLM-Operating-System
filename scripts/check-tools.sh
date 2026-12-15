#!/bin/bash
#
# check-tools.sh - check that the tools a build and `make test` need are on PATH.
#
# Usage: check-tools.sh <PLATFORM> <QEMU binary>
#   (`make check-tools [PLATFORM=...]` passes both.)
#
# Prints one line per tool: [OK], [MISSING] for a required tool, [WARN] for an
# optional one. Exits 1, after a line naming every missing required tool, if
# any required tool is missing; optional tools never change the exit status
# (#1484: the old target printed [MISSING] and still exited 0).
#
# Required on every platform: cmake, cargo, python3, gcc (host unit tests;
# also the x86-64 kernel compiler) and the platform's QEMU. ARM64 platforms
# add aarch64-none-elf-gcc; X86_64 adds grub-mkrescue (the test and boot ISOs).
# Optional: clang-tidy (make check-braces; its self-test skips without it),
# systemd-run (make test's QEMU memory/CPU guard; QEMU runs unguarded without
# it) and a debugger (aarch64-none-elf-gdb, which make gdb runs,
# or gdb-multiarch, which docs/setup.md step 2 uses instead).
#
# Only "on PATH" is checked: a tool that is found can still fail to start.
set -u

platform="${1:-QEMU_VIRT}"
qemu="${2:-qemu-system-aarch64}"

required=(cmake cargo python3 gcc "$qemu")
if [[ "$platform" == "X86_64" ]]; then
    required+=(grub-mkrescue)
else
    required=(aarch64-none-elf-gcc "${required[@]}")
fi

missing=()
echo "Checking required tools (PLATFORM=$platform)..."
for t in "${required[@]}"; do
    if command -v "$t" > /dev/null 2>&1; then
        echo "  [OK] $t"
    else
        echo "  [MISSING] $t"
        missing+=("$t")
    fi
done

echo "Checking optional tools..."
optional() {  # optional <what it is for> <tool> [<alternative> ...]
    local why="$1"; shift
    for t in "$@"; do
        if command -v "$t" > /dev/null 2>&1; then
            echo "  [OK] $t"
            return
        fi
    done
    echo "  [WARN] $(IFS=/; echo "$*") not found ($why)"
}
optional "make check-braces" clang-tidy
optional "make test runs QEMU without its memory/CPU guard" systemd-run
if [[ "$platform" != "X86_64" ]]; then
    optional "debugging, docs/setup.md step 2" aarch64-none-elf-gdb gdb-multiarch
fi

if (( ${#missing[@]} > 0 )); then
    echo "Missing required tool(s): ${missing[*]}"
    exit 1
fi
echo "All required tools found."
