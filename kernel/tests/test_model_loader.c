/*
 * test_model_loader.c - Tests for the ONNX model loader
 *
 * Calls into Rust model loader test suite and verifies C-side FFI.
 * Also includes Unity-style C tests for FFI boundary validation.
 */

#include "test_harness.h"
#include "unity.h"
#include "component.h"
#include "slm_ffi.h"
#include "task.h"
#include "uart.h"
#include "string.h"
#include <stddef.h>
#include <stdint.h>

/* ============================================================================
 * Unity C-side FFI boundary tests
 *
 * These tests verify that the Rust FFI functions handle NULL pointers,
 * invalid indices, and other edge cases correctly from the C side.
 * ============================================================================ */

/* Test: rust_model_load with NULL name returns -1 */
static void test_model_load_null_name(void)
{
    uint8_t dummy_data[] = { 0x01, 0x02, 0x03, 0x04 };
    int result = rust_model_load(NULL, dummy_data, sizeof(dummy_data));
    TEST_ASSERT_EQUAL_INT(-1, result);
}

/* Test: rust_model_load with NULL data returns -1 */
static void test_model_load_null_data(void)
{
    int result = rust_model_load("test_model", NULL, 100);
    TEST_ASSERT_EQUAL_INT(-1, result);
}

/* Test: rust_model_load with 0 length returns -1 */
static void test_model_load_zero_length(void)
{
    uint8_t dummy_data[] = { 0x01, 0x02 };
    int result = rust_model_load("test_model", dummy_data, 0);
    TEST_ASSERT_EQUAL_INT(-1, result);
}

/* Test: rust_model_get_info with invalid index returns -1 */
static void test_model_get_info_invalid_index(void)
{
    RustModelInfo info;
    int result = rust_model_get_info(999, &info);
    TEST_ASSERT_EQUAL_INT(-1, result);
}

/* Test: rust_model_find with NULL returns -1 */
static void test_model_find_null(void)
{
    int result = rust_model_find(NULL);
    TEST_ASSERT_EQUAL_INT(-1, result);
}

/* Test: rust_model_unload with invalid index returns -1 */
static void test_model_unload_invalid_index(void)
{
    int result = rust_model_unload(999);
    TEST_ASSERT_EQUAL_INT(-1, result);
}

/* Test: rust_model_count after init returns 0 */
static void test_model_count_after_init(void)
{
    rust_model_loader_init();
    uint32_t count = rust_model_count();
    TEST_ASSERT_EQUAL_UINT32(0, count);
}

/*
 * #1700: an initializer that declares more elements than it carries is
 * refused at load. y = MatMul(x, w), x is [1, 1], w is FP32 with one value;
 * dim is the first dimension of w ([dim, 1]), field the TensorProto field that
 * holds the value. The host tests in runtime/src/loader/registry.rs cover the
 * other cases.
 */
enum { ONNX_FLOAT_DATA = 4, ONNX_RAW_DATA = 9, ONNX_EXTERNAL_DATA = 13 };

static int load_matmul_model_from(uint8_t dim, uint8_t field)
{
    const uint8_t onnx[] = {
        0x3A, 0x4E,                                     /* graph */
        0x0A, 0x11, 0x0A, 0x01, 'x', 0x0A, 0x01, 'w',   /* node */
        0x12, 0x01, 'y', 0x22, 0x06, 'M', 'a', 't', 'M', 'u', 'l',
        0x2A, 0x0F, 0x08, dim, 0x08, 0x01, 0x10, 0x01,  /* initializer w */
        (uint8_t)(field << 3 | 2), 0x04, 0x00, 0x00, 0x80, 0x3F, 0x42, 0x01, 'w',
        0x5A, 0x13, 0x0A, 0x01, 'x', 0x12, 0x0E, 0x0A, 0x0C, 0x08, 0x01,
        0x12, 0x08, 0x0A, 0x02, 0x08, 0x01, 0x0A, 0x02, 0x08, 0x01,
        0x62, 0x13, 0x0A, 0x01, 'y', 0x12, 0x0E, 0x0A, 0x0C, 0x08, 0x01,
        0x12, 0x08, 0x0A, 0x02, 0x08, 0x01, 0x0A, 0x02, 0x08, 0x01,
    };
    return rust_model_load("shape_test", onnx, sizeof(onnx));
}

static int load_matmul_model(uint8_t dim)
{
    return load_matmul_model_from(dim, ONNX_FLOAT_DATA);
}

static void test_model_load_shape_mismatch(void)
{
    int idx = load_matmul_model(1);
    TEST_ASSERT_TRUE(idx >= 0);
    TEST_ASSERT_EQUAL_INT(0, rust_infer_and_print((uint32_t)idx));
    TEST_ASSERT_EQUAL_INT(0, rust_model_unload((uint32_t)idx));

    TEST_ASSERT_EQUAL_INT(-1, load_matmul_model(2));
    TEST_ASSERT_EQUAL_INT(-1, load_matmul_model(127));
    TEST_ASSERT_EQUAL_UINT32(0, rust_model_count());
}

/* y = x * w with w = 1.0, on FP32 bit patterns (x = 2.0). */
static void check_matmul_model(int idx)
{
    const uint32_t two = 0x40000000;
    uint32_t y = 0;

    TEST_ASSERT_EQUAL_INT(1, rust_infer((uint32_t)idx, (const void *)&two, 1,
                                        (void *)&y, 1));
    TEST_ASSERT_EQUAL_HEX32(two, y);
}

/*
 * #1726: raw_data is field 9. It was read from field 13, external_data, so such
 * a model loaded and its inference failed.
 */
static void test_model_load_raw_data(void)
{
    int idx = load_matmul_model_from(1, ONNX_RAW_DATA);

    TEST_ASSERT_TRUE(idx >= 0);
    check_matmul_model(idx);
    TEST_ASSERT_EQUAL_INT(0, rust_model_unload((uint32_t)idx));

    TEST_ASSERT_EQUAL_INT(-1, load_matmul_model_from(2, ONNX_RAW_DATA));
    TEST_ASSERT_EQUAL_INT(-2, load_matmul_model_from(1, ONNX_EXTERNAL_DATA));
    TEST_ASSERT_EQUAL_UINT32(0, rust_model_count());
}

/*
 * #1727: Reshape of the scalar s to t = [-1, 5] gave [0, 5], and Flatten
 * divided by the 0 and halted the kernel. The inference fails instead, and the
 * next one of a good model is right. The host tests in
 * runtime/src/inference/engine.rs cover the other Reshape targets.
 */
static void test_model_infer_zero_dimension(void)
{
    static const uint8_t onnx[] = {
        0x3A, 0x72,                                     /* graph */
        0x0A, 0x12, 0x0A, 0x01, 's', 0x0A, 0x01, 't',   /* z = Reshape(s, t) */
        0x12, 0x01, 'z', 0x22, 0x07, 'R', 'e', 's', 'h', 'a', 'p', 'e',
        0x0A, 0x0F, 0x0A, 0x01, 'z', 0x12, 0x01, 'y',   /* y = Flatten(z) */
        0x22, 0x07, 'F', 'l', 'a', 't', 't', 'e', 'n',
        0x2A, 0x0B, 0x10, 0x01, 0x22, 0x04, 0x00, 0x00, 0x80, 0x3F,
        0x42, 0x01, 's',                                /* s, FP32 scalar */
        0x2A, 0x14, 0x08, 0x02, 0x10, 0x07, 0x3A, 0x0B, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x01, 0x05,
        0x42, 0x01, 't',                                /* t, int64 {-1, 5} */
        0x5A, 0x13, 0x0A, 0x01, 'x', 0x12, 0x0E, 0x0A, 0x0C, 0x08, 0x01,
        0x12, 0x08, 0x0A, 0x02, 0x08, 0x01, 0x0A, 0x02, 0x08, 0x01,
        0x62, 0x13, 0x0A, 0x01, 'y', 0x12, 0x0E, 0x0A, 0x0C, 0x08, 0x01,
        0x12, 0x08, 0x0A, 0x02, 0x08, 0x01, 0x0A, 0x02, 0x08, 0x01,
    };
    int good = load_matmul_model(1);
    int bad = rust_model_load("zero_dim", onnx, sizeof(onnx));

    TEST_ASSERT_TRUE(good >= 0);
    TEST_ASSERT_TRUE(bad >= 0);
    check_matmul_model(good);
    TEST_ASSERT_EQUAL_INT(-3, rust_infer_and_print((uint32_t)bad));
    check_matmul_model(good);

    TEST_ASSERT_EQUAL_INT(0, rust_model_unload((uint32_t)bad));
    TEST_ASSERT_EQUAL_INT(0, rust_model_unload((uint32_t)good));
}

/* ============================================================================
 * Test Suite Runner
 * ============================================================================ */

int test_suite_model_loader(void)
{
    /*
     * Part 1: Rust-side model loader tests (protobuf parsing, ONNX parsing,
     * graph construction, registry lifecycle, error/edge cases).
     */
    int failures = rust_model_loader_test();

    /*
     * Part 2: C-side FFI boundary tests using Unity framework.
     * These verify that the Rust FFI functions correctly reject invalid
     * arguments passed from C code.
     */
    UnityBegin("Model Loader FFI Tests");

    RUN_TEST(test_model_load_null_name);
    RUN_TEST(test_model_load_null_data);
    RUN_TEST(test_model_load_zero_length);
    RUN_TEST(test_model_get_info_invalid_index);
    RUN_TEST(test_model_find_null);
    RUN_TEST(test_model_unload_invalid_index);
    RUN_TEST(test_model_count_after_init);
    RUN_TEST(test_model_load_shape_mismatch);
    RUN_TEST(test_model_load_raw_data);
    RUN_TEST(test_model_infer_zero_dimension);

    failures += UnityEnd();

    return failures;
}

/* ============================================================================
 * Inference engine tests
 * ============================================================================ */

/*
 * Note: These tests use uint32_t arrays cast to float* to avoid
 * floating-point operations in -mgeneral-regs-only kernel code.
 * The Rust FFI functions only check for NULL pointers at this level.
 */

static void test_infer_null_input(void)
{
    uint32_t output[10];
    int result = rust_infer(0, NULL, 784, (void *)output, 10);
    TEST_ASSERT_EQUAL_INT(-1, result);
}

static void test_infer_null_output(void)
{
    uint32_t input[4];
    memset(input, 0, sizeof(input));
    int result = rust_infer(0, (const void *)input, 4, NULL, 10);
    TEST_ASSERT_EQUAL_INT(-1, result);
}

static void test_infer_invalid_model(void)
{
    uint32_t input[4];
    uint32_t output[4];
    memset(input, 0, sizeof(input));
    memset(output, 0, sizeof(output));
    int result = rust_infer(99, (const void *)input, 4, (void *)output, 4);
    TEST_ASSERT_TRUE(result < 0);
}

/*
 * rust_infer_and_print error/success-path coverage.
 *
 * The function was reworked alongside rust_infer_buf_and_print to
 * (a) lift its OUTPUT array off `static mut` so two concurrent shell
 * sessions can't race it, (b) reject `result == 0` from the engine
 * with -3 instead of a misleading "predicted class 0", and (c) cap
 * the argmax loop at output.len() so a future engine drift can't
 * panic-abort the kernel via an OOB index. Tests below pin the
 * invalid-index and success-path contracts; the result==0 / OOB
 * branches are dormant today (engine never produces those shapes
 * for MNIST) but the cap + early-return are belt-and-braces.
 */
static void test_infer_and_print_invalid_model(void)
{
    int result = rust_infer_and_print(99);
    TEST_ASSERT_EQUAL_INT(-1, result);
}

static void test_infer_and_print_success_path(void)
{
    /* Load built-in MNIST so model index returned by load is valid.
     * rust_infer_and_print uses an internal zero-input buffer so we
     * don't need to prepare features here. */
    int idx = rust_model_load_builtin_mnist();
    TEST_ASSERT_MESSAGE(idx >= 0, "MNIST load must succeed");

    int result = rust_infer_and_print((uint32_t)idx);
    TEST_ASSERT_EQUAL_INT(0, result);

    /* Clean up so subsequent tests start with a fresh registry. */
    (void)rust_model_unload((uint32_t)idx);
}

/*
 * rust_infer_buf_and_print contract checks. Same -1/-2/-3 mapping the
 * shell `model infer-file` command uses; pin each input-validation
 * branch.
 */
static void test_infer_buf_and_print_null_input(void)
{
    /* SAFETY: even with a non-existent model index, the NULL/0
     * checks fire before the registry lookup, so -2 is expected
     * before any model state is touched. */
    int result = rust_infer_buf_and_print(0, NULL, 784);
    TEST_ASSERT_EQUAL_INT(-2, result);
}

static void test_infer_buf_and_print_zero_floats(void)
{
    uint32_t buf[1] = { 0 };
    int result = rust_infer_buf_and_print(0, (const float *)buf, 0);
    TEST_ASSERT_EQUAL_INT(-2, result);
}

static void test_infer_buf_and_print_invalid_model(void)
{
    uint32_t buf[1] = { 0 };
    int result = rust_infer_buf_and_print(99, (const float *)buf, 1);
    TEST_ASSERT_EQUAL_INT(-1, result);
}

static void test_infer_buf_and_print_success_path(void)
{
    /* Zero-bit-pattern uint32_t array doubles as a 784-element fp32
     * zero buffer; lets the test stay -mgeneral-regs-only-clean. */
    static uint32_t mnist_zero_input[784];
    memset(mnist_zero_input, 0, sizeof(mnist_zero_input));

    int idx = rust_model_load_builtin_mnist();
    TEST_ASSERT_MESSAGE(idx >= 0, "MNIST load must succeed");

    int result = rust_infer_buf_and_print((uint32_t)idx,
                                          (const float *)mnist_zero_input,
                                          784);
    /* Success returns argmax (>= 0). With zero input, the value
     * depends on bias terms — pin only the contract (non-negative
     * AND inside the OUTPUT buffer length) to keep the test stable
     * across model retraining. */
    TEST_ASSERT_MESSAGE(result >= 0,
        "buf inference with valid model + 784 fp32 zeros must return argmax >= 0");
    TEST_ASSERT_MESSAGE(result < 64,
        "argmax must be within the OUTPUT buffer length (64)");

    (void)rust_model_unload((uint32_t)idx);
}

int test_suite_inference(void)
{
    /* Part 1: Rust-side inference tests */
    int failures = rust_inference_test();

    /* Part 1b: Dynamic batching scheduler tests (#857). Runs after
     * the core inference tests so MNIST is loaded and the engine
     * warmed up. */
    failures += rust_batch_inference_test();

    /* Part 2: C-side FFI boundary tests */
    UnityBegin("Inference FFI Tests");

    RUN_TEST(test_infer_null_input);
    RUN_TEST(test_infer_null_output);
    RUN_TEST(test_infer_invalid_model);
    RUN_TEST(test_infer_and_print_invalid_model);
    RUN_TEST(test_infer_and_print_success_path);
    RUN_TEST(test_infer_buf_and_print_null_input);
    RUN_TEST(test_infer_buf_and_print_zero_floats);
    RUN_TEST(test_infer_buf_and_print_invalid_model);
    RUN_TEST(test_infer_buf_and_print_success_path);

    failures += UnityEnd();

    return failures;
}

/* ============================================================================
 * GPU compute integration tests
 * ============================================================================ */

static void test_slm_gpu_available_returns(void)
{
    int result = slm_gpu_available();
    TEST_ASSERT_TRUE(result == 0 || result == 1);
}

static void test_slm_gpu_get_info_fills_struct(void)
{
    RustGpuInfo info;
    memset(&info, 0xFF, sizeof(info));
    int result = slm_gpu_get_info(&info);
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_TRUE(info.name[0] != 0xFF);
}

static void test_slm_gpu_get_info_null_returns_error(void)
{
    int result = slm_gpu_get_info(NULL);
    TEST_ASSERT_EQUAL_INT(-1, result);
}

int test_suite_gpu_compute(void)
{
    /* Part 1: Rust-side GPU compute tests */
    int failures = rust_gpu_compute_test();

    /* Part 2: C-side FFI tests */
    UnityBegin("GPU Compute FFI Tests");

    RUN_TEST(test_slm_gpu_available_returns);
    RUN_TEST(test_slm_gpu_get_info_fills_struct);
    RUN_TEST(test_slm_gpu_get_info_null_returns_error);

    failures += UnityEnd();

    return failures;
}

/* ============================================================================
 * Component integration tests (M5)
 * ============================================================================ */

static void test_infer_classify_invalid_model(void)
{
    int result = rust_infer_classify(99);
    TEST_ASSERT_EQUAL_INT(-1, result);
}

/*
 * rust_infer_classify success-path coverage. Mirrors the print-variant
 * success tests above. This pins the post-hardening contract of
 * rust_infer_classify after lifting CLASSIFY_OUTPUT off `static mut`
 * and capping the argmax loop at output.len(). Because zero input
 * produces a deterministic argmax for a given MNIST snapshot but not
 * a stable one across model retraining, the assertion only pins the
 * contract (non-negative AND inside the OUTPUT buffer length), not a
 * specific class.
 */
static void test_infer_classify_success_path(void)
{
    int idx = rust_model_load_builtin_mnist();
    TEST_ASSERT_MESSAGE(idx >= 0, "MNIST load must succeed");

    int result = rust_infer_classify((uint32_t)idx);
    TEST_ASSERT_MESSAGE(result >= 0,
        "classify with valid model must return argmax >= 0");
    TEST_ASSERT_MESSAGE(result < 64,
        "argmax must be within the OUTPUT buffer length (64)");

    (void)rust_model_unload((uint32_t)idx);
}

/*
 * Test hot-swap of components with subscription preservation.
 *
 * Starts sensor_monitor, swaps it with a new sensor_monitor instance,
 * verifies the swap returns a valid component index (subscriptions
 * are preserved internally by component_hot_swap).
 */
extern int component_run(const char *name);
extern int component_hot_swap(const char *old_name, const char *new_name);
extern void yield(void);

static void cleanup_all_components(void)
{
    for (uint32_t i = 0; i < COMPONENT_MAX_COUNT; i++) {
        component_unregister(i);
    }
}

static void test_component_hot_swap(void)
{
    cleanup_all_components();

    /* Start sensor_monitor */
    int idx = component_run("sensor_monitor");
    TEST_ASSERT_TRUE(idx >= 0);

    /* The registry names the task that runs it (#1563). */
    component_info_t info;
    TEST_ASSERT_EQUAL(0, component_get_info((uint32_t)idx, &info));
    uint32_t old_task = info.task_id;
    TEST_ASSERT_NOT_EQUAL(0, old_task);
    TEST_ASSERT_EQUAL(idx, component_find_by_task(old_task));

    /* Give it a tick to start and subscribe */
    yield();

    /* Hot-swap sensor_monitor with itself (new instance) */
    int new_idx = component_hot_swap("sensor_monitor", "sensor_monitor");
    TEST_ASSERT_TRUE(new_idx >= 0);
    /* New index may differ from old — both are valid */

    /* The new task runs the component now; the old one is gone (#1174). */
    TEST_ASSERT_TRUE(task_get(old_task) == NULL);
    TEST_ASSERT_EQUAL(0, component_get_info((uint32_t)new_idx, &info));
    TEST_ASSERT_NOT_EQUAL(0, info.task_id);
    TEST_ASSERT_NOT_EQUAL(old_task, info.task_id);
    TEST_ASSERT_EQUAL(new_idx, component_find_by_task(info.task_id));
    TEST_ASSERT_EQUAL(-1, component_find_by_task(old_task));

    /* Give new instance a tick to run */
    yield();

    cleanup_all_components();
}

int test_suite_components_m5(void)
{
    /* Part 1: Rust-side component tests */
    int failures = rust_component_test();

    /* Part 2: C-side FFI tests */
    UnityBegin("Component FFI Tests");

    RUN_TEST(test_infer_classify_invalid_model);
    RUN_TEST(test_infer_classify_success_path);
    RUN_TEST(test_component_hot_swap);

    failures += UnityEnd();

    return failures;
}
