#!/bin/bash
# Self-test for scripts/check-trylock-strong.sh: the real header passes; a
# copy with the STXR retry sent to the fail path (a weak trylock) and a
# copy with the boot-test CLREX hook compiled into production both fail.
set -u
here="$(cd "$(dirname "$0")/../.." && pwd)"
chk="$here/scripts/check-trylock-strong.sh"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

if ! bash "$chk" > "$tmp/out" 2>&1; then
    echo "FAIL: the real spinlock.h was rejected"; cat "$tmp/out"; exit 1
fi

mutant() {  # mutant <new name> <sed expression>: copy of kernel/include, edited
    cp -r "$here/kernel/include" "$tmp/$1"
    sed -i "$2" "$tmp/$1/spinlock.h"
    if cmp -s "$here/kernel/include/spinlock.h" "$tmp/$1/spinlock.h"; then
        echo "FAIL: mutation $1 did not change spinlock.h"; exit 1
    fi
}

mutant weak 's|"   cbnz    %w\[tmp\], 1b\\n"|"   cbnz    %w[tmp], 3f\\n"|'
if bash "$chk" "$tmp/weak" > "$tmp/out" 2>&1; then
    echo "FAIL: a weak trylock (STXR failure -> fail path) was not flagged"; exit 1
fi

mutant hook 's|SPIN_TRYLOCK_ASM("")|SPIN_TRYLOCK_ASM("   clrex\\n")|'
if bash "$chk" "$tmp/hook" > "$tmp/out" 2>&1; then
    echo "FAIL: CLREX in the production sequence was not flagged"; exit 1
fi
echo "test-check-trylock-strong: ok"
