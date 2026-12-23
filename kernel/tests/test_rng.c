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

static void test_boot_entropy_classification(void)
{
    struct rng_boot_seeds s;
    memset(&s, 0, sizeof(s));
    s.efi_status = "n/a";

    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_JITTER_ONLY, rng_classify_boot_entropy(&s));
    s.rng_seed_bytes = 64;
    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_FIRMWARE_SEED, rng_classify_boot_entropy(&s));
    s.rng_seed_bytes = 0;
    s.kaslr_seed_bytes = 8;
    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_FIRMWARE_SEED, rng_classify_boot_entropy(&s));
    s.kaslr_seed_bytes = 0;
    s.efi_seed_bytes = 32;
    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_FIRMWARE_SEED, rng_classify_boot_entropy(&s));
    /* A hardware TRNG counts as seeded with no firmware seed at all. */
    s.efi_seed_bytes = 0;
    s.trng = true;
    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_TRNG, rng_classify_boot_entropy(&s));
    TEST_ASSERT_EQUAL_INT(RNG_BOOT_ENTROPY_UNKNOWN, rng_classify_boot_entropy(NULL));
}

/* The live class is what rng_init recorded, never UNKNOWN after boot. */
static void test_boot_entropy_matches_recorded_seeds(void)
{
    (void)rng_test_force_jitter_only(false);
    struct rng_boot_seeds s;
    rng_boot_seeds(&s);
    TEST_ASSERT_NOT_EQUAL(RNG_BOOT_ENTROPY_UNKNOWN, rng_boot_entropy());
    TEST_ASSERT_EQUAL_INT(rng_classify_boot_entropy(&s), rng_boot_entropy());
    TEST_ASSERT_EQUAL_INT(rng_has_trng(), s.trng);
    TEST_ASSERT_NOT_NULL(s.efi_status);
}

/* The refusal line names every absent source and the doc. */
static void test_refusal_message_names_missing_sources(void)
{
    struct rng_boot_seeds s;
    memset(&s, 0, sizeof(s));
    s.efi_status = "absent";
    char line[320];
    size_t n = rng_format_entropy_refusal(line, sizeof(line), "sshd start", &s);
    TEST_ASSERT_EQUAL_INT((int)strlen(line), (int)n);
    TEST_ASSERT_NOT_NULL(strstr(line, "[RNG] refusing sshd start: boot entropy is jitter-only"));
    TEST_ASSERT_NOT_NULL(strstr(line, "no rng-seed"));
    TEST_ASSERT_NOT_NULL(strstr(line, "no kaslr-seed"));
    TEST_ASSERT_NOT_NULL(strstr(line, "no EFI_RNG seed [efi_rng=absent]"));
    TEST_ASSERT_NOT_NULL(strstr(line, "no hardware TRNG"));
    TEST_ASSERT_NOT_NULL(strstr(line, "docs/security.md \"Jitter-only boots\" (#1648)"));
    TEST_ASSERT_EQUAL_INT('\n', line[n - 1]);

    /* Only the sources that are absent are named. */
    s.kaslr_seed_bytes = 8;
    (void)rng_format_entropy_refusal(line, sizeof(line), "x", &s);
    TEST_ASSERT_NULL(strstr(line, "kaslr-seed"));
    TEST_ASSERT_NOT_NULL(strstr(line, "no rng-seed"));

    /* Truncation stays inside the buffer and NUL-terminated. */
    char tiny[16];
    n = rng_format_entropy_refusal(tiny, sizeof(tiny), "sshd start", &s);
    TEST_ASSERT_EQUAL_INT(15, (int)n);
    TEST_ASSERT_EQUAL_INT('\0', tiny[15]);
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
    RUN_TEST(test_boot_entropy_classification);
    RUN_TEST(test_boot_entropy_matches_recorded_seeds);
    RUN_TEST(test_refusal_message_names_missing_sources);
    RUN_TEST(test_forced_jitter_only_boot_is_refused);

    return UnityEnd();
}
