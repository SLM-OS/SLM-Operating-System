# wolfCrypt — vendored

Source: github.com/wolfSSL/wolfssl, tag **v5.7.4-stable**.
License: GPL-2.0 (commercial license also available from wolfSSL Inc.).
See `LICENSE` in this directory.

## Scope

Compiled only when `NET_SSHD=ON`. Provides the crypto primitives
that wolfSSH (one directory over) consumes:

- Curve25519 key agreement (`curve25519-sha256` KEX)
- Ed25519 signatures (host keys)
- AES: the SSH ciphers wolfSSH 1.4.18 offers (AES-GCM, AES-CTR and
  AES-CBC, 128/192/256), software T-table AES hardened with
  `WOLFSSL_AES_TOUCH_LINES` (#1559, `docs/security.md`)
- SHA-256, HMAC-SHA-256
- HKDF / scrypt (KDF for #199d password hashing)
- Crypto-quality RNG (wolfCrypt RNG, seeded by SLM-OS `rng_get_bytes`)

ChaCha20 and Poly1305 are compiled in but wolfSSH 1.4.18 does not offer
them as a cipher. Everything else — RSA, DH, ECC NIST curves, 3DES,
MD5/SHA-1 beyond the wolfSSH-required surface, TLS — is compiled out via
`user_settings.h`.

## Files vendored

Source files in `src/` are the minimum subset wolfSSH 1.4.18 + the
above primitives reach at runtime. `include/wolfssl/` is mirrored as
expected by upstream includes (e.g. `#include <wolfssl/wolfcrypt/sha256.h>`).

Upstream paths follow `wolfssl/wolfssl/wolfcrypt/*.h` and
`wolfssl/wolfcrypt/src/*.c`. The repository preserves that layout so
diffs against upstream stay readable.

## How to refresh

```
# Fetch the new tag into ~/slmos-ref/wolfssl
git -C ~/slmos-ref/wolfssl fetch --tags
git -C ~/slmos-ref/wolfssl checkout v<new-tag>
# Re-run scripts/refresh-wolfcrypt.sh (TODO: written alongside the
# follow-up that lands actual wolfSSH compilation).
```

## SLM-OS local changes

Local modifications are confined to the files below. Each patch
against an upstream source is listed with its rationale, its guard and
an upstream-ticket reference; re-apply every one on a version bump.

SLM-OS files, not shipped upstream:

- `user_settings.h` (this directory) — SLM-OS feature config.
- `slmos_harden.h` (this directory) and `src/slmos_harden_check.c`
  (#1559) — the build-time hardening check: an `#error` for each
  required option (no `WC_NO_HARDEN` / `WC_NO_CACHE_RESISTANT`,
  `WOLFSSL_AES_TOUCH_LINES` with `WC_CACHE_LINE_SZ 64`, the timing
  options, the seeded Hash-DRBG). `slmos_harden_check.c` is in
  `WOLFCRYPT_SOURCES` (`CMakeLists.txt`), so libwolfcrypt compiles it
  with its own flags; `scripts/check-wolfcrypt-harden.sh` compiles it
  in every `make test`. Keep both, and the `WOLFCRYPT_SOURCES` entry,
  on a refresh.
- The integration shims under `kernel/net/ssh/` and
  `kernel/include/rng.h` — pure SLM-OS code, no upstream modifications.

Patches to upstream sources:

- **`src/aes.c`: 64-byte alignment of the AES lookup tables (#1559).**
  `SLMOS_AES_TABLE_ALIGN` is defined as 64 above the tables (an
  `#error` there and in `slmos_harden.h` refuses a definition from
  anywhere else), and `XALIGNED(SLMOS_AES_TABLE_ALIGN)`
  is added to the declarations of `Te`, `Td`, `Td4` and `Tsbox` (the
  block comment above them is marked `SLM-OS (#1559)`). Rationale: `WOLFSSL_AES_TOUCH_LINES` reads
  one word from each 64-byte line of a table, which hides the index
  only if the table starts on a line; upstream gives the tables no
  alignment (`Te` sat 24 bytes past a line in the Pi 5 and Jetson
  images), so a table spanned 17 lines and the lines touched depended on
  the index's low bits. Guard: every NET_SSHD=ON link runs
  `scripts/check-wolfcrypt-harden.sh --elf slmos.elf` (POST_BUILD step
  in `CMakeLists.txt`), which fails the build and deletes `slmos.elf`
  and `slmos.bin` unless the linked tables are 64-byte aligned, so a
  refresh that drops the patch cannot produce an image. On a version
  bump: re-add the `SLMOS_AES_TABLE_ALIGN` block and the four
  `XALIGNED(...)` attributes (search for `SLMOS_AES_TABLE_ALIGN` in the
  old file: it finds the block and all four attributes), unless
  upstream now aligns the tables itself. Upstream ticket: none filed.
