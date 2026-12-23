#!/bin/bash
# Self-test for scripts/check-wolfcrypt-harden.sh (#1559): the real
# user_settings.h passes; copies with WC_NO_HARDEN put back (the settings
# before #1559), each hardening option removed (WOLFSSL_AES_TOUCH_LINES
# included), the cache line set to 32 or unset, WC_NO_CACHE_RESISTANT,
# WC_NO_RNG or CUSTOM_RAND_GENERATE_BLOCK added, HAVE_HASHDRBG or the DRBG
# seed hook removed all fail with their own #error line, and so does
# -DWC_NO_HARDEN on the compile line. A missing or broken compiler exits 2.
# --elf passes an aligned Te table and fails a misaligned or missing one.
set -u
here="$(cd "$(dirname "$0")/../.." && pwd)"
chk="$here/scripts/check-wolfcrypt-harden.sh"
settings="$here/kernel/lib/wolfcrypt/user_settings.h"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

if ! bash "$chk" > "$tmp/out" 2>&1; then
    echo "FAIL: the real user_settings.h was rejected"; cat "$tmp/out"; exit 1
fi

# mutant <name> <sed expression> <expected #error text>: a copy of
# user_settings.h, edited, must fail the check with that message.
mutant() {
    mkdir -p "$tmp/$1"
    sed "$2" "$settings" > "$tmp/$1/user_settings.h"
    if cmp -s "$settings" "$tmp/$1/user_settings.h"; then
        echo "FAIL: mutation $1 did not change user_settings.h"; exit 1
    fi
    if bash "$chk" "$tmp/$1" > "$tmp/out" 2>&1; then
        echo "FAIL: mutation $1 was not flagged"; exit 1
    fi
    if ! grep -qF "$3" "$tmp/out"; then
        echo "FAIL: mutation $1 failed without '$3'"; cat "$tmp/out"; exit 1
    fi
}

mutant no-harden 's|^#define TFM_TIMING_RESISTANT$|#define WC_NO_HARDEN\n&|' \
    "WC_NO_HARDEN is defined"
mutant no-tfm '/^#define TFM_TIMING_RESISTANT$/d' "TFM_TIMING_RESISTANT is not defined"
mutant no-ecc '/^#define ECC_TIMING_RESISTANT$/d' "ECC_TIMING_RESISTANT is not defined"
mutant no-blinding '/^#define WC_RSA_BLINDING$/d' "WC_RSA_BLINDING is not defined"
mutant no-cache 's|^#define TFM_TIMING_RESISTANT$|#define WC_NO_CACHE_RESISTANT\n&|' \
    "WC_NO_CACHE_RESISTANT is defined"
mutant no-touch-lines '/^#define WOLFSSL_AES_TOUCH_LINES$/d' \
    "WOLFSSL_AES_TOUCH_LINES is not defined"
mutant line-32 's|^#define WC_CACHE_LINE_SZ 64$|#define WC_CACHE_LINE_SZ 32|' \
    "WC_CACHE_LINE_SZ must be 64"
mutant no-line-size '/^#define WC_CACHE_LINE_SZ 64$/d' "WC_CACHE_LINE_SZ must be 64"
mutant align-override 's|^#define WC_CACHE_LINE_SZ 64$|&\n#define SLMOS_AES_TABLE_ALIGN 16|' \
    "SLMOS_AES_TABLE_ALIGN must not be set"
mutant no-rng 's|^#define HAVE_HASHDRBG$|&\n#define WC_NO_RNG|' "WC_NO_RNG is defined"
mutant no-hashdrbg '/^#define HAVE_HASHDRBG$/d' "HAVE_HASHDRBG is not defined"
mutant no-seed '/^#define CUSTOM_RAND_GENERATE_SEED/d' "CUSTOM_RAND_GENERATE_SEED is not defined"
mutant gen-block 's|^#define CUSTOM_RAND_GENERATE_SEED.*|&\n#define CUSTOM_RAND_GENERATE_BLOCK slm_wolfcrypt_seed|' \
    "CUSTOM_RAND_GENERATE_BLOCK is defined"

if bash "$chk" "" -DWC_NO_HARDEN > "$tmp/out" 2>&1 || ! grep -qF "WC_NO_HARDEN is defined" "$tmp/out"; then
    echo "FAIL: -DWC_NO_HARDEN on the compile line was not flagged"; cat "$tmp/out"; exit 1
fi

# A missing or broken compiler is reported as such (exit 2), never as a pass
# and never as "hardening options missing".
for cc in no-such-compiler-1559 false; do
    CC_ARM64="$cc" bash "$chk" > "$tmp/out" 2>&1
    rc=$?
    if [ "$rc" -ne 2 ] || ! grep -qF "the check did not run" "$tmp/out" ||
            grep -qF "hardening options missing" "$tmp/out"; then
        echo "FAIL: compiler '$cc' gave rc=$rc"; cat "$tmp/out"; exit 1
    fi
done

# --elf: the AES tables must sit on 64-byte lines. Objects with a Te table
# at offset 64 (aligned) and at offset 8 (not) stand in for images.
cc="${CC_ARM64:-aarch64-none-elf-gcc}"
for align in 64 4; do
    printf '%s\n' 'static const char pad[8] = { 1 };' \
        "static const unsigned int Te[4][256] __attribute__((aligned($align))) = { { 1 } };" \
        'const void *keep[] = { pad, Te };' > "$tmp/t$align.c"
    "$cc" -c -O0 -fno-toplevel-reorder -fno-common -o "$tmp/t$align.o" "$tmp/t$align.c" ||
        { echo "FAIL: could not build the --elf fixture"; exit 1; }
done
if ! bash "$chk" --elf "$tmp/t64.o" > "$tmp/out" 2>&1; then
    echo "FAIL: --elf rejected a 64-byte aligned Te"; cat "$tmp/out"; exit 1
fi
if bash "$chk" --elf "$tmp/t4.o" > "$tmp/out" 2>&1 || ! grep -qF "Te at 0x" "$tmp/out" ||
        ! grep -qF "not 64-byte aligned" "$tmp/out"; then
    echo "FAIL: --elf accepted a misaligned Te"; cat "$tmp/out"; exit 1
fi
# Te aligned but Td misaligned: every linked table is checked, not only Te.
printf '%s\n' 'static const unsigned int Te[4][256] __attribute__((aligned(64))) = { { 1 } };' \
    'static const char pad[8] = { 1 };' \
    'static const unsigned int Td[4][256] __attribute__((aligned(4))) = { { 1 } };' \
    'const void *keep[] = { Te, pad, Td };' > "$tmp/td.c"
"$cc" -c -O0 -fno-toplevel-reorder -fno-common -o "$tmp/td.o" "$tmp/td.c" ||
    { echo "FAIL: could not build the --elf fixture"; exit 1; }
if bash "$chk" --elf "$tmp/td.o" > "$tmp/out" 2>&1 || ! grep -qF "Te at 0x" "$tmp/out" ||
        ! grep -qE "Td at 0x[0-9a-f]+ is not 64-byte aligned" "$tmp/out" ||
        grep -qE "Te at 0x[0-9a-f]+ is not" "$tmp/out"; then
    echo "FAIL: --elf accepted an aligned Te with a misaligned Td"; cat "$tmp/out"; exit 1
fi
printf 'static const char pad[8] = { 1 };\nconst void *keep[] = { pad };\n' > "$tmp/none.c"
"$cc" -c -o "$tmp/none.o" "$tmp/none.c" || { echo "FAIL: could not build the --elf fixture"; exit 1; }
if bash "$chk" --elf "$tmp/none.o" > "$tmp/out" 2>&1 || ! grep -qF "Te not in" "$tmp/out"; then
    echo "FAIL: --elf accepted an image without Te"; cat "$tmp/out"; exit 1
fi
bash "$chk" --elf "$tmp/missing.elf" > "$tmp/out" 2>&1
if [ $? -ne 2 ]; then
    echo "FAIL: --elf on a missing file did not exit 2"; cat "$tmp/out"; exit 1
fi
echo "test-check-wolfcrypt-harden: ok"
