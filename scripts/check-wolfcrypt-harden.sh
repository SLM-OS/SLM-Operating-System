#!/bin/bash
# check-wolfcrypt-harden.sh [settings dir] [extra compiler flags...]
#
# #1559: wolfCrypt (the SSH daemon's crypto) is built with its timing and
# side-channel hardening. Compiles kernel/lib/wolfcrypt/src/slmos_harden_check.c,
# whose header kernel/lib/wolfcrypt/slmos_harden.h has an #error for each
# requirement (no WC_NO_HARDEN or WC_NO_CACHE_RESISTANT; TFM_TIMING_RESISTANT,
# ECC_TIMING_RESISTANT and WC_RSA_BLINDING defined; the Hash-DRBG seeded by
# CUSTOM_RAND_GENERATE_SEED), with libwolfcrypt's include path and
# WOLFSSL_USER_SETTINGS, the way a NET_SSHD=ON build compiles it. The same file
# is in libwolfcrypt, so a NET_SSHD=ON build fails the same way; this script
# runs it in every `make test`, which builds no NET_SSHD image.
#
# A settings dir, when given and not "", holds a user_settings.h that is used in place of
# kernel/lib/wolfcrypt/user_settings.h (the self-test passes altered copies).
# Exit 0 when the configuration passes, 1 with the compiler's #error lines when
# it does not.
set -u
here="$(cd "$(dirname "$0")/.." && pwd)"
CC="${CC_ARM64:-aarch64-none-elf-gcc}"
override=()
if [ $# -gt 0 ]; then
    [ -n "$1" ] && override=(-I"$1")   # "" keeps the real user_settings.h
    shift
fi

if ! out="$("$CC" -fsyntax-only -std=gnu11 -ffreestanding -nostdlib -mcpu=cortex-a76 \
        -mgeneral-regs-only -DWOLFSSL_USER_SETTINGS=1 \
        "${override[@]}" \
        -I"$here/kernel/lib/wolfcrypt" -I"$here/kernel/lib/wolfcrypt/include" \
        -I"$here/kernel/include" "$@" \
        "$here/kernel/lib/wolfcrypt/src/slmos_harden_check.c" 2>&1)"; then
    printf '%s\n' "$out" | grep -E 'error' || printf '%s\n' "$out"
    echo "check-wolfcrypt-harden: FAIL: wolfCrypt is not built hardened (#1559)"
    exit 1
fi
echo "check-wolfcrypt-harden: OK (no WC_NO_HARDEN or WC_NO_CACHE_RESISTANT;" \
    "TFM_TIMING_RESISTANT, ECC_TIMING_RESISTANT, WC_RSA_BLINDING; Hash-DRBG seeded by" \
    "CUSTOM_RAND_GENERATE_SEED)"
