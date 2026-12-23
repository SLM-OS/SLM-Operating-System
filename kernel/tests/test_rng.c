/*
 * test_rng.c — crypto-quality RNG regression coverage.
 *
 * Targets:
 *
 *   - rng_init runs without crashing on every platform (TRNG present
 *     or absent).
 *   - rng_get_bytes returns 0 and the buffer is no longer all-zero
 *     after a populated call.
 *   - Source dispatch: forcing RNG_SOURCE_JITTER produces output
 *     independent of any architectural TRNG state.
 *   - Test-injection path: rng_test_inject_bytes drains in order
 *     and falls through to the live source for the tail.
 *   - rng_selftest's chi-squared check fires on a stuck source
 *     (injected all-zero stream long enough to exhaust the buffer).
 *
 * Out of scope here: NIST SP800-90B battery (lands with #199e / #895
 * once the test infrastructure to run `ent`-equivalent off-target
 * exists). The chi-squared check inside the kernel is a sanity test
 * only; the audit happens off-target with much more data.
 */

#include "rng.h"
#include "unity.h"

#include <stdint.h>
#include <string.h>

/* Unity uses module-global setUp/tearDown shared across the whole
 * test_harness build. Per-test reset of force-source / injection
 * happens inline at the top of any test that touches them, and the
 * tests that don't touch them tolerate prior state. */
static void rng_test_reset_overrides(void)
{
    rng_test_force_source(RNG_SOURCE_NONE);
    rng_test_inject_bytes(NULL, 0);
}

static void test_init_returns_and_source_is_set(void)
{
    rng_test_reset_overrides();
    /* rng_init has already been called from kernel_main, so the
     * source must be one of the three live values. NONE would
     * indicate the init path silently exited without bootstrapping
     * the jitter pool — a regression. */
    enum rng_source s = rng_active_source();
    TEST_ASSERT_TRUE(s == RNG_SOURCE_RNDR ||
                     s == RNG_SOURCE_RDRAND ||
                     s == RNG_SOURCE_JITTER);
}

static void test_get_bytes_produces_nonzero_output(void)
{
    rng_test_reset_overrides();
    uint8_t buf[64];
    memset(buf, 0, sizeof(buf));

    int rc = rng_get_bytes(buf, sizeof(buf));
    TEST_ASSERT_EQUAL_INT(0, rc);

    /* Probability that 64 bytes from a sane source are all zero
     * is ~2^-512. Failure here is a real signal. */
    int nonzero = 0;
    for (size_t i = 0; i < sizeof(buf); i++) {
        if (buf[i] != 0u) { nonzero = 1; break; }
    }
    TEST_ASSERT_EQUAL_INT(1, nonzero);
}

static void test_get_bytes_rejects_bad_args(void)
{
    rng_test_reset_overrides();
    uint8_t buf[8];
    TEST_ASSERT_NOT_EQUAL(0, rng_get_bytes(NULL, sizeof(buf)));
    TEST_ASSERT_NOT_EQUAL(0, rng_get_bytes(buf, 0u));
}

static void test_force_jitter_source(void)
{
    rng_test_reset_overrides();
    /* Force the jitter path; even on a Jetson with RNDR live, the
     * output must come from the SHA-256 pool. We don't assert anything
     * about the byte distribution here — that's covered by the
     * selftest path — but a non-zero return + non-all-zero buffer is
     * a clean dispatch check. */
    enum rng_source prev = rng_test_force_source(RNG_SOURCE_JITTER);

    uint8_t buf[64];
    memset(buf, 0, sizeof(buf));
    TEST_ASSERT_EQUAL_INT(0, rng_get_bytes(buf, sizeof(buf)));

    int all_zero = 1;
    for (size_t i = 0; i < sizeof(buf); i++) {
        if (buf[i] != 0u) { all_zero = 0; break; }
    }
    TEST_ASSERT_EQUAL_INT(0, all_zero);

    /* Restore. */
    (void)rng_test_force_source(prev);
}

static void test_inject_drains_then_falls_through(void)
{
    rng_test_reset_overrides();
    static const uint8_t pattern[] = {
        0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x11, 0x22,
    };
    size_t accepted = rng_test_inject_bytes(pattern, sizeof(pattern));
    TEST_ASSERT_EQUAL_UINT(sizeof(pattern), accepted);

    uint8_t buf[16];
    memset(buf, 0, sizeof(buf));
    TEST_ASSERT_EQUAL_INT(0, rng_get_bytes(buf, sizeof(buf)));

    /* First 8 bytes match the injected pattern. */
    TEST_ASSERT_EQUAL_MEMORY(pattern, buf, sizeof(pattern));

    /* Remaining 8 bytes came from the live source. Not all zero,
     * with overwhelming probability. */
    int tail_nonzero = 0;
    for (size_t i = sizeof(pattern); i < sizeof(buf); i++) {
        if (buf[i] != 0u) { tail_nonzero = 1; break; }
    }
    TEST_ASSERT_EQUAL_INT(1, tail_nonzero);
}

static void test_selftest_passes_on_live_source(void)
{
    rng_test_reset_overrides();
    char reason[80] = {0};
    int rc = rng_selftest(reason, sizeof(reason));
    if (rc != 0) {
        /* Surface the reason in the failure message — Unity captures
         * the assertion site, the reason gives the operator a hint
         * about which check fired. */
        TEST_FAIL_MESSAGE(reason[0] != '\0' ? reason : "rng_selftest failed with no reason");
    }
}

static void test_selftest_fails_on_stuck_zero_source(void)
{
    rng_test_reset_overrides();
    /* Inject 4 KB of zeros. The selftest pulls exactly 4 KB; the
     * histogram is then 100 % in bin 0, sum_sq_dev = 4080^2 +
     * 255 * 16^2 ≈ 16.7 M, way above the FAIL threshold of
     * 600 * 16 = 9600. */
    static uint8_t zeros[4096];
    memset(zeros, 0, sizeof(zeros));
    size_t accepted = rng_test_inject_bytes(zeros, sizeof(zeros));
    TEST_ASSERT_EQUAL_UINT(sizeof(zeros), accepted);

    char reason[80] = {0};
    int rc = rng_selftest(reason, sizeof(reason));
    TEST_ASSERT_NOT_EQUAL(0, rc);
    /* Reason should be non-empty so the operator can tell which arm
     * fired. */
    TEST_ASSERT_NOT_EQUAL(0, reason[0]);
}

static void test_get_u32_nonzero_with_high_probability(void)
{
    rng_test_reset_overrides();
    /* A single u32 is 0 with probability ~2^-32; do four pulls and
     * assert at least one is non-zero to keep the test deterministic
     * even on a (statistically improbable) zero output. */
    int saw_nonzero = 0;
    for (int i = 0; i < 4; i++) {
        if (rng_get_u32() != 0u) { saw_nonzero = 1; break; }
    }
    TEST_ASSERT_EQUAL_INT(1, saw_nonzero);
}

static void test_stats_monotonic(void)
{
    rng_test_reset_overrides();
    struct rng_stats a, b;
    rng_get_stats(&a);

    uint8_t buf[64];
    TEST_ASSERT_EQUAL_INT(0, rng_get_bytes(buf, sizeof(buf)));

    rng_get_stats(&b);
    TEST_ASSERT_TRUE(b.bytes_served >= a.bytes_served + sizeof(buf));
}

/* ---- Boot entropy class (#1648) ---- */

/* A record as rng_init builds it: each source's bytes and the credit
 * rng_seed_credit() gives them. */
static void seeds_set(struct rng_boot_seeds *s,
                      const uint8_t *rng, size_t rng_len,
                      const uint8_t *kaslr, size_t kaslr_len,
                      const uint8_t *efi, size_t efi_len)
{
    memset(s, 0, sizeof(*s));
    s->efi_status = "n/a";
    s->rng_seed_bytes    = rng_len;
    s->rng_seed_credit   = rng_seed_credit(rng, rng_len);
    s->kaslr_seed_bytes  = kaslr_len;
    s->kaslr_seed_credit = rng_seed_credit(kaslr, kaslr_len);
    s->efi_seed_bytes    = efi_len;
    s->efi_seed_credit   = rng_seed_credit(efi, efi_len);
}

static const uint8_t k_zero64[64];
static const uint8_t k_seed64[64] = {
    0x3a, 0x91, 0x0c, 0x7e, 0x55, 0xd2, 0x18, 0xa4, 0x6f, 0x02, 0xbb, 0x47,
    0xe9, 0x30, 0x8d, 0x16, 0xc5, 0x7a, 0x21, 0x9e, 0x04, 0xf3, 0x68, 0xdb,
    0x5c, 0x13, 0xa7, 0x8e, 0x42, 0xfd, 0x09, 0x76,
    /* the rest is zero: a seed with zeros in it still counts */
};

static void test_seed_credit_rejects_all_zero(void)
{
    TEST_ASSERT_EQUAL_INT(0, (int)rng_seed_credit(NULL, 8));
    TEST_ASSERT_EQUAL_INT(0, (int)rng_seed_credit(k_seed64, 0));
    TEST_ASSERT_EQUAL_INT(0, (int)rng_seed_credit(k_zero64, 8));
    TEST_ASSERT_EQUAL_INT(0, (int)rng_seed_credit(k_zero64, 64));
    TEST_ASSERT_EQUAL_INT(64, (int)rng_seed_credit(k_seed64, 64));
    /* One non-zero byte anywhere credits the whole source. */
    static const uint8_t last_only[8] = { 0, 0, 0, 0, 0, 0, 0, 1 };
    TEST_ASSERT_EQUAL_INT(8, (int)rng_seed_credit(last_only, 8));
}

static void test_boot_entropy_classification(void)
{
    struct rng_boot_seeds s;

    seeds_set(&s, NULL, 0, NULL, 0, NULL, 0);
    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_JITTER_ONLY, rng_classify_boot_entropy(&s));
    /* The seeded platforms: Pi 5 (64 + 8), QEMU virt (32 + 8), Jetson
     * EFI_RNG (32). */
    seeds_set(&s, k_seed64, 64, k_seed64 + 8, 8, NULL, 0);
    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_FIRMWARE_SEED, rng_classify_boot_entropy(&s));
    seeds_set(&s, k_seed64, 32, k_seed64 + 8, 8, NULL, 0);
    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_FIRMWARE_SEED, rng_classify_boot_entropy(&s));
    seeds_set(&s, NULL, 0, NULL, 0, k_seed64, 32);
    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_FIRMWARE_SEED, rng_classify_boot_entropy(&s));
    /* A real 32 B rng-seed alone is enough. */
    seeds_set(&s, k_seed64, 32, NULL, 0, NULL, 0);
    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_FIRMWARE_SEED, rng_classify_boot_entropy(&s));
    /* A hardware TRNG counts as seeded with no firmware seed at all. */
    seeds_set(&s, NULL, 0, NULL, 0, NULL, 0);
    s.trng = true;
    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_TRNG, rng_classify_boot_entropy(&s));
    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_UNKNOWN, rng_classify_boot_entropy(NULL));
}

/* #1648 review B1: a seed that is present but worthless must not pass. */
static void test_all_zero_kaslr_seed_only_is_jitter_only(void)
{
    struct rng_boot_seeds s;
    seeds_set(&s, NULL, 0, k_zero64, 8, NULL, 0);   /* kaslr-seed = <0 0> */
    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_JITTER_ONLY, rng_classify_boot_entropy(&s));
}

static void test_all_zero_rng_seed_with_real_kaslr_is_jitter_only(void)
{
    struct rng_boot_seeds s;
    /* rng-seed all zero (credited 0) + a real kaslr-seed: 8 < 32. */
    seeds_set(&s, k_zero64, 64, k_seed64, 8, NULL, 0);
    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_JITTER_ONLY, rng_classify_boot_entropy(&s));
    /* An all-zero EFI_RNG seed counts for nothing either. */
    seeds_set(&s, NULL, 0, NULL, 0, k_zero64, 32);
    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_JITTER_ONLY, rng_classify_boot_entropy(&s));
}

static void test_short_seed_is_jitter_only(void)
{
    struct rng_boot_seeds s;
    seeds_set(&s, k_seed64, 1, NULL, 0, NULL, 0);    /* 1-byte rng-seed */
    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_JITTER_ONLY, rng_classify_boot_entropy(&s));
    seeds_set(&s, k_seed64, 16, k_seed64 + 16, 8, NULL, 0);   /* 24 < 32 */
    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_JITTER_ONLY, rng_classify_boot_entropy(&s));
    seeds_set(&s, k_seed64, 31, NULL, 0, NULL, 0);
    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_JITTER_ONLY, rng_classify_boot_entropy(&s));
    /* Sources add up: 24 + 8 = 32 is enough. */
    seeds_set(&s, k_seed64, 24, k_seed64 + 1, 8, NULL, 0);
    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_FIRMWARE_SEED, rng_classify_boot_entropy(&s));
}

/* #1648 review NB1: a TRNG that fails a read stops counting; the class
 * falls back to the credited firmware seeds. */
static void test_trng_failure_demotes_class(void)
{
    struct rng_boot_seeds s;
    seeds_set(&s, NULL, 0, NULL, 0, NULL, 0);
    s.trng = true;
    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_TRNG, rng_classify_boot_entropy(&s));
    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_JITTER_ONLY, rng_class_after_trng_failure(&s));
    seeds_set(&s, k_seed64, 64, NULL, 0, NULL, 0);
    s.trng = true;
    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_FIRMWARE_SEED, rng_class_after_trng_failure(&s));
    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_UNKNOWN, rng_class_after_trng_failure(NULL));
}

/* The live class is what rng_init recorded, never UNKNOWN after boot. */
static void test_boot_entropy_matches_recorded_seeds(void)
{
    (void)rng_test_force_jitter_only(false);
    struct rng_boot_seeds s;
    rng_boot_seeds(&s);
    TEST_ASSERT_NOT_EQUAL(RNG_BOOT_ENTROPY_UNKNOWN, rng_boot_entropy());
    TEST_ASSERT_EQUAL_INT(rng_classify_boot_entropy(&s), rng_boot_entropy());
    /* A TRNG that failed a read since boot is recorded as trng_failed. */
    TEST_ASSERT_EQUAL_INT(rng_has_trng(), s.trng || s.trng_failed);
    /* Credit never exceeds what a source gave. */
    TEST_ASSERT_TRUE(s.rng_seed_credit <= s.rng_seed_bytes);
    TEST_ASSERT_TRUE(s.kaslr_seed_credit <= s.kaslr_seed_bytes);
    TEST_ASSERT_TRUE(s.efi_seed_credit <= s.efi_seed_bytes);
    TEST_ASSERT_NOT_NULL(s.efi_status);
}

/* The refusal line names the source the platform should have supplied,
 * the credited bytes and the doc. */
static void test_refusal_message_names_expected_source(void)
{
    struct rng_boot_seeds s;
    seeds_set(&s, NULL, 0, k_zero64, 8, NULL, 0);
    s.efi_status = "absent";
    char line[384];
    size_t n = rng_format_entropy_refusal(line, sizeof(line), "sshd start",
                                          RNG_BOOT_ENTROPY_JITTER_ONLY, &s,
                                          "DTB /chosen/rng-seed");
    TEST_ASSERT_EQUAL_INT((int)strlen(line), (int)n);
    TEST_ASSERT_NOT_NULL(strstr(line, "[RNG] refusing sshd start: boot entropy is jitter-only: "
                                      "DTB /chosen/rng-seed is missing or unusable"));
    TEST_ASSERT_NOT_NULL(strstr(line, "rng-seed 0, kaslr-seed 0, EFI_RNG 0 [efi_rng=absent]; 32 needed"));
    TEST_ASSERT_NOT_NULL(strstr(line, "there is no hardware TRNG"));
    TEST_ASSERT_NOT_NULL(strstr(line, "docs/security.md \"Jitter-only boots\" (#1648)"));
    TEST_ASSERT_EQUAL_INT('\n', line[n - 1]);

    /* Jetson's source, and a TRNG that failed a read. */
    s.trng_failed = true;
    (void)rng_format_entropy_refusal(line, sizeof(line), "x",
                                     RNG_BOOT_ENTROPY_JITTER_ONLY, &s,
                                     "UEFI EFI_RNG_PROTOCOL");
    TEST_ASSERT_NOT_NULL(strstr(line, "UEFI EFI_RNG_PROTOCOL is missing or unusable"));
    TEST_ASSERT_NOT_NULL(strstr(line, "the hardware TRNG failed a read"));

    /* x86-64: the expected source is the TRNG, so no "no hardware TRNG". */
    s.trng_failed = false;
    (void)rng_format_entropy_refusal(line, sizeof(line), "x",
                                     RNG_BOOT_ENTROPY_JITTER_ONLY, &s, "RDRAND");
    TEST_ASSERT_NOT_NULL(strstr(line, "RDRAND is missing or unusable"));
    TEST_ASSERT_NULL(strstr(line, "hardware TRNG"));
    TEST_ASSERT_NOT_NULL(strstr(line, "32 needed); see docs/security.md"));

    /* This build's platform names its own source. */
    const char *exp = rng_expected_seed_source();
    TEST_ASSERT_NOT_NULL(exp);
#if defined(PLATFORM_X86_64)
    TEST_ASSERT_EQUAL_STRING("RDRAND", exp);
#else
    TEST_ASSERT_EQUAL_STRING("DTB /chosen/rng-seed", exp);
#endif

    /* Truncation stays inside the buffer and NUL-terminated. */
    char tiny[16];
    n = rng_format_entropy_refusal(tiny, sizeof(tiny), "sshd start",
                                   RNG_BOOT_ENTROPY_JITTER_ONLY, &s, exp);
    TEST_ASSERT_EQUAL_INT(15, (int)n);
    TEST_ASSERT_EQUAL_INT('\0', tiny[15]);
}

/* UNKNOWN (rng_init not run) is not called jitter-only. */
static void test_refusal_message_for_uninitialised_rng(void)
{
    char line[384];
    (void)rng_format_entropy_refusal(line, sizeof(line), "sshd start",
                                     RNG_BOOT_ENTROPY_UNKNOWN, NULL, NULL);
    TEST_ASSERT_NOT_NULL(strstr(line, "[RNG] refusing sshd start: the RNG is not initialised"));
    TEST_ASSERT_NULL(strstr(line, "jitter-only boot"));
    TEST_ASSERT_NULL(strstr(line, "is jitter-only"));
    TEST_ASSERT_NULL(strstr(rng_boot_entropy_name(RNG_BOOT_ENTROPY_UNKNOWN), "jitter"));
}

/* The test hook makes this boot jitter-only, and only for as long as it
 * is set: the gate refuses, then lets work through again on a seeded
 * boot. There is no hook in the other direction. */
static void test_forced_jitter_only_boot_is_refused(void)
{
    const bool real_ok = rng_boot_entropy_ok();
    TEST_ASSERT_FALSE(rng_test_force_jitter_only(true));
    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_JITTER_ONLY, rng_boot_entropy());
    TEST_ASSERT_FALSE(rng_boot_entropy_ok());
    TEST_ASSERT_FALSE(rng_require_seeded_boot("the #1648 unit test"));
    /* The record itself is untouched: the hook changes the class only. */
    struct rng_boot_seeds s;
    rng_boot_seeds(&s);
    TEST_ASSERT_EQUAL_INT(real_ok, rng_classify_boot_entropy(&s) != RNG_BOOT_ENTROPY_JITTER_ONLY);
    TEST_ASSERT_TRUE(rng_test_force_jitter_only(false));
    TEST_ASSERT_EQUAL_INT(real_ok, rng_boot_entropy_ok());
    TEST_ASSERT_EQUAL_INT(real_ok, rng_require_seeded_boot("the #1648 unit test"));
}

int test_suite_rng(void)
{
    UnityBegin("RNG (crypto-quality)");

    RUN_TEST(test_init_returns_and_source_is_set);
    RUN_TEST(test_get_bytes_produces_nonzero_output);
    RUN_TEST(test_get_bytes_rejects_bad_args);
    RUN_TEST(test_force_jitter_source);
    RUN_TEST(test_inject_drains_then_falls_through);
    RUN_TEST(test_selftest_passes_on_live_source);
    RUN_TEST(test_selftest_fails_on_stuck_zero_source);
    RUN_TEST(test_get_u32_nonzero_with_high_probability);
    RUN_TEST(test_stats_monotonic);
    RUN_TEST(test_seed_credit_rejects_all_zero);
    RUN_TEST(test_boot_entropy_classification);
    RUN_TEST(test_all_zero_kaslr_seed_only_is_jitter_only);
    RUN_TEST(test_all_zero_rng_seed_with_real_kaslr_is_jitter_only);
    RUN_TEST(test_short_seed_is_jitter_only);
    RUN_TEST(test_trng_failure_demotes_class);
    RUN_TEST(test_boot_entropy_matches_recorded_seeds);
    RUN_TEST(test_refusal_message_names_expected_source);
    RUN_TEST(test_refusal_message_for_uninitialised_rng);
    RUN_TEST(test_forced_jitter_only_boot_is_refused);

    return UnityEnd();
}
