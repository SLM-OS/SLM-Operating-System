#!/bin/bash
# check-trylock-strong.sh [include dir]
#
# #1367: spin_trylock() is strong on ARM64 (it returns 0 only when the
# lock was seen held). The boot test test_spin_trylock_strong_under_stxr_failure
# runs the boot-test build of the sequence, which adds a CLREX hook before
# the STXR. This check covers the production build: it compiles
# spin_trylock() from kernel/include/spinlock.h (or the given include dir)
# the way production images do (no ENABLE_BOOT_TESTS, no LOCKDEP) for each
# ARM64 platform and checks the instructions:
#   - an LDAXR, then a CBNZ on the loaded value (held: fail);
#   - an STXR, then a CBNZ on its status whose target is the LDAXR
#     (a failed store retries the pair instead of reporting "held");
#   - no CLREX (the test hook is not in production code).
# Exit 0 when every platform passes.
set -u
here="$(cd "$(dirname "$0")/.." && pwd)"
inc="${1:-$here/kernel/include}"
CC="${CC_ARM64:-aarch64-none-elf-gcc}"
OBJDUMP="${OBJDUMP_ARM64:-aarch64-none-elf-objdump}"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

printf '#include "spinlock.h"\nint trylock_probe(spinlock_t *l) { return spin_trylock(l); }\n' \
    > "$tmp/probe.c"

rc=0
for plat in QEMU_VIRT RASPI5 JETSON_ORIN_NANO; do
    if ! "$CC" -O2 -std=c2x -ffreestanding -nostdlib -Wall -Werror -mcpu=cortex-a76 \
            -I"$inc" -DPLATFORM_$plat -c "$tmp/probe.c" -o "$tmp/probe-$plat.o" \
            2> "$tmp/cc.log"; then
        echo "check-trylock-strong: $plat: compile failed"; cat "$tmp/cc.log"; rc=1; continue
    fi
    "$OBJDUMP" -d --no-show-raw-insn "$tmp/probe-$plat.o" > "$tmp/dis-$plat.txt"
    if ! awk -v plat="$plat" '
        $2 ~ /^ldaxr/ { ldaxr = $1; sub(":", "", ldaxr); held = 1; next }
        held == 1 { held = 0; if ($2 == "cbnz") held_ok = 1; next }
        $2 ~ /^stxr/ { st = 1; next }
        st == 1 { st = 0; if ($2 == "cbnz") retry = $4; next }
        $2 == "clrex" { clrex = 1 }
        END {
            bad = ""
            if (ldaxr == "") bad = bad " no LDAXR;"
            if (!held_ok) bad = bad " LDAXR not followed by CBNZ (held test);"
            if (retry == "") bad = bad " STXR not followed by CBNZ;"
            else if (retry != ldaxr) bad = bad " STXR failure branches to " retry ", not to the LDAXR at " ldaxr " (weak trylock);"
            if (clrex) bad = bad " CLREX in production code;"
            if (bad != "") { print "check-trylock-strong: " plat ":" bad; exit 1 }
            print "check-trylock-strong: " plat ": ok (LDAXR at " ldaxr ", STXR retry -> " retry ")"
        }' "$tmp/dis-$plat.txt"; then
        cat "$tmp/dis-$plat.txt"
        rc=1
    fi
done
exit $rc
