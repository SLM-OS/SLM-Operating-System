/*
 * SLM golden tests against llama.cpp / ggml (#475, Definition of Done item 7).
 *
 * Runs the checks in runtime/src/slm/golden.rs inside the kernel, on both QEMU
 * architectures, because the host runs in `make runtime-test` only reach the
 * x86-64 host paths: NEON Q4_K lives behind target_arch = "aarch64". The test
 * loads a small Qwen2 GGUF (scripts/fixtures/slm/tiny_qwen2.gguf) through the
 * production FFI and must reproduce the tokens llama.cpp picks by greedy
 * argmax on the same file. PROVENANCE.md there records the reference commit.
 *
 * The tokenizer goldens need the 5.9 MB real vocabulary and stay host-only:
 * BPE is integer code with no per-architecture path.
 *
 * Backend (#1349, #1362): the session tests open on ForwardPath::PerOp
 * explicitly and then check the hybrid-op counters. On a Jetson UEFI-direct
 * boot (boot_expects_cold_channel) RMSNorm and GQA attention must have run
 * on the GPU operator library on every call, with no CPU fallback of any
 * kind, so a pass there is a GPU result, not a CPU one. Embedding and Q4_K
 * dot read staged weights, and the test kernel stages none (the GPU program
 * maps the weights itself), so they run the CPU by design; their counts are
 * printed, not asserted. Every other boot has no operator library: the ops
 * must have been reached and must not report a GPU run.
 */

#include "unity.h"
#include "../include/slm_ffi.h"
#include "../include/uart.h"
#include "test_boot_path.h"
#include <stdint.h>
#include <stddef.h>

extern const uint8_t slm_golden_ops_start[], slm_golden_ops_end[];
extern const uint8_t slm_golden_qkv_bias_start[], slm_golden_qkv_bias_end[];
extern const uint8_t slm_golden_tiny_start[], slm_golden_tiny_end[];
extern const uint8_t slm_golden_greedy_start[], slm_golden_greedy_end[];

/* runtime/src/slm/golden.rs. Test-only surface, so declared here and not in
 * slm_ffi.h. */
extern int32_t rust_slm_golden_check(uint32_t which, uint32_t model,
                                     const uint8_t *rec, size_t rec_len);
extern int32_t rust_slm_golden_record(const uint8_t *rec, size_t rec_len,
                                      const char *name, uint8_t *out, size_t cap);
extern int32_t rust_slm_golden_open_greedy(uint32_t model, uint32_t max_ctx);

#define GOLDEN_OPS        0u
#define GOLDEN_FIRST_STEP 1u
#define GOLDEN_GREEDY     2u
#define GOLDEN_ROPE       3u
#define GOLDEN_QKV_BIAS   4u

#define MAX_TOKENS 16u

static size_t ops_len(void)
{
    return (size_t)(slm_golden_ops_end - slm_golden_ops_start);
}

static size_t qkv_bias_len(void)
{
    return (size_t)(slm_golden_qkv_bias_end - slm_golden_qkv_bias_start);
}

static size_t greedy_len(void)
{
    return (size_t)(slm_golden_greedy_end - slm_golden_greedy_start);
}

static size_t tiny_len(void)
{
    return (size_t)(slm_golden_tiny_end - slm_golden_tiny_start);
}

/* Load the model into slot 0, failing the test on error. */
static void load_tiny(int *out_idx)
{
    rust_slm_test_reset();
    *out_idx = rust_slm_load((const uint8_t *)"tiny-qwen2",
                             slm_golden_tiny_start, tiny_len());
    TEST_ASSERT_EQUAL_INT(0, *out_idx);
}

static void unload_tiny(int idx)
{
    TEST_ASSERT_EQUAL_INT(0, rust_slm_unload((uint32_t)idx));
    rust_slm_test_reset();
}

static uint64_t hybrid_total(uint32_t op)
{
    uint64_t n = 0;
    for (uint32_t o = 0; o < SLM_HYBRID_OUTCOME_COUNT; o++) {
        n += rust_slm_backend_count(op, o);
    }
    return n;
}

/* One line per op for the capture: the evidence of which backend ran. */
static void print_backends(const char *test)
{
    static const char *const names[SLM_HYBRID_OP_COUNT] = {
        "rmsnorm", "embedding", "gqa", "q4k_dot", "swiglu",
    };
    for (uint32_t op = 0; op < SLM_HYBRID_OP_COUNT; op++) {
        uart_printf("[golden-backend] %s %s gpu=%llu path=%llu tier=%llu shape=%llu "
                    "unstaged=%llu e-shape=%llu e-chan=%llu e-disp=%llu last_rc=%ld\n",
                    test, names[op],
                    (unsigned long long)rust_slm_backend_count(op, SLM_HYBRID_GPU),
                    (unsigned long long)rust_slm_backend_count(op, SLM_HYBRID_CPU_PATH),
                    (unsigned long long)rust_slm_backend_count(op, SLM_HYBRID_CPU_TIER),
                    (unsigned long long)rust_slm_backend_count(op, SLM_HYBRID_CPU_SHAPE),
                    (unsigned long long)rust_slm_backend_count(op, SLM_HYBRID_CPU_UNSTAGED),
                    (unsigned long long)rust_slm_backend_count(op, SLM_HYBRID_ERR_BADSHAPE),
                    (unsigned long long)rust_slm_backend_count(op, SLM_HYBRID_ERR_NOCHANNEL),
                    (unsigned long long)rust_slm_backend_count(op, SLM_HYBRID_ERR_DISPATCH),
                    (long)rust_slm_backend_last_rc(op));
    }
}

/* The check the file header describes, for the session test just run. */
static void assert_backends(const char *test)
{
    print_backends(test);
    static const uint32_t gpu_ops[] = { SLM_HYBRID_OP_RMSNORM, SLM_HYBRID_OP_GQA_ATTN };
    for (size_t i = 0; i < sizeof(gpu_ops) / sizeof(gpu_ops[0]); i++) {
        uint32_t op = gpu_ops[i];
        uint64_t total = hybrid_total(op);
        uint64_t gpu = rust_slm_backend_count(op, SLM_HYBRID_GPU);
        TEST_ASSERT_TRUE_MESSAGE(total > 0, "the per-op wrapper was never called");
        if (boot_expects_cold_channel()) {
            TEST_ASSERT_TRUE_MESSAGE(gpu > 0, "UEFI boot: op never ran on the GPU");
            TEST_ASSERT_TRUE_MESSAGE(gpu == total,
                                     "UEFI boot: op fell back to the CPU (see [golden-backend])");
        } else {
            TEST_ASSERT_TRUE_MESSAGE(gpu == 0, "GPU run reported with no operator library");
        }
    }
}

typedef struct {
    uint32_t ids[MAX_TOKENS];
    uint32_t count;
} collected_t;

static int32_t collect_cb(void *user, uint32_t token_id,
                          const uint8_t *bytes, size_t bytes_len)
{
    (void)bytes;
    (void)bytes_len;
    collected_t *c = (collected_t *)user;
    if (c->count < MAX_TOKENS) {
        c->ids[c->count] = token_id;
    }
    c->count++;
    return 1;
}

/* Prompt -> tokens through the same FFI the shell and slm-runner use, and
 * compare with the record llama.cpp produced. */
static void check_prompt(const char *text_rec, const char *tokens_rec)
{
    uint8_t text[64];
    uint32_t want[MAX_TOKENS];
    int32_t text_len = rust_slm_golden_record(slm_golden_greedy_start, greedy_len(),
                                              text_rec, text, sizeof(text));
    TEST_ASSERT_GREATER_THAN(0, text_len);
    int32_t want_bytes = rust_slm_golden_record(slm_golden_greedy_start, greedy_len(),
                                                tokens_rec, (uint8_t *)want, sizeof(want));
    TEST_ASSERT_GREATER_THAN(0, want_bytes);
    uint32_t want_count = (uint32_t)want_bytes / 4u;

    int idx = -1;
    load_tiny(&idx);
    rust_slm_backend_reset();
    int32_t session = rust_slm_golden_open_greedy((uint32_t)idx, 64u);
    TEST_ASSERT_GREATER_OR_EQUAL(0, session);

    collected_t got = {.count = 0};
    /* Raw: the record holds llama.cpp's tokens for this text, no template. */
    int32_t rc = rust_slm_prompt_ex((uint32_t)session, text, (size_t)text_len,
                                    SLM_PROMPT_RAW, want_count, collect_cb,
                                    NULL, &got);
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_UINT32(want_count, got.count);
    for (uint32_t i = 0; i < want_count; i++) {
        TEST_ASSERT_EQUAL_UINT32(want[i], got.ids[i]);
    }
    assert_backends(tokens_rec);

    TEST_ASSERT_EQUAL_INT(0, rust_slm_session_close((uint32_t)session));
    unload_tiny(idx);
}

static void test_golden_ops(void)
{
    TEST_ASSERT_EQUAL_INT(0, rust_slm_golden_check(GOLDEN_OPS, 0u,
                                                   slm_golden_ops_start, ops_len()));
}

static void test_golden_rope(void)
{
    TEST_ASSERT_EQUAL_INT(0, rust_slm_golden_check(GOLDEN_ROPE, 0u,
                                                   slm_golden_ops_start, ops_len()));
}

/* Q, K and V with their biases against ggml (#1165): the NEON Q4_K path on
 * ARM64, scalar on x86-64. */
static void test_golden_qkv_bias(void)
{
    TEST_ASSERT_EQUAL_INT(0, rust_slm_golden_check(GOLDEN_QKV_BIAS, 0u,
                                                   slm_golden_qkv_bias_start, qkv_bias_len()));
}

/* Position 0: RoPE is the identity and attention has one entry, so everything
 * but Q, K and the softmax, which test_golden_greedy_logits covers. */
static void test_golden_first_step_logits(void)
{
    int idx = -1;
    load_tiny(&idx);
    rust_slm_backend_reset();
    TEST_ASSERT_EQUAL_INT(0, rust_slm_golden_check(GOLDEN_FIRST_STEP, (uint32_t)idx,
                                                   slm_golden_greedy_start, greedy_len()));
    assert_backends("first_step_logits");
    unload_tiny(idx);
}

static void test_golden_ffi_first_token(void)
{
    check_prompt("first.text", "first.tokens");
}

static void test_golden_greedy_logits(void)
{
    int idx = -1;
    load_tiny(&idx);
    rust_slm_backend_reset();
    TEST_ASSERT_EQUAL_INT(0, rust_slm_golden_check(GOLDEN_GREEDY, (uint32_t)idx,
                                                   slm_golden_greedy_start, greedy_len()));
    assert_backends("greedy_logits");
    unload_tiny(idx);
}

static void test_golden_ffi_greedy(void)
{
    check_prompt("prompt.text", "greedy.tokens");
}

int test_suite_slm_golden(void)
{
    UnityBegin("SLM Golden Tests");

    RUN_TEST(test_golden_ops);
    RUN_TEST(test_golden_rope);
    RUN_TEST(test_golden_qkv_bias);
    RUN_TEST(test_golden_first_step_logits);
    RUN_TEST(test_golden_ffi_first_token);
    RUN_TEST(test_golden_greedy_logits);
    RUN_TEST(test_golden_ffi_greedy);

    return (int)UnityEnd();
}
