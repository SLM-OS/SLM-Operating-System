/*
 * slmos_harden.h - build-time check that wolfCrypt keeps its timing and
 * side-channel hardening (#1559).
 *
 * Include after <wolfssl/wolfcrypt/settings.h> (it includes it itself), so
 * every check sees the final configuration: user_settings.h plus whatever
 * settings.h derives from it. It is compiled:
 *
 *   - into libwolfcrypt itself (slmos_harden_check.c, in WOLFCRYPT_SOURCES),
 *     with the library's own compile line, so a NET_SSHD=ON image cannot be
 *     built with a configuration that fails it;
 *   - on every `make test` by scripts/check-wolfcrypt-harden.sh
 *     (`make check-wolfcrypt-harden`), which needs no NET_SSHD build.
 *
 * What it requires, and why (user_settings.h has the same list):
 *
 *   - WC_NO_HARDEN not defined. It selects the non-constant-time modular
 *     exponentiation in sp_int.c and silences settings.h's "harden" warning.
 *   - WC_NO_CACHE_RESISTANT not defined. It turns off the cache-resistant
 *     table reads in aes.c and the constant-address selects in sp_int.c,
 *     wolfmath.c and coding.c.
 *   - TFM_TIMING_RESISTANT, ECC_TIMING_RESISTANT and WC_RSA_BLINDING
 *     defined: the three options wolfSSL's ./configure sets by default
 *     ("harden"). With NO_RSA, NO_DH and NO_ECC they guard no code linked
 *     today; they are required so that enabling RSA, DH or the NIST curves
 *     later cannot bring in the unhardened variants.
 *   - A real RNG: blinding and key generation draw from it. HAVE_HASHDRBG,
 *     no WC_NO_RNG, and the seed hook CUSTOM_RAND_GENERATE_SEED (SLM-OS's
 *     rng_get_bytes, kernel/net/ssh/wolf_os.c).
 */

#ifndef SLMOS_WOLFCRYPT_HARDEN_H
#define SLMOS_WOLFCRYPT_HARDEN_H

#include <wolfssl/wolfcrypt/settings.h>

#if defined(WC_NO_HARDEN)
#error "#1559: WC_NO_HARDEN is defined; wolfCrypt must be built hardened (see kernel/lib/wolfcrypt/slmos_harden.h)"
#endif

#if defined(WC_NO_CACHE_RESISTANT)
#error "#1559: WC_NO_CACHE_RESISTANT is defined; wolfCrypt must keep its cache-resistant table reads"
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

#if defined(WC_NO_RNG) || !defined(HAVE_HASHDRBG)
#error "#1559: wolfCrypt is built without its Hash-DRBG; blinding and key generation need it"
#endif

#if !defined(CUSTOM_RAND_GENERATE_SEED)
#error "#1559: CUSTOM_RAND_GENERATE_SEED is not defined; the DRBG must be seeded from SLM-OS rng_get_bytes"
#endif

#endif /* SLMOS_WOLFCRYPT_HARDEN_H */
