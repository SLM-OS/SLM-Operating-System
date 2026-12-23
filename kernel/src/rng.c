/*
 * rng.c - Crypto-quality RNG for SLM-OS (common path).
 *
 * See `kernel/include/rng.h` for the API contract.
 *
 * Design at a glance:
 *
 *   - rng_init probes for an architectural TRNG (rng_arch_probe).
 *     On success, the TRNG is the primary source. On failure, the
 *     jitter pool is the primary source.
 *
 *   - The jitter pool is a SHA-256-mixed entropy accumulator:
 *
 *         pool = SHA-256(pool || material)
 *
 *     where `material` at boot time is DTB /chosen entropy + a
 *     short CNTPCT-jitter capture, and at runtime is a CNTPCT
 *     sample folded in on every output call.
 *
 *   - Output bytes come from a SHA-256 squeeze:
 *
 *         block = SHA-256(pool || counter); counter += 1
 *
 *     Counter never wraps in any realistic boot (64-bit) and is
 *     re-seeded with fresh CNTPCT delta every JITTER_RESEED_PERIOD
 *     bytes to bound state compromise after a long boot.
 *
 *   - The TRNG path delegates to rng_arch_read which retries the
 *     underlying instruction up to a per-call budget (#199e audit
 *     uses this to catch RDRAND stuck-state). On exhaustion, the
 *     common path degrades to the jitter pool for that call AND
 *     increments hw_degrade_events so the operator can correlate
 *     during the entropy audit.
 *
 *   - All state lives in this TU. No PMM allocation, no locks beyond
 *     IRQ-disable on the multi-byte fields. SSH handshake consumes
 *     ~600 bytes per session and is single-threaded inside the
 *     wolfSSH callback, so the IRQ-disable interval is microseconds.
 */

#include "rng.h"

#include "boot_entropy.h"
#include "dtb.h"
#include "sha256.h"
#include "spinlock.h"
#include "string.h"
#include "timer.h"
#include "uart.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Mix a fresh CNTPCT sample into the jitter pool every N output bytes.
 * 4 KB picks up at least 32 timer ticks of jitter even at the slowest
 * supported counter rate (Pi 5 ~54 MHz, Jetson ~31.25 MHz). Tuned to
 * be cheap (~one SHA-256 compress per 4 KB) while still guaranteeing
 * forward-secrecy improves on every page-sized request. */
#define RNG_JITTER_RESEED_BYTES   4096u

/* RNG_TRNG_RETRY_BUDGET lives in <rng.h> so both arch impls share the
 * same constant. */

static DEFINE_SPINLOCK(g_rng_lock);
static enum rng_source       g_active   = RNG_SOURCE_NONE;
static enum rng_source       g_forced   = RNG_SOURCE_NONE;
static bool                  g_inited;

/* What rng_init found (#1648). Set under g_rng_lock by rng_init, and
 * changed after that only by the TRNG demotion in rng_get_bytes (also
 * under g_rng_lock), which clears trng, sets trng_failed and lowers
 * g_boot_entropy. Readers (rng_boot_entropy, rng_boot_seeds) take no
 * lock: g_boot_entropy is one aligned word, read as the old or the new
 * class, and a torn copy of g_boot_seeds can only mix the before and
 * after values of the two TRNG flags, which feed diagnostics only (the
 * gate reads g_boot_entropy). */
static struct rng_boot_seeds g_boot_seeds;
static enum rng_boot_entropy g_boot_entropy = RNG_BOOT_ENTROPY_UNKNOWN;
#if defined(ENABLE_BOOT_TESTS)
static volatile bool         g_force_jitter_only;
#endif

/* Jitter pool. Updated under g_rng_lock. */
static uint8_t               g_pool[SHA256_DIGEST_LEN];
static uint64_t              g_counter;
static uint64_t              g_bytes_since_reseed;

/* Test injection buffer — when non-empty, rng_get_bytes pulls from
 * this *for the next call only*, regardless of active source. Used
 * by the unit tests to drive deterministic vectors through the
 * shared output path. */
static const uint8_t        *g_inject_buf;
static size_t                g_inject_len;
static size_t                g_inject_pos;

/* Counters surfaced via rng_get_stats. */
static volatile uint64_t     g_bytes_served;
static volatile uint64_t     g_hw_calls;
static volatile uint64_t     g_hw_failures;
static volatile uint64_t     g_hw_degrade_events;
static volatile uint64_t     g_jitter_reseeds;

/* ---------------------------------------------------------------- */
/* Jitter pool primitives                                            */
/* ---------------------------------------------------------------- */

/*
 * Absorb `len` bytes of new material into the pool:
 *
 *     pool = SHA-256(pool || material)
 *
 * Caller holds g_rng_lock.
 */
static void pool_absorb(const void *material, size_t len)
{
    struct sha256_ctx ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, g_pool, sizeof(g_pool));
    sha256_update(&ctx, material, len);
    sha256_final(&ctx, g_pool);
}

/*
 * Squeeze one 32-byte block out of the pool:
 *
 *     block = SHA-256(pool || counter); counter += 1
 *
 * The pool itself is NOT updated (that would consume one entropy
 * step per output block — instead we re-seed periodically via
 * pool_reseed_from_jitter). Caller holds g_rng_lock.
 */
static void pool_squeeze_block(uint8_t out[SHA256_DIGEST_LEN])
{
    struct sha256_ctx ctx;
    uint8_t           counter_be[8];

    /* counter as big-endian eight bytes — matches OpenSSL's HMAC-DRBG
     * convention and is easier to inspect in hex dumps. */
    for (size_t i = 0; i < 8u; i++) {
        counter_be[i] = (uint8_t)(g_counter >> (56 - (8u * i)));
    }

    sha256_init(&ctx);
    sha256_update(&ctx, g_pool, sizeof(g_pool));
    sha256_update(&ctx, counter_be, sizeof(counter_be));
    sha256_final(&ctx, out);

    g_counter++;
}

/*
 * Pull a fresh CNTPCT timestamp delta and absorb it into the pool.
 * Done at init time (multi-sample bootstrap) and periodically during
 * runtime output. Caller holds g_rng_lock.
 */
static void pool_reseed_from_jitter(void)
{
    /* Two back-to-back reads — the low bits of the delta carry the
     * jitter, which is the entropy we actually want from this source.
     * Higher bits are predictable from boot uptime. */
    uint64_t a = timer_get_count();
    /* A short busy wait keeps the two samples far enough apart on
     * platforms with very fine-grained counters that two consecutive
     * reads would return the same value (Jetson CNTPCT @ 31.25 MHz =
     * 32 ns per tick — fine on QEMU TCG too). */
    for (volatile int i = 0; i < 64; i++) {
        __asm__ volatile("");
    }
    uint64_t b = timer_get_count();

    uint64_t sample[2] = { a, b };
    pool_absorb(sample, sizeof(sample));
    g_jitter_reseeds++;
}

/*
 * Output `len` bytes from the jitter source.
 */
static int jitter_read_locked(uint8_t *buf, size_t len)
{
    size_t off = 0;
    while (off < len) {
        if (g_bytes_since_reseed >= RNG_JITTER_RESEED_BYTES) {
            pool_reseed_from_jitter();
            g_bytes_since_reseed = 0;
        }

        uint8_t block[SHA256_DIGEST_LEN];
        pool_squeeze_block(block);

        size_t take = len - off;
        if (take > sizeof(block)) take = sizeof(block);

        for (size_t i = 0; i < take; i++) {
            buf[off + i] = block[i];
        }
        off += take;
        g_bytes_since_reseed += take;

        /* Wipe the block from the stack frame before the next iter.
         * secure_zero uses a volatile pointer so the optimiser cannot
         * elide the writes — a plain `memset` or hand loop on
         * about-to-go-out-of-scope storage is dead-store-eliminated
         * under -O2. */
        secure_zero(block, sizeof(block));
    }
    return 0;
}

/* ---------------------------------------------------------------- */
/* Init + DTB seed mix                                               */
/* ---------------------------------------------------------------- */

/*
 * Absorb a boot entropy record's seed (#1308, boot_entropy.h) and wipe
 * the record, whether or not it held one, so the bytes don't stay in
 * .data. Returns the bytes absorbed.
 */
static size_t absorb_boot_record_locked(volatile struct boot_entropy_record *rec,
                                        size_t *out_credit)
{
    uint8_t seed[BOOT_ENTROPY_MAX];
    size_t n = boot_entropy_copy(rec, seed, sizeof(seed));
    if (n > 0u) {
        pool_absorb(seed, n);
    }
    /* #1648: credited only if the firmware gave something other than
     * zeros; checked before the bytes are wiped. */
    if (out_credit != NULL) {
        *out_credit = rng_seed_credit(seed, n);
    }
    secure_zero(seed, sizeof(seed));
    boot_entropy_wipe(rec);
    return n;
}

/*
 * Boot-time entropy mix:
 *
 *   - DTB /chosen rng-seed (at most 64 B kept: the Pi 5 firmware
 *     supplies 64 B, QEMU 8.2 virt 32 B; the Jetson's UEFI DTB has
 *     none). On QEMU the blob comes from dtb_qemu_find_boot_blob, since
 *     QEMU enters an ELF with x0 = 0 (#1788).
 *   - DTB /chosen kaslr-seed (at most 16 B kept; Pi 5 and QEMU 8 B).
 *   - The UEFI stub's EFI_RNG_PROTOCOL seed (32 B, boot_entropy.h), on a
 *     UEFI-direct boot whose firmware offers the protocol (#1308); that
 *     boot's firmware DTB carries neither /chosen seed. Wiped once read.
 *   - 8 CNTPCT delta samples captured back-to-back.
 *   - A boot constant so two boots with identical timing still
 *     differ in pool state.
 *
 * Reports per-source byte counts in `out` so the caller can surface
 * them in the boot banner — easier to diagnose firmware regressions
 * (e.g. Pi 5 EEPROM updates have been observed to drop rng-seed while
 * keeping kaslr-seed) — and the bytes credited as entropy (#1648): a
 * source whose bytes are all zero is absorbed but credited 0.
 *
 * The jitter samples are absorbed unconditionally regardless of
 * firmware contribution.
 */
static void mix_boot_entropy_locked(struct rng_boot_seeds *out)
{
    const dtb_chosen_t *ch = dtb_get_chosen();
    if (ch != NULL) {
        if (ch->rng_seed_len > 0u && ch->rng_seed_len <= sizeof(ch->rng_seed)) {
            pool_absorb(ch->rng_seed, ch->rng_seed_len);
            out->rng_seed_bytes  = ch->rng_seed_len;
            out->rng_seed_credit = rng_seed_credit(ch->rng_seed, ch->rng_seed_len);
        }
        if (ch->kaslr_seed_len > 0u && ch->kaslr_seed_len <= sizeof(ch->kaslr_seed)) {
            pool_absorb(ch->kaslr_seed, ch->kaslr_seed_len);
            out->kaslr_seed_bytes  = ch->kaslr_seed_len;
            out->kaslr_seed_credit = rng_seed_credit(ch->kaslr_seed, ch->kaslr_seed_len);
        }
    }

    /* #1308: the UEFI stub's seed. */
    out->efi_seed_bytes = absorb_boot_record_locked(&slmos_boot_entropy,
                                                    &out->efi_seed_credit);

    /* Capture some CNTPCT-jitter samples regardless of firmware
     * contribution. On QEMU TCG these are quasi-deterministic but
     * the timing of the busy-wait loop on the host machine still
     * varies boot-to-boot enough to matter. */
    for (int i = 0; i < 8; i++) {
        pool_reseed_from_jitter();
    }

    /* Boot tag — keeps two consecutive identical boots distinguishable
     * in the pool. Eight bytes of "I was here". */
    const uint8_t tag[] = { 'S', 'L', 'M', 'O', 'S', '/', 'r', 'n' };
    pool_absorb(tag, sizeof(tag));
}

int rng_init(void)
{
    irq_flags_t flags = spin_lock_irqsave(&g_rng_lock);

    if (g_inited) {
        spin_unlock_irqrestore(&g_rng_lock, flags);
        return rng_boot_entropy_ok() ? 0 : -1;
    }

    /* Bootstrap the jitter pool unconditionally — it's the floor source
     * even when TRNG is available, used both as fallback and as
     * additional entropy mixed into the boot banner. */
    memset(&g_boot_seeds, 0, sizeof(g_boot_seeds));
    mix_boot_entropy_locked(&g_boot_seeds);
    const size_t rng_seed_bytes   = g_boot_seeds.rng_seed_bytes;
    const size_t kaslr_seed_bytes = g_boot_seeds.kaslr_seed_bytes;
    const size_t efi_seed_bytes   = g_boot_seeds.efi_seed_bytes;

    /* Probe for hardware TRNG. */
    enum rng_source probed = rng_arch_probe();
    g_active = (probed == RNG_SOURCE_NONE) ? RNG_SOURCE_JITTER : probed;

    g_boot_seeds.efi_status = boot_entropy_status_name(slmos_boot_entropy.status);
    g_boot_seeds.trng = (g_active == RNG_SOURCE_RNDR ||
                         g_active == RNG_SOURCE_RDRAND);
    g_boot_entropy = rng_classify_boot_entropy(&g_boot_seeds);

    g_inited = true;
    spin_unlock_irqrestore(&g_rng_lock, flags);

    /* efi_rng: the UEFI stub's EFI_RNG_PROTOCOL seed (#1308), as a byte
     * count, or "n/a" (not a UEFI-direct boot), "absent" (no protocol)
     * or "failed" (GetRNG error). */
    if (efi_seed_bytes > 0u) {
        uart_printf("[RNG] init: source=%s rng_seed=%uB kaslr_seed=%uB efi_rng=%uB\r\n",
                    rng_source_name(g_active),
                    (unsigned)rng_seed_bytes,
                    (unsigned)kaslr_seed_bytes,
                    (unsigned)efi_seed_bytes);
    } else {
        uart_printf("[RNG] init: source=%s rng_seed=%uB kaslr_seed=%uB efi_rng=%s\r\n",
                    rng_source_name(g_active),
                    (unsigned)rng_seed_bytes,
                    (unsigned)kaslr_seed_bytes,
                    boot_entropy_status_name(slmos_boot_entropy.status));
    }
    /* #1648: the class, and the seed bytes credited (an all-zero source
     * counts 0) against the RNG_BOOT_SEED_MIN_BYTES a seeded boot needs. */
    uart_printf("[RNG] boot entropy: %s (credited seed bytes %u of %u needed)\r\n",
                rng_boot_entropy_name(g_boot_entropy),
                (unsigned)(g_boot_seeds.rng_seed_credit +
                           g_boot_seeds.kaslr_seed_credit +
                           g_boot_seeds.efi_seed_credit),
                (unsigned)RNG_BOOT_SEED_MIN_BYTES);
    /* rng_init's contract (rng.h): 0 when the boot's class is seeded
     * (TRNG or FIRMWARE_SEED), -1 when it is jitter-only. */
    return rng_boot_entropy_ok() ? 0 : -1;
}

/* ---------------------------------------------------------------- */
/* Public API                                                        */
/* ---------------------------------------------------------------- */

int rng_get_bytes(uint8_t *buf, size_t len)
{
    if (buf == NULL) return -1;
    if (len == 0u)   return -1;

    irq_flags_t flags = spin_lock_irqsave(&g_rng_lock);

    if (!g_inited) {
        spin_unlock_irqrestore(&g_rng_lock, flags);
        return -1;
    }

    /* Test injection takes precedence so unit tests can drive
     * deterministic vectors through the output path without having
     * to stub out the arch hooks individually. Drains the injection
     * buffer and falls through to the live source for any tail. */
    if (g_inject_buf != NULL && g_inject_pos < g_inject_len) {
        size_t avail = g_inject_len - g_inject_pos;
        size_t take = (avail < len) ? avail : len;
        for (size_t i = 0; i < take; i++) {
            buf[i] = g_inject_buf[g_inject_pos + i];
        }
        g_inject_pos += take;
        g_bytes_served += take;
        if (take == len) {
            spin_unlock_irqrestore(&g_rng_lock, flags);
            return 0;
        }
        buf += take;
        len -= take;
    }

    enum rng_source use = (g_forced == RNG_SOURCE_NONE) ? g_active : g_forced;

    int rc = -1;
    if (use == RNG_SOURCE_RNDR || use == RNG_SOURCE_RDRAND) {
        g_hw_calls++;
        rc = rng_arch_read(buf, len);
        if (rc != 0) {
            g_hw_failures++;
            g_hw_degrade_events++;
            /* #1648: a TRNG that failed a read no longer counts as one.
             * Only the probed TRNG demotes the class (a forced source in
             * a test kernel does not); the class then rests on the
             * credited firmware seeds alone. A plain word store: readers
             * of g_boot_entropy see the old or the new class. */
            if (use == g_active && g_boot_seeds.trng) {
                g_boot_seeds.trng = false;
                g_boot_seeds.trng_failed = true;
                g_boot_entropy = rng_class_after_trng_failure(&g_boot_seeds);
            }
            /* Fall back to jitter on TRNG failure. Pool is always
             * available as the floor source. */
            rc = jitter_read_locked(buf, len);
        }
    } else {
        rc = jitter_read_locked(buf, len);
    }

    if (rc == 0) {
        g_bytes_served += len;
    }

    spin_unlock_irqrestore(&g_rng_lock, flags);
    return rc;
}

uint32_t rng_get_u32(void)
{
    uint8_t bytes[4];
    if (rng_get_bytes(bytes, sizeof(bytes)) != 0) {
        return 0u;
    }
    return ((uint32_t)bytes[0])       |
           ((uint32_t)bytes[1] << 8)  |
           ((uint32_t)bytes[2] << 16) |
           ((uint32_t)bytes[3] << 24);
}

enum rng_source rng_active_source(void)
{
    return g_active;
}

const char *rng_source_name(enum rng_source s)
{
    switch (s) {
    case RNG_SOURCE_RNDR:   return "RNDR";
    case RNG_SOURCE_RDRAND: return "RDRAND";
    case RNG_SOURCE_JITTER: return "jitter";
    case RNG_SOURCE_NONE:
    default:                return "none";
    }
}

bool rng_has_trng(void)
{
    return g_active == RNG_SOURCE_RNDR || g_active == RNG_SOURCE_RDRAND;
}

/* ---------------------------------------------------------------- */
/* Boot entropy class (#1648)                                        */
/* ---------------------------------------------------------------- */

enum rng_boot_entropy rng_classify_boot_entropy(const struct rng_boot_seeds *s)
{
    if (s == NULL) {
        return RNG_BOOT_ENTROPY_UNKNOWN;
    }
    if (s->trng) {
        return RNG_BOOT_ENTROPY_TRNG;
    }
    /* Credited bytes only (all-zero sources count 0), and enough of them:
     * a present but worthless seed must not pass (#1648 review B1). */
    size_t credited = s->rng_seed_credit + s->kaslr_seed_credit +
                      s->efi_seed_credit;
    if (credited >= RNG_BOOT_SEED_MIN_BYTES) {
        return RNG_BOOT_ENTROPY_FIRMWARE_SEED;
    }
    return RNG_BOOT_ENTROPY_JITTER_ONLY;
}

size_t rng_seed_credit(const uint8_t *bytes, size_t len)
{
    if (bytes == NULL) return 0u;
    for (size_t i = 0; i < len; i++) {
        if (bytes[i] != 0u) {
            return len;
        }
    }
    return 0u;
}

enum rng_boot_entropy rng_class_after_trng_failure(const struct rng_boot_seeds *s)
{
    if (s == NULL) return RNG_BOOT_ENTROPY_UNKNOWN;
    struct rng_boot_seeds t = *s;
    t.trng = false;
    return rng_classify_boot_entropy(&t);
}

const char *rng_expected_seed_source(void)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    return "UEFI EFI_RNG_PROTOCOL";
#elif defined(PLATFORM_X86_64)
    return "RDRAND";
#else
    /* Pi 5 firmware and QEMU virt both fill /chosen/rng-seed. */
    return "DTB /chosen/rng-seed";
#endif
}

enum rng_boot_entropy rng_boot_entropy(void)
{
#if defined(ENABLE_BOOT_TESTS)
    if (g_force_jitter_only) {
        return RNG_BOOT_ENTROPY_JITTER_ONLY;
    }
#endif
    return g_boot_entropy;
}

bool rng_boot_entropy_ok(void)
{
    enum rng_boot_entropy e = rng_boot_entropy();
    return e == RNG_BOOT_ENTROPY_TRNG || e == RNG_BOOT_ENTROPY_FIRMWARE_SEED;
}

const char *rng_boot_entropy_name(enum rng_boot_entropy e)
{
    switch (e) {
    case RNG_BOOT_ENTROPY_TRNG:          return "hardware TRNG";
    case RNG_BOOT_ENTROPY_FIRMWARE_SEED: return "firmware seed";
    case RNG_BOOT_ENTROPY_JITTER_ONLY:   return "jitter-only";
    case RNG_BOOT_ENTROPY_UNKNOWN:
    default:                             return "RNG not initialised (rng_init has not run)";
    }
}

void rng_boot_seeds(struct rng_boot_seeds *out)
{
    if (out == NULL) return;
    *out = g_boot_seeds;
    if (out->efi_status == NULL) {
        out->efi_status = "n/a";
    }
}

size_t rng_format_entropy_refusal(char *buf, size_t cap, const char *what,
                                  enum rng_boot_entropy cls,
                                  const struct rng_boot_seeds *s,
                                  const char *expected)
{
    if (buf == NULL || cap == 0u) return 0u;
    if (what == NULL) what = "this";
    int n;
    if (cls == RNG_BOOT_ENTROPY_UNKNOWN || s == NULL) {
        n = uart_snprintf(buf, cap,
                          "[RNG] refusing %s: the RNG is not initialised "
                          "(rng_init has not run); see docs/security.md "
                          "\"Jitter-only boots\" (#1648)\r\n", what);
    } else {
        /* When the expected source is the TRNG itself (x86-64 RDRAND),
         * "there is no hardware TRNG" would only repeat it. */
        const bool expected_is_trng =
            (expected != NULL && strcmp(expected, "RDRAND") == 0);
        const char *trng_note =
            s->trng_failed   ? " and the hardware TRNG failed a read" :
            expected_is_trng ? "" : " and there is no hardware TRNG";
        n = uart_snprintf(buf, cap,
                          "[RNG] refusing %s: boot entropy is jitter-only: %s is "
                          "missing or unusable (credited seed bytes: rng-seed %u, "
                          "kaslr-seed %u, EFI_RNG %u [efi_rng=%s]; %u needed)%s; "
                          "see docs/security.md \"Jitter-only boots\" (#1648)\r\n",
                          what, (expected != NULL) ? expected : "a firmware seed",
                          (unsigned)s->rng_seed_credit,
                          (unsigned)s->kaslr_seed_credit,
                          (unsigned)s->efi_seed_credit,
                          (s->efi_status != NULL) ? s->efi_status : "n/a",
                          (unsigned)RNG_BOOT_SEED_MIN_BYTES,
                          trng_note);
    }
    if (n < 0) {
        buf[0] = '\0';
        return 0u;
    }
    return ((size_t)n < cap) ? (size_t)n : cap - 1u;
}

bool rng_require_seeded_boot(const char *what)
{
    enum rng_boot_entropy cls = rng_boot_entropy();
    if (cls == RNG_BOOT_ENTROPY_TRNG || cls == RNG_BOOT_ENTROPY_FIRMWARE_SEED) {
        return true;
    }
    struct rng_boot_seeds s;
    char line[384];
    rng_boot_seeds(&s);
#if defined(ENABLE_BOOT_TESTS)
    if (g_force_jitter_only) {
        /* The forced class: report it as a boot without any source. */
        s.rng_seed_credit   = 0u;
        s.kaslr_seed_credit = 0u;
        s.efi_seed_credit   = 0u;
        s.trng              = false;
    }
#endif
    (void)rng_format_entropy_refusal(line, sizeof(line), what, cls, &s,
                                     rng_expected_seed_source());
    uart_puts(line);
    return false;
}

#if defined(ENABLE_BOOT_TESTS)
bool rng_test_force_jitter_only(bool on)
{
    bool prev = g_force_jitter_only;
    g_force_jitter_only = on;
    return prev;
}
#endif

void rng_get_stats(struct rng_stats *out)
{
    if (out == NULL) return;
    out->bytes_served      = g_bytes_served;
    out->hw_calls          = g_hw_calls;
    out->hw_failures       = g_hw_failures;
    out->hw_degrade_events = g_hw_degrade_events;
    out->jitter_reseeds    = g_jitter_reseeds;
}

#if defined(ENABLE_BOOT_TESTS)
enum rng_source rng_test_force_source(enum rng_source src)
{
    irq_flags_t flags = spin_lock_irqsave(&g_rng_lock);
    enum rng_source prev = g_forced;
    g_forced = src;
    spin_unlock_irqrestore(&g_rng_lock, flags);
    return prev;
}

size_t rng_test_inject_bytes(const uint8_t *bytes, size_t len)
{
    irq_flags_t flags = spin_lock_irqsave(&g_rng_lock);
    g_inject_buf = bytes;
    g_inject_len = (bytes == NULL) ? 0u : len;
    g_inject_pos = 0u;
    size_t accepted = g_inject_len;
    spin_unlock_irqrestore(&g_rng_lock, flags);
    return accepted;
}
#endif /* ENABLE_BOOT_TESTS */

size_t rng_test_absorb_boot_record(volatile struct boot_entropy_record *rec)
{
    irq_flags_t flags = spin_lock_irqsave(&g_rng_lock);
    size_t n = absorb_boot_record_locked(rec, NULL);
    spin_unlock_irqrestore(&g_rng_lock, flags);
    return n;
}

/* ---------------------------------------------------------------- */
/* Self-test                                                          */
/* ---------------------------------------------------------------- */

/*
 * Pull 4 KB and apply a chi-squared sanity check over the byte
 * histogram. The pass threshold is intentionally generous (the goal
 * is to catch failure modes like "all bytes zero" / "stuck state",
 * not to make a fine-grained entropy claim). #199e (#895) adds the
 * NIST SP800-90B battery against this same source.
 *
 * Critical value: with 4096 samples and 255 degrees of freedom, the
 * 99.9th-percentile chi-square is ~380 (uniform null hypothesis).
 * Our pass threshold is 600 — a sane RNG clears it by a wide margin,
 * a stuck RNG fails it spectacularly. The integer arithmetic here
 * keeps the math in fixed-point to avoid pulling soft-float; we
 * compute `sum_sq * 256` and compare against `(expected * 4096 * 256)
 * + threshold * (expected * 4096)`. Since `expected = 16` and we're
 * scaling everything by 256, the comparison is over integers up to
 * roughly 268 M — comfortably within uint64_t.
 */
int rng_selftest(char *reason, size_t reason_cap)
{
    enum {
        SAMPLES      = 4096,
        BINS         = 256,
        EXPECTED     = SAMPLES / BINS,         /* 16 */
        SCALE        = 256,                    /* fixed-point factor */
        FAIL_THRESH  = 600,                    /* chi-squared cutoff */
    };

    uint8_t  buf[SAMPLES];
    uint32_t hist[BINS];

    for (size_t i = 0; i < BINS; i++) {
        hist[i] = 0;
    }

    if (rng_get_bytes(buf, sizeof(buf)) != 0) {
        if (reason != NULL && reason_cap > 0u) {
            const char *m = "rng_get_bytes failed";
            size_t mn = 0;
            while (m[mn] != '\0' && (mn + 1u) < reason_cap) {
                reason[mn] = m[mn];
                mn++;
            }
            reason[mn] = '\0';
        }
        return -1;
    }

    for (size_t i = 0; i < SAMPLES; i++) {
        hist[buf[i]]++;
    }

    /* chi^2 = sum ((observed - expected)^2 / expected).
     *
     * To stay in integer math: compute SUM = sum (observed - expected)^2.
     * The chi^2 value is SUM / expected. Threshold check is therefore:
     *
     *      SUM > FAIL_THRESH * expected   ?
     *
     * No floats, no fixed-point gymnastics.
     */
    uint64_t sum_sq_dev = 0;
    for (size_t i = 0; i < BINS; i++) {
        int32_t  dev = (int32_t)hist[i] - (int32_t)EXPECTED;
        int64_t  sq  = (int64_t)dev * (int64_t)dev;
        sum_sq_dev += (uint64_t)sq;
    }

    uint64_t threshold = (uint64_t)FAIL_THRESH * (uint64_t)EXPECTED;
    if (sum_sq_dev > threshold) {
        if (reason != NULL && reason_cap > 0u) {
            /* "chi^2 too high: X > Y (source=Z)" — we can't depend on
             * snprintf here so the message is a short fixed prefix
             * and the operator can re-run with the diagnostic command
             * to get the numbers. */
            const char *m = "chi-squared above pass threshold";
            size_t mn = 0;
            while (m[mn] != '\0' && (mn + 1u) < reason_cap) {
                reason[mn] = m[mn];
                mn++;
            }
            reason[mn] = '\0';
        }
        return -2;
    }

    if (reason != NULL && reason_cap > 0u) reason[0] = '\0';
    return 0;
}
