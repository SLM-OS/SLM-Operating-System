#!/bin/bash
# Self-test for scripts/check-wolfcrypt-harden.sh (#1559): the real
# user_settings.h passes; copies with WC_NO_HARDEN put back (the settings
# before #1559), each hardening option removed, WC_NO_CACHE_RESISTANT or
# WC_NO_RNG added, or the DRBG seed hook removed all fail with their own
# #error line, and so does -DWC_NO_HARDEN on the compile line.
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
mutant no-rng 's|^#define HAVE_HASHDRBG$|#define WC_NO_RNG|' "without its Hash-DRBG"
mutant no-seed '/^#define CUSTOM_RAND_GENERATE_SEED/d' "CUSTOM_RAND_GENERATE_SEED is not defined"

if bash "$chk" "" -DWC_NO_HARDEN > "$tmp/out" 2>&1 || ! grep -qF "WC_NO_HARDEN is defined" "$tmp/out"; then
    echo "FAIL: -DWC_NO_HARDEN on the compile line was not flagged"; cat "$tmp/out"; exit 1
fi
echo "test-check-wolfcrypt-harden: ok"
