/*
 * slmos_harden.h - build-time check that wolfCrypt keeps its timing and
 * side-channel hardening (#1559).
 *
 * Include after <wolfssl/wolfcrypt/settings.h> (it includes it itself), so
 * every check sees the final configuration: user_settings.h plus whatever
 * settings.h derives from it. It is compiled:
 *
 *   - into libwolfcrypt itself (slmos_harden_check.c, in WOLFCRYPT_SOURCES),
 *     with the library's own compile line, so a NET_SSHD=ON build fails on
 *     a configuration that fails it: user_settings.h, settings.h and the
 *     library-wide compile flags. A define placed on one other wolfCrypt
 *     source file's compile line alone would not be seen;
 *   - on every `make test` by scripts/check-wolfcrypt-harden.sh
 *     (`make check-wolfcrypt-harden`), which needs no NET_SSHD build.
 *
 * NET_SSHD=OFF builds and x86-64 compile no wolfCrypt at all.
 *
 * What it requires, and why (user_settings.h has the same list):
 *
 *   - WC_NO_HARDEN not defined. It selects the non-constant-time modular
 *     exponentiation in sp_int.c and silences settings.h's "harden" warning.
 *     On sp_int (WOLFSSL_SP_MATH_ALL) this, with WC_NO_CACHE_RESISTANT also
 *     undefined, is what selects the constant-time exponentiation.
 *   - WC_NO_CACHE_RESISTANT not defined. It turns off sp_int.c's
 *     constant-address exponentiation and compiles out aes.c's masked
 *     GetTable lookups (and with them WOLFSSL_AES_TOUCH_LINES).
 *   - WOLFSSL_AES_TOUCH_LINES defined and WC_CACHE_LINE_SZ == 64. AES runs
 *     as software T-tables (libwolfcrypt is built -mgeneral-regs-only);
 *     TOUCH_LINES makes every table lookup read one word from each 64-byte
 *     line of the table, masked, so the lines touched do not depend on the
 *     key or data. 64 is the A76/A78AE line and matches the 64-byte table
 *     alignment patched into aes.c (checked on the linked image by
 *     scripts/check-wolfcrypt-harden.sh --elf).
 *   - TFM_TIMING_RESISTANT, ECC_TIMING_RESISTANT and WC_RSA_BLINDING
 *     defined: the options wolfSSL's ./configure sets by default
 *     ("harden"). They guard no code compiled today: TFM_TIMING_RESISTANT
 *     is tested only by fast-math (USE_FAST_MATH) and RSA non-blocking, and
 *     NO_RSA, NO_DH and NO_ECC are set. They are required so that a later
 *     switch to fast-math, or enabling RSA, DH or the NIST curves, cannot
 *     bring in the unhardened variants.
 *   - A real RNG: blinding and key generation draw from it. HAVE_HASHDRBG,
 *     no WC_NO_RNG, the seed hook CUSTOM_RAND_GENERATE_SEED (SLM-OS's
 *     rng_get_bytes, kernel/net/ssh/wolf_os.c), and no
 *     CUSTOM_RAND_GENERATE_BLOCK, which would replace the DRBG's output
 *     with the hook's (random.c wc_RNG_GenerateBlock).
 */

#ifndef SLMOS_WOLFCRYPT_HARDEN_H
#define SLMOS_WOLFCRYPT_HARDEN_H

#include <wolfssl/wolfcrypt/settings.h>

#if defined(WC_NO_HARDEN)
#error "#1559: WC_NO_HARDEN is defined; it selects variable-time code (see kernel/lib/wolfcrypt/slmos_harden.h)"
#endif

#if defined(WC_NO_CACHE_RESISTANT)
#error "#1559: WC_NO_CACHE_RESISTANT is defined; wolfCrypt must keep its constant-address and masked table code"
#endif

#if !defined(WOLFSSL_AES_TOUCH_LINES)
#error "#1559: WOLFSSL_AES_TOUCH_LINES is not defined; AES table lookups must touch every cache line"
#endif

#if !defined(WC_CACHE_LINE_SZ) || (WC_CACHE_LINE_SZ != 64)
#error "#1559: WC_CACHE_LINE_SZ must be 64 (the A76/A78AE line and aes.c's table alignment)"
#endif

#if defined(SLMOS_AES_TABLE_ALIGN)
#error "#1559: SLMOS_AES_TABLE_ALIGN must not be set from settings or flags; aes.c fixes it at 64"
#endif

#if !defined(TFM_TIMING_RESISTANT)
#error "#1559: TFM_TIMING_RESISTANT is not defined"
#endif

#if !defined(ECC_TIMING_RESISTANT)
#error "#1559: ECC_TIMING_RESISTANT is not defined"
#endif

#if !defined(WC_RSA_BLINDING)
#error "#1559: WC_RSA_BLINDING is not defined"
#endif

#if defined(WC_NO_RNG)
#error "#1559: WC_NO_RNG is defined; blinding and key generation need wolfCrypt's RNG"
#endif

#if !defined(HAVE_HASHDRBG)
#error "#1559: HAVE_HASHDRBG is not defined; wolfCrypt is built without its Hash-DRBG"
#endif

#if !defined(CUSTOM_RAND_GENERATE_SEED)
#error "#1559: CUSTOM_RAND_GENERATE_SEED is not defined; the DRBG must be seeded from SLM-OS rng_get_bytes"
#endif

#if defined(CUSTOM_RAND_GENERATE_BLOCK)
#error "#1559: CUSTOM_RAND_GENERATE_BLOCK is defined; it bypasses the Hash-DRBG"
#endif

#endif /* SLMOS_WOLFCRYPT_HARDEN_H */
