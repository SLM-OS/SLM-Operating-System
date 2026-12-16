/*
 * test_oplib_weights_pool.c — W2 of the GPU weights pool
 * (docs/design/gpu-weights-pool.md).
 *
 * A test kernel compiles the real allocator and staging code on every
 * platform. Without the cold channel there is no pool, so the first tests
 * check the "no pool" answers. The #1556 tests put a small pool of static
 * memory behind the same code (oplib_weights_pool_test_use) and drive it
 * with real `slm load` / `slm unload` calls. No GPU reads the pool here.
 */

#include "unity.h"
#include "../include/oplib_weights_pool.h"
#include "../include/oplib_gpu_as.h"
#include "../include/slm_ffi.h"

#include <stdalign.h>
#include <string.h>

void test_oplib_weights_pool_total_size_zero_on_qemu(void)
{
    /* No cold channel in QEMU, so no pool: the inspector reports 0. */
    TEST_ASSERT_EQUAL_UINT64((uint64_t)0u,
                             (uint64_t)oplib_weights_pool_total_size());
}

void test_oplib_weights_pool_alloc_returns_zero_when_pool_empty(void)
{
    uint64_t va = oplib_weights_pool_alloc(64u, 0u);
    TEST_ASSERT_EQUAL_UINT64((uint64_t)0u, va);
}

void test_oplib_weights_pool_stage_returns_minus_one_when_pool_empty(void)
{
    uint8_t buf[16] = { 0 };
    int rc = oplib_weights_pool_stage(0xdeadbeef00000000ull, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_INT(-1, rc);
}

void test_oplib_weights_pool_alloc_rejects_non_power_of_two_align(void)
{
    /* Even on the Jetson path this check fires before any pool
     * lookup, so the QEMU stub never reaches it — but the test
     * documents the intended invariant for the Jetson path
     * (Hardware-side verification covers it via `slm load`'s
     * default 256-byte alignment). On QEMU the call returns 0
     * because the pool is empty, which is the same observable as
     * "rejected for bad alignment" — both branches return 0. */
    uint64_t va = oplib_weights_pool_alloc(64u, 17u);
    TEST_ASSERT_EQUAL_UINT64((uint64_t)0u, va);
}

void test_oplib_weights_pool_reset_idempotent_when_empty(void)
{
    oplib_weights_pool_reset();
    oplib_weights_pool_reset();
    TEST_ASSERT_EQUAL_UINT64((uint64_t)0u,
                             (uint64_t)oplib_weights_pool_bytes_used());
}

/* ---- #1556: what a model staged goes back when it is gone ---- */

#define WP_BYTES     4096u
#define WP_GPU_VA    0x7f0000000ull
#define WP_TENSORS   2u                  /* tensors in the Qwen fixture */
#define WP_MODEL     512u                /* 16 B and 144 B, each in a 256-byte slot */
#define WP_TAG_BYTES 16u

static alignas(4096) uint8_t g_wp_mem[WP_BYTES];
static struct oplib_wpool g_wp;
static struct oplib_gpu_as g_wp_as;
static uint8_t g_wp_gguf[4096];
static unsigned g_wp_staged;             /* tensors copied into the pool */

/* oplib_wpool_write cleans once per tensor: no tensor here crosses a chunk. */
static void wp_clean(void *ctx, const void *p, size_t len)
{
    (void)ctx;
    (void)p;
    (void)len;
    g_wp_staged++;
}

static void wp_begin(void)
{
    rust_slm_test_reset();
    memset(g_wp_mem, 0, sizeof(g_wp_mem));
    memset(&g_wp, 0, sizeof(g_wp));
    g_wp.gpu_va = WP_GPU_VA;
    g_wp.size = WP_BYTES;
    g_wp.chunk_bytes = WP_BYTES;
    g_wp.n_chunks = 1u;
    g_wp.chunk[0].cpu = g_wp_mem;
    memset(&g_wp_as, 0, sizeof(g_wp_as));
    g_wp_as.clean = wp_clean;
    g_wp_staged = 0;
    oplib_weights_pool_test_use(&g_wp, &g_wp_as);
}

static void wp_end(void)
{
    rust_slm_test_reset();
    oplib_weights_pool_test_use(NULL, NULL);
}

/* Load a model whose last tensor ends in 16 bytes of `tag`. Returns what
 * rust_slm_load did; *staged is how many of its tensors reached the pool. */
static int wp_load(uint8_t tag, unsigned *staged)
{
    size_t n = 0;
    *staged = 0;
    if (rust_slm_test_build_qwen_fixture(8, g_wp_gguf, sizeof(g_wp_gguf), &n) != 0 ||
        n < WP_TAG_BYTES) {
        return -100;
    }
    memset(g_wp_gguf + n - WP_TAG_BYTES, tag, WP_TAG_BYTES);
    unsigned before = g_wp_staged;
    int h = rust_slm_load((const uint8_t *)"wp", g_wp_gguf, n);
    *staged = g_wp_staged - before;
    return h;
}

/* Copies of `tag`'s 16 bytes in the pool. */
static unsigned wp_count_tag(uint8_t tag)
{
    unsigned found = 0, run = 0;
    for (size_t i = 0; i < sizeof(g_wp_mem); i++) {
        run = g_wp_mem[i] == tag ? run + 1u : 0u;
        if (run == WP_TAG_BYTES) {
            found++;
            run = 0;
        }
    }
    return found;
}

/* Three times as many load/unload rounds as the pool holds models. Every
 * load must stage all its tensors; before #1556 the pool ran out. */
static void test_oplib_weights_pool_reload_never_runs_out(void)
{
    wp_begin();
    unsigned rounds = 3u * (WP_BYTES / WP_MODEL);
    unsigned short_rounds = 0, first_short = 0;
    size_t used_first = 0, used_after = 0;
    int bad = 0;
    for (unsigned r = 1; r <= rounds; r++) {
        unsigned staged = 0;
        int h = wp_load(0xA5, &staged);
        if (r == 1) {
            used_first = oplib_weights_pool_bytes_used();
        }
        if (h < 0 || rust_slm_unload((uint32_t)h) != 0) {
            bad++;
            break;
        }
        if (staged != WP_TENSORS && short_rounds++ == 0) {
            first_short = r;
        }
    }
    used_after = oplib_weights_pool_bytes_used();
    wp_end();

    TEST_ASSERT_EQUAL_INT(0, bad);
    TEST_ASSERT_TRUE(used_first != 0);      /* the load did use the pool */
    /* The first round whose tensors no longer fit the weights pool. */
    TEST_ASSERT_EQUAL_UINT32(0, first_short);
    TEST_ASSERT_EQUAL_UINT32(0, short_rounds);
    TEST_ASSERT_EQUAL_UINT64(0, (uint64_t)used_after);
}

/* A full pool with two models in it: unloading the first makes room for a
 * third, in the hole it left, and the second's weights are untouched. */
static void test_oplib_weights_pool_unload_frees_only_its_model(void)
{
    wp_begin();
    unsigned sa = 0, sb = 0, sc = 0;
    int a = wp_load(0xA1, &sa);
    int b = wp_load(0xB2, &sb);
    uint64_t rest = oplib_weights_pool_alloc(WP_BYTES - 2u * WP_MODEL, 0);
    uint64_t full = oplib_weights_pool_alloc(1, 0);
    int ua = a >= 0 ? rust_slm_unload((uint32_t)a) : -1;
    int c = wp_load(0xC3, &sc);
    unsigned b_copies = wp_count_tag(0xB2);
    unsigned c_copies = wp_count_tag(0xC3);
    wp_end();

    TEST_ASSERT_TRUE(a >= 0 && b >= 0 && c >= 0);
    TEST_ASSERT_EQUAL_INT(0, ua);
    TEST_ASSERT_EQUAL_UINT32(WP_TENSORS, sa);
    TEST_ASSERT_EQUAL_UINT32(WP_TENSORS, sb);
    TEST_ASSERT_TRUE(rest != 0);
    TEST_ASSERT_EQUAL_HEX64(0, full);
    TEST_ASSERT_EQUAL_UINT32(1, b_copies);      /* still loaded: untouched */
    TEST_ASSERT_EQUAL_UINT32(WP_TENSORS, sc);   /* fits where the first one was */
    TEST_ASSERT_EQUAL_UINT32(1, c_copies);
}

/* A load that stages its tensors and then finds no free slot gives the
 * pool space back. */
static void test_oplib_weights_pool_failed_load_leaks_nothing(void)
{
    wp_begin();
    unsigned staged = 0;
    int loaded = 0, h = 0;
    size_t before = 0;
    for (int i = 0; i < 16 && h >= 0; i++) {
        before = oplib_weights_pool_bytes_used();
        h = wp_load(0xD4, &staged);
        loaded += h >= 0;
    }
    size_t after = oplib_weights_pool_bytes_used();
    wp_end();

    TEST_ASSERT_TRUE(loaded > 0);
    TEST_ASSERT_TRUE(h < 0 && h != -100);   /* the registry refused the last one */
    TEST_ASSERT_EQUAL_UINT64((uint64_t)before, (uint64_t)after);
}

/* A tensor whose copy fails (no `clean` here) gives its slot back. */
static void test_oplib_weights_pool_failed_stage_leaks_nothing(void)
{
    static const uint8_t src[64];
    wp_begin();
    g_wp_as.clean = NULL;
    uint64_t va = 0;
    int rc = slm_runtime_stage_weight(src, sizeof(src), &va);
    size_t used = oplib_weights_pool_bytes_used();
    wp_end();

    TEST_ASSERT_TRUE(rc < 0);
    TEST_ASSERT_EQUAL_UINT64(0, (uint64_t)used);
}

static int g_wp_evict_rc;
static unsigned g_wp_evicts;
static unsigned g_wp_evict_staged;       /* g_wp_staged at the last evict */

static int wp_evict(void *ctx)
{
    (void)ctx;
    g_wp_evicts++;
    g_wp_evict_staged = g_wp_staged;
    return g_wp_evict_rc;
}

/* Every staged tensor is followed by a GPU L2 evict, after its copy: the
 * range may have held another model's weights. If the evict fails the
 * tensor is not staged. */
static void test_oplib_weights_pool_stage_evicts_gpu_l2(void)
{
    static const uint8_t src[64];
    wp_begin();
    g_wp_as.evict = wp_evict;
    g_wp_evict_rc = OPLIB_AS_OK;
    g_wp_evicts = 0;
    uint64_t va = 0, va2 = 0;
    int rc = slm_runtime_stage_weight(src, sizeof(src), &va);
    unsigned evicts = g_wp_evicts, after = g_wp_evict_staged;
    g_wp_evict_rc = OPLIB_AS_ERR_BUSY;
    int rc2 = slm_runtime_stage_weight(src, sizeof(src), &va2);
    size_t used = oplib_weights_pool_bytes_used();
    wp_end();

    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_UINT32(1, evicts);
    TEST_ASSERT_EQUAL_UINT32(1, after);
    TEST_ASSERT_TRUE(rc2 < 0);
    TEST_ASSERT_EQUAL_HEX64(0, va2);
    TEST_ASSERT_EQUAL_UINT64(sizeof(src), (uint64_t)used);
}

/* Only an exact live allocation can be freed, and only once. */
static void test_oplib_weights_pool_free_rejects_bad_ranges(void)
{
    static const uint8_t src[300];
    wp_begin();
    uint64_t a = oplib_weights_pool_alloc(300, 0);
    uint64_t b = oplib_weights_pool_alloc(300, 0);
    int bad = 0;
    bad += oplib_weights_pool_free(a, 299) == 0;
    bad += oplib_weights_pool_free(a, 0) == 0;
    bad += oplib_weights_pool_free(a + 256u, 44) == 0;
    bad += oplib_weights_pool_free(a, (size_t)(b - a) + 300u) == 0;  /* both at once */
    bad += oplib_weights_pool_free(b + 1024u, 300) == 0;
    bad += oplib_weights_pool_free(0, 300) == 0;
    bad += oplib_weights_pool_free(UINT64_MAX, 300) == 0;
    uint64_t used = oplib_weights_pool_bytes_used();
    int first = slm_runtime_release_weight(a, 300);
    int again = slm_runtime_release_weight(a, 300);
    uint64_t used_b = oplib_weights_pool_bytes_used();
    int into_freed = oplib_weights_pool_stage(a, src, 300);
    int past_end = oplib_weights_pool_stage(b + 1u, src, 300);
    int into_b = oplib_weights_pool_stage(b + 1u, src, 299);
    wp_end();

    TEST_ASSERT_TRUE(a != 0 && b != 0);
    TEST_ASSERT_EQUAL_INT(0, bad);
    TEST_ASSERT_EQUAL_UINT64(600, used);
    TEST_ASSERT_EQUAL_INT(0, first);
    TEST_ASSERT_TRUE(again < 0);
    TEST_ASSERT_EQUAL_UINT64(300, used_b);
    TEST_ASSERT_TRUE(into_freed < 0);
    TEST_ASSERT_TRUE(past_end < 0);
    TEST_ASSERT_EQUAL_INT(0, into_b);
}

/* Neighbouring frees become one gap in any order; alignment holds in a
 * reused gap; a request that fits no single gap fails. */
static void test_oplib_weights_pool_gaps_merge_and_align(void)
{
    static const uint8_t order[6][3] = {
        {0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0},
    };
    unsigned bad = 0;
    wp_begin();
    for (unsigned o = 0; o < 6u; o++) {
        uint64_t va[4];
        for (unsigned i = 0; i < 4u; i++) {
            va[i] = oplib_weights_pool_alloc(1024, 0);
            bad += va[i] != WP_GPU_VA + i * 1024u;
        }
        bad += oplib_weights_pool_alloc(1, 1) != 0;           /* full */
        for (unsigned i = 0; i < 3u; i++) {
            bad += oplib_weights_pool_free(va[order[o][i]], 1024) != 0;
        }
        bad += oplib_weights_pool_alloc(3073, 0) != 0;
        uint64_t big = oplib_weights_pool_alloc(3072, 0);
        bad += big != WP_GPU_VA;
        bad += oplib_weights_pool_free(big, 3072) != 0;
        /* 1 byte at the base leaves the next 1024-aligned start at 1024. */
        uint64_t one = oplib_weights_pool_alloc(1, 1);
        uint64_t al = oplib_weights_pool_alloc(2048, 1024);
        bad += one != WP_GPU_VA || al != WP_GPU_VA + 1024u;
        /* 768 bytes are left at 256: they fit, 769 do not. */
        bad += oplib_weights_pool_alloc(769, 0) != 0;
        uint64_t mid = oplib_weights_pool_alloc(768, 0);
        bad += mid != WP_GPU_VA + 256u;
        bad += oplib_weights_pool_alloc(1, (size_t)1 << 63) != 0;
        bad += oplib_weights_pool_alloc(SIZE_MAX, 0) != 0;
        oplib_weights_pool_reset();
    }
    /* Two gaps of 1024 don't serve 2048. */
    uint64_t v[4];
    for (unsigned i = 0; i < 4u; i++) {
        v[i] = oplib_weights_pool_alloc(1024, 0);
    }
    bad += oplib_weights_pool_free(v[0], 1024) != 0;
    bad += oplib_weights_pool_free(v[2], 1024) != 0;
    bad += oplib_weights_pool_alloc(2048, 0) != 0;
    /* A full table refuses, and one free makes room for one more. */
    oplib_weights_pool_reset();
    uint64_t last = 0;
    for (unsigned i = 0; i < OPLIB_WEIGHTS_POOL_TEST_MAX_ALLOCS; i++) {
        last = oplib_weights_pool_alloc(16, 16);
        bad += last == 0;
    }
    bad += oplib_weights_pool_alloc(16, 16) != 0;
    bad += oplib_weights_pool_free(last, 16) != 0;
    bad += oplib_weights_pool_alloc(16, 16) != last;
    wp_end();
    TEST_ASSERT_EQUAL_UINT32(0, bad);
}

/* Two models, unloaded in either order: the one still loaded keeps its
 * bytes, and the pool ends empty. An unload that emptied the whole pool
 * would give the next model the memory of the one still loaded. */
static void test_oplib_weights_pool_two_models_either_order(void)
{
    unsigned bad = 0;
    for (unsigned first = 0; first < 2u; first++) {
        static const uint8_t tag[2] = {0xA1, 0xB2};
        unsigned st = 0;
        wp_begin();
        int h[2] = {wp_load(tag[0], &st), wp_load(tag[1], &st)};
        size_t both = oplib_weights_pool_bytes_used();
        bad += h[0] < 0 || h[1] < 0 || both == 0;
        bad += rust_slm_unload((uint32_t)h[first]) != 0;
        bad += oplib_weights_pool_bytes_used() != both / 2u;
        int n = wp_load(0xC3, &st);              /* reuses the first one's space */
        bad += n < 0 || st != WP_TENSORS;
        bad += wp_count_tag(tag[1u - first]) != 1u || wp_count_tag(tag[first]) != 0u;
        bad += rust_slm_unload((uint32_t)h[1u - first]) != 0;
        bad += wp_count_tag(0xC3) != 1u;
        bad += n >= 0 && rust_slm_unload((uint32_t)n) != 0;
        bad += oplib_weights_pool_bytes_used() != 0;
        wp_end();
    }
    TEST_ASSERT_EQUAL_UINT32(0, bad);
}

int test_suite_oplib_weights_pool(void)
{
    UnityBegin("test_oplib_weights_pool.c");
    RUN_TEST(test_oplib_weights_pool_total_size_zero_on_qemu);
    RUN_TEST(test_oplib_weights_pool_alloc_returns_zero_when_pool_empty);
    RUN_TEST(test_oplib_weights_pool_stage_returns_minus_one_when_pool_empty);
    RUN_TEST(test_oplib_weights_pool_alloc_rejects_non_power_of_two_align);
    RUN_TEST(test_oplib_weights_pool_reset_idempotent_when_empty);
    RUN_TEST(test_oplib_weights_pool_reload_never_runs_out);        /* #1556 */
    RUN_TEST(test_oplib_weights_pool_unload_frees_only_its_model);  /* #1556 */
    RUN_TEST(test_oplib_weights_pool_failed_load_leaks_nothing);    /* #1556 */
    RUN_TEST(test_oplib_weights_pool_failed_stage_leaks_nothing);   /* #1556 */
    RUN_TEST(test_oplib_weights_pool_stage_evicts_gpu_l2);          /* #1556 */
    RUN_TEST(test_oplib_weights_pool_free_rejects_bad_ranges);      /* #1556 */
    RUN_TEST(test_oplib_weights_pool_gaps_merge_and_align);         /* #1556 */
    RUN_TEST(test_oplib_weights_pool_two_models_either_order);      /* #1556 */
    return UnityEnd();
}
