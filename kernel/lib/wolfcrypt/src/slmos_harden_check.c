/*
 * slmos_harden_check.c - SLM-OS file (not upstream wolfSSL).
 *
 * Compiles kernel/lib/wolfcrypt/slmos_harden.h with libwolfcrypt's own
 * compile line, so a NET_SSHD=ON build stops with an #error if wolfCrypt's
 * timing and side-channel hardening is turned off (#1559). No code.
 */

#include <wolfssl/wolfcrypt/settings.h>

#include "slmos_harden.h"

/* An empty translation unit is not ISO C. */
typedef int slmos_wolfcrypt_harden_checked;
