#!/bin/bash
# check-wolfcrypt-harden.sh [settings dir] [extra compiler flags...]
# check-wolfcrypt-harden.sh --elf <slmos.elf>
#
# #1559: wolfCrypt (the SSH daemon's crypto) is built with its timing and
# side-channel hardening.
#
# Default mode compiles kernel/lib/wolfcrypt/src/slmos_harden_check.c, whose
# header kernel/lib/wolfcrypt/slmos_harden.h has an #error for each
# requirement (list in that header), with libwolfcrypt's include
# path, target flags and WOLFSSL_USER_SETTINGS, the way a NET_SSHD=ON build
# compiles it. The same file is in libwolfcrypt, so a NET_SSHD=ON build fails
# the same way; this script runs it in every `make test`, which builds no
# NET_SSHD image. It sees user_settings.h, settings.h and flags given on its
# command line; a define added to one wolfCrypt source file's compile line
# alone is outside what it (or the in-library copy) can see.
#
# A settings dir, when given and not "", holds a user_settings.h that is used
# in place of kernel/lib/wolfcrypt/user_settings.h (the self-test passes
# altered copies).
#
# --elf mode checks a linked NET_SSHD=ON image: the AES tables that
# WOLFSSL_AES_TOUCH_LINES reads line by line (Te, required; Td, Td4 and the
# small-table Tsbox when linked) must start on a 64-byte cache-line
# boundary, or a lookup's set of touched lines would depend on the secret
# index.
#
# Exit 0 when the configuration passes, 1 when it does not (the compiler's
# #error lines, or the misaligned tables), 2 when the check could not run
# (compiler or nm missing or unusable, bad arguments): never 0 then.
set -u
here="$(cd "$(dirname "$0")/.." && pwd)"
CC="${CC_ARM64:-aarch64-none-elf-gcc}"
NM="${NM_ARM64:-aarch64-none-elf-nm}"
LINE=64

if [ "${1:-}" = --elf ]; then
    elf="${2:-}"
    [ -f "$elf" ] || { echo "check-wolfcrypt-harden: ERROR: --elf needs an image, got '$elf'"; exit 2; }
    command -v "$NM" > /dev/null || { echo "check-wolfcrypt-harden: ERROR: $NM not found; the check did not run"; exit 2; }
    syms="$("$NM" "$elf" 2>&1)" || { echo "check-wolfcrypt-harden: ERROR: $NM failed on $elf: $syms"; exit 2; }
    rc=0
    for name in Te Tsbox Td Td4; do
        addr="$(printf '%s\n' "$syms" | awk -v n="$name" '$3 == n && $2 ~ /^[rRdD]$/ { print $1; exit }')"
        if [ -z "$addr" ]; then
            if [ "$name" = Te ]; then
                echo "check-wolfcrypt-harden: FAIL: AES table Te not in $elf (not a NET_SSHD=ON image?)"
                rc=1
            fi
            continue
        fi
        if [ $(( 0x$addr % LINE )) -ne 0 ]; then
            echo "check-wolfcrypt-harden: FAIL: AES table $name at 0x$addr is not $LINE-byte aligned (#1559)"
            rc=1
        else
            echo "check-wolfcrypt-harden: AES table $name at 0x$addr, $LINE-byte aligned"
        fi
    done
    exit $rc
fi

override=()
if [ $# -gt 0 ]; then
    [ -n "$1" ] && override=(-I"$1")   # "" keeps the real user_settings.h
    shift
fi

flags=(-fsyntax-only -std=gnu11 -ffreestanding -nostdlib -mcpu=cortex-a76 -mgeneral-regs-only)
if ! command -v "$CC" > /dev/null; then
    echo "check-wolfcrypt-harden: ERROR: compiler $CC not found; the check did not run"
    exit 2
fi
if ! probe="$(printf 'int slmos_probe;\n' | "$CC" "${flags[@]}" -x c - 2>&1)"; then
    echo "check-wolfcrypt-harden: ERROR: compiler $CC does not compile a trivial file; the check did not run"
    printf '%s\n' "$probe"
    exit 2
fi

if ! out="$("$CC" "${flags[@]}" -DWOLFSSL_USER_SETTINGS=1 \
        "${override[@]}" \
        -I"$here/kernel/lib/wolfcrypt" -I"$here/kernel/lib/wolfcrypt/include" \
        -I"$here/kernel/include" "$@" \
        "$here/kernel/lib/wolfcrypt/src/slmos_harden_check.c" 2>&1)"; then
    printf '%s\n' "$out" | grep -E 'error' || printf '%s\n' "$out"
    echo "check-wolfcrypt-harden: FAIL: required wolfCrypt hardening options missing (#1559)"
    exit 1
fi
echo "check-wolfcrypt-harden: OK: required hardening options present (no WC_NO_HARDEN or" \
    "WC_NO_CACHE_RESISTANT; WOLFSSL_AES_TOUCH_LINES, WC_CACHE_LINE_SZ $LINE;" \
    "TFM_TIMING_RESISTANT, ECC_TIMING_RESISTANT, WC_RSA_BLINDING;" \
    "Hash-DRBG seeded by CUSTOM_RAND_GENERATE_SEED, no CUSTOM_RAND_GENERATE_BLOCK)." \
    "Table alignment is checked by --elf on the linked image." \
    "See docs/security.md; open: #1644 (GCM_SMALL GHASH branches on H)"
