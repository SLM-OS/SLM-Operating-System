/*
 * test_camera.c — Direct C-API tests for the camera module + static
 * pins for the Tegra234 clock-id constants.
 *
 * The Lua-binding tests in `test_lua.c` exercise the same code through
 * `slm.camera.*`. These tests live alongside the C implementation so a
 * future maintainer who breaks `camera_open` or `camera_preprocess_mnist`
 * gets a focused failure here before the Lua suite reports a less-
 * obvious "MD5 mismatch" downstream.
 *
 * The static_assert block at the bottom pins every clock / reset /
 * power-domain ID exposed by `kernel/include/tegra234_clocks.h`. Any
 * accidental drift (e.g. someone re-deriving the header from a
 * different upstream version) trips a compile-time error before
 * boot — much faster than discovering the problem on hardware when
 * the wrong clock gates the wrong peripheral.
 */

#include "unity.h"
#include "../include/camera.h"
#include "../include/camrtc.h"
#include "../include/camrtc_capture.h"
#include "../include/camrtc_channels.h"
#include "../include/camrtc_ivc.h"
#include "../include/camrtc_layout.h"
#include "../include/gpio_tegra.h"
#include "../include/i2c_tegra.h"
#include "../include/imx219.h"
#include "../include/imx219_session.h"
#include "../include/nvcsi.h"
#include "../include/platform.h"
#include "../include/tegra234_clocks.h"
#include "../include/boot_source.h"
#include "../include/bpmp.h"
#include "../include/pi_mutex.h"
#include "../include/sched.h"
#include "../include/task.h"

#include <stdint.h>
#include <stddef.h>

/* The mock backend's embedded RAW10 frame is exposed as weak symbols.
 * If MOCK_CAMERA_FRAME=OFF at build time, both pointers resolve to
 * NULL — the C-API tests skip in that case rather than failing. */
extern const uint8_t mock_camera_frame_start[] __attribute__((weak));
extern const uint8_t mock_camera_frame_end[]   __attribute__((weak));

static int mock_frame_embedded(void)
{
    return mock_camera_frame_start != NULL
        && mock_camera_frame_end   != NULL;
}

/* ---- cam_i2c "not powered" guard fixture (#1235) ----
 *
 * The tegra_i2c transfer engine and its guard (kernel/drivers/i2c/
 * i2c_tegra_xfer.c) are built on every platform. These tests point a
 * bus at fake_i2c_regs, a RAM stand-in for the controller's register
 * window, so a call that gets past the guard reads and writes RAM
 * instead of a device. Two observables then show whether it did:
 *   - tegra_i2c_test_mmio_accesses, counted by the shared MMIO
 *     accessors in test kernels (reads as well as writes), and
 *   - the poison pattern in fake_i2c_regs (writes).
 * Without the guard every refused-call test below sees accesses and
 * fails by name, instead of the board stopping on an unpowered block. */

#define FAKE_I2C_REG_WORDS 64u          /* covers offsets 0x000-0x0FC */
#define FAKE_I2C_POISON    0xA5A5A5A5u

static uint32_t fake_i2c_regs[FAKE_I2C_REG_WORDS];
static struct tegra_i2c_bus test_i2c_bus;

static uint32_t i2c_mmio_count(void)
{
#if defined(ENABLE_BOOT_TESTS)
    return __atomic_load_n(&tegra_i2c_test_mmio_accesses, __ATOMIC_RELAXED);
#else
    return 0u;
#endif
}

/* tegra_i2c_init calls (it does MMIO with no powered check by design).
 * Both counters are only read by QEMU-branch test code. */
[[maybe_unused]] static uint32_t i2c_init_count(void)
{
#if defined(ENABLE_BOOT_TESTS)
    return __atomic_load_n(&tegra_i2c_test_init_calls, __ATOMIC_RELAXED);
#else
    return 0u;
#endif
}

/* camrtc_capture_init calls (the first step of the RCE bring-up). */
[[maybe_unused]] static uint32_t camrtc_init_count(void)
{
#if defined(ENABLE_BOOT_TESTS)
    return __atomic_load_n(&camrtc_test_capture_init_calls, __ATOMIC_RELAXED);
#else
    return 0u;
#endif
}

static void fake_i2c_regs_poison(void)
{
    for (uint32_t i = 0; i < FAKE_I2C_REG_WORDS; i++) {
        ((volatile uint32_t *)fake_i2c_regs)[i] = FAKE_I2C_POISON;
    }
}

static bool fake_i2c_regs_untouched(void)
{
    for (uint32_t i = 0; i < FAKE_I2C_REG_WORDS; i++) {
        if (((volatile uint32_t *)fake_i2c_regs)[i] != FAKE_I2C_POISON) {
            return false;
        }
    }
    return true;
}

/* A private bus on the RAM register file, powered or not. */
static struct tegra_i2c_bus *test_bus_setup(bool powered)
{
    fake_i2c_regs_poison();
    test_i2c_bus = (struct tegra_i2c_bus){
        .base     = (uintptr_t)fake_i2c_regs,
        .clk_id   = 0u,
        .reset_id = -1,
        .name     = "test_i2c",
        .lock     = SPINLOCK_INIT,
        .powered  = powered,
    };
    return &test_i2c_bus;
}

/* Point the real tegra_i2c_cam_bus at the RAM register file and mark it
 * unpowered for the imx219-level tests, so a missing guard shows up as
 * counted accesses rather than real MMIO. cam_bus_restore() puts the
 * saved state back. The test harness runs single-threaded and nothing
 * else uses the camera bus during the suite. */
static uintptr_t saved_cam_base;
static bool      saved_cam_powered;
static bool      saved_cam_warned;

static void cam_bus_borrow(bool powered)
{
    irq_flags_t f = spin_lock_irqsave(&tegra_i2c_cam_bus.lock);
    saved_cam_base    = tegra_i2c_cam_bus.base;
    saved_cam_powered = tegra_i2c_cam_bus.powered;
    saved_cam_warned  = tegra_i2c_cam_bus.not_powered_warned;
    tegra_i2c_cam_bus.base    = (uintptr_t)fake_i2c_regs;
    tegra_i2c_cam_bus.powered = powered;
    spin_unlock_irqrestore(&tegra_i2c_cam_bus.lock, f);
    fake_i2c_regs_poison();
}

static void cam_bus_borrow_unpowered(void)
{
    cam_bus_borrow(false);
}

static void cam_bus_restore(void)
{
    irq_flags_t f = spin_lock_irqsave(&tegra_i2c_cam_bus.lock);
    tegra_i2c_cam_bus.base               = saved_cam_base;
    tegra_i2c_cam_bus.not_powered_warned = saved_cam_warned;
    __atomic_store_n(&tegra_i2c_cam_bus.powered, saved_cam_powered,
                     __ATOMIC_RELEASE);
    spin_unlock_irqrestore(&tegra_i2c_cam_bus.lock, f);
}

/* ---- camera_open ---- */

/*
 * Test: camera_open with a recognised mock backend fills the frame
 * descriptor with the IMX219 binned-mode geometry. Skipped when the
 * mock isn't embedded.
 */
static void test_camera_open_mock(void)
{
    if (!mock_frame_embedded()) {
        TEST_IGNORE_MESSAGE("MOCK_CAMERA_FRAME=OFF — mock backend skipped");
    }
    struct camera_frame frame;
    int rc = camera_open("mock", &frame);
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_NOT_NULL(frame.data);
    TEST_ASSERT_EQUAL_UINT(1640u * 1232u * 10u / 8u, (unsigned)frame.size);
    TEST_ASSERT_EQUAL_UINT(1640u, frame.width);
    TEST_ASSERT_EQUAL_UINT(1232u, frame.height);
    TEST_ASSERT_EQUAL_UINT(CAMERA_BAYER_RGGB, frame.bayer);
    TEST_ASSERT_EQUAL_UINT(CAMERA_FORMAT_RAW10_PACKED, frame.format);
}

/*
 * Test: camera_open rejects unknown backend names with -1, regardless
 * of whether the mock is embedded.
 */
static void test_camera_open_unknown_returns_minus_one(void)
{
    struct camera_frame frame;
    /* "imx219-0" is recognised on JETSON_ORIN_NANO builds (returns
     * 0 or -3 depending on whether the sensor is actually wired);
     * on every other platform the dispatch resolves to -2
     * ("backend not built"). Either way, it's NOT -1 — that's
     * reserved for "unknown name". */
#if !defined(PLATFORM_JETSON_ORIN_NANO)
    TEST_ASSERT_EQUAL_INT(-2, camera_open("imx219-0", &frame));
#endif
    TEST_ASSERT_EQUAL_INT(-1, camera_open("",         &frame));
    TEST_ASSERT_EQUAL_INT(-1, camera_open("nonsense", &frame));
}

/*
 * Test: camera_open's imx219-0 return-code mapping keeps "cam_i2c not
 * powered" distinct from a capture failure (#1235): IMX219_ERR_NOT_POWERED
 * becomes CAMERA_ERR_NOT_POWERED, every other failure stays -3. Before
 * this, every imx219 error became -3, so a refusal and a real capture
 * failure (no sensor wired) could not be told apart.
 */
static void test_camera_open_rc_maps_not_powered_distinctly(void)
{
    TEST_ASSERT_EQUAL_INT(0, camera_open_rc_from_imx219(0));
    TEST_ASSERT_EQUAL_INT(CAMERA_ERR_NOT_POWERED,
                          camera_open_rc_from_imx219(IMX219_ERR_NOT_POWERED));
    TEST_ASSERT_EQUAL_INT(-3, camera_open_rc_from_imx219(-1));
    TEST_ASSERT_EQUAL_INT(-3, camera_open_rc_from_imx219(-2));
    TEST_ASSERT_EQUAL_INT(-3, camera_open_rc_from_imx219(-4));
    /* The new code collides with no other camera_open code. */
    TEST_ASSERT_TRUE(CAMERA_ERR_NOT_POWERED != -1);
    TEST_ASSERT_TRUE(CAMERA_ERR_NOT_POWERED != -2);
    TEST_ASSERT_TRUE(CAMERA_ERR_NOT_POWERED != -3);
}

/*
 * Test: a capture on an unpowered cam_i2c bus returns
 * IMX219_ERR_NOT_POWERED with no I2C MMIO, leaves *out untouched, and
 * does not bring up the RCE session (camrtc stays uninitialised, so its
 * CH_SETUP region is still 0). Replaces the old UEFI-refusal test:
 * the bus guard, not the boot source, is the safety net now.
 *
 * QEMU: nothing can power the bus (tegra_i2c_init is a stub), so the
 * capture wrapper's bus check must refuse; without it the call would
 * reach the capture pipeline stub and return -1.
 *
 * Jetson: only run where the refusal is reachable without real
 * hardware side effects, a cam_i2c bus marked wedged. An unpowered bus
 * that is not wedged gets a fresh bring-up from the capture path's bus
 * check (a BPMP reset pulse and tegra_i2c_init), which may power it and
 * run a real capture, and a powered bus captures for real. The wedged
 * refusal is IMX219_ERR_BUS_WEDGED, which camera_open reports as -3
 * (camera_open_rc_from_imx219), and it leaves the flag set.
 */
static void test_camera_imx219_capture_refused_when_bus_unpowered(void)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    if (tegra_i2c_bus_is_powered(&tegra_i2c_cam_bus) || !imx219_cam_bus_is_wedged()) {
        TEST_IGNORE_MESSAGE("Jetson: cam_i2c is not wedged, so a capture would "
                            "bring it up or run for real (refusal checked on QEMU)");
    }
    struct camera_frame frame = { .width = 0xC0FFEEu };
    TEST_ASSERT_EQUAL_INT(-3, camera_open("imx219-0", &frame));
    TEST_ASSERT_TRUE(imx219_cam_bus_is_wedged());
    TEST_ASSERT_EQUAL_HEX32(0xC0FFEEu, frame.width);
    TEST_ASSERT_EQUAL_HEX64(0ull, (uint64_t)camrtc_ch_setup_region_phys());
#else
    cam_bus_borrow_unpowered();
    uint32_t before = i2c_mmio_count();
    uint32_t rce_before = camrtc_init_count();
    struct camera_frame frame = { .width = 0xC0FFEEu };
    int rc = imx219_capture_one_frame(&frame);
    uint32_t after = i2c_mmio_count();
    uint32_t rce_after = camrtc_init_count();
    bool untouched = fake_i2c_regs_untouched();
    cam_bus_restore();

    TEST_ASSERT_EQUAL_INT(IMX219_ERR_NOT_POWERED, rc);
    /* The RCE bring-up never started (the CH_SETUP check below is a
     * stub on QEMU, so this counter is the real observable). */
    TEST_ASSERT_EQUAL_UINT32(rce_before, rce_after);
    TEST_ASSERT_EQUAL_INT(CAMERA_ERR_NOT_POWERED, camera_open_rc_from_imx219(rc));
    TEST_ASSERT_EQUAL_UINT32(before, after);
    TEST_ASSERT_TRUE(untouched);
    TEST_ASSERT_EQUAL_HEX32(0xC0FFEEu, frame.width);
    TEST_ASSERT_EQUAL_HEX64(0ull, (uint64_t)camrtc_ch_setup_region_phys());
#endif
}

/*
 * Test: camera_open rejects NULL inputs without dereferencing.
 */
static void test_camera_open_null_safe(void)
{
    struct camera_frame frame;
    TEST_ASSERT_EQUAL_INT(-1, camera_open(NULL, &frame));
    TEST_ASSERT_EQUAL_INT(-1, camera_open("mock", NULL));
    TEST_ASSERT_EQUAL_INT(-1, camera_open(NULL, NULL));
}

/* ---- camera_preprocess_mnist ---- */

/*
 * Test: camera_preprocess_mnist rejects bad arguments before touching
 * the input. NULL pointers, undersized output capacity, and
 * unsupported geometry all return negative without crashing.
 */
static void test_camera_preprocess_bad_args(void)
{
    /* A small dummy buffer — we never read from it because the geometry
     * check fires first for the non-NULL cases. */
    uint8_t dummy_in[64]  = {0};
    uint8_t dummy_out[CAMERA_MNIST_OUT_BYTES] = {0};

    /* NULL guards. */
    TEST_ASSERT_EQUAL_INT(-1, camera_preprocess_mnist(
        NULL, sizeof(dummy_in), 1640u, 1232u, CAMERA_BAYER_RGGB,
        CAMERA_FORMAT_RAW10_PACKED, false, false, CAMERA_NORMALIZE_NONE,
        dummy_out, sizeof(dummy_out)));
    TEST_ASSERT_EQUAL_INT(-1, camera_preprocess_mnist(
        dummy_in, sizeof(dummy_in), 1640u, 1232u, CAMERA_BAYER_RGGB,
        CAMERA_FORMAT_RAW10_PACKED, false, false, CAMERA_NORMALIZE_NONE, NULL, sizeof(dummy_out)));

    /* out_capacity too small. */
    TEST_ASSERT_EQUAL_INT(-1, camera_preprocess_mnist(
        dummy_in, sizeof(dummy_in), 1640u, 1232u, CAMERA_BAYER_RGGB,
        CAMERA_FORMAT_RAW10_PACKED, false, false, CAMERA_NORMALIZE_NONE, dummy_out, CAMERA_MNIST_OUT_BYTES - 1u));

    /* Wrong geometry — only 1640x1232 supported today. */
    TEST_ASSERT_EQUAL_INT(-2, camera_preprocess_mnist(
        dummy_in, sizeof(dummy_in), 640u, 480u, CAMERA_BAYER_RGGB,
        CAMERA_FORMAT_RAW10_PACKED, false, false, CAMERA_NORMALIZE_NONE,
        dummy_out, sizeof(dummy_out)));
    TEST_ASSERT_EQUAL_INT(-2, camera_preprocess_mnist(
        dummy_in, sizeof(dummy_in), 1640u, 1232u, CAMERA_BAYER_GRBG,
        CAMERA_FORMAT_RAW10_PACKED, false, false, CAMERA_NORMALIZE_NONE,
        dummy_out, sizeof(dummy_out)));

    /* Unknown format — must reject before reading data. */
    TEST_ASSERT_EQUAL_INT(-2, camera_preprocess_mnist(
        dummy_in, sizeof(dummy_in), 1640u, 1232u, CAMERA_BAYER_RGGB,
        99u, false, false, CAMERA_NORMALIZE_NONE, dummy_out, sizeof(dummy_out)));

    /* Right geometry but data_len smaller than the frame requires. */
    TEST_ASSERT_EQUAL_INT(-1, camera_preprocess_mnist(
        dummy_in, sizeof(dummy_in), 1640u, 1232u, CAMERA_BAYER_RGGB,
        CAMERA_FORMAT_RAW10_PACKED, false, false, CAMERA_NORMALIZE_NONE,
        dummy_out, sizeof(dummy_out)));
}

/*
 * Test: camera_preprocess_mnist on the embedded mock frame produces
 * the same 3,136-byte output the Lua-side test pins. Direct-C-API
 * counterpart of test_slm_camera_preprocess_mnist_md5 in test_lua.c
 * — catches breakage in the C function before it surfaces through the
 * Lua binding. Skipped when MOCK_CAMERA_FRAME=OFF.
 */
static void test_camera_preprocess_mock_first_pixel(void)
{
    if (!mock_frame_embedded()) {
        TEST_IGNORE_MESSAGE("MOCK_CAMERA_FRAME=OFF — mock backend skipped");
    }
    struct camera_frame frame;
    TEST_ASSERT_EQUAL_INT(0, camera_open("mock", &frame));

    uint8_t out[CAMERA_MNIST_OUT_BYTES];
    int rc = camera_preprocess_mnist(frame.data, frame.size,
                                     frame.width, frame.height,
                                     frame.bayer, frame.format,
                                     /*invert=*/false,
                                     /*center_crop=*/false,
                                     CAMERA_NORMALIZE_NONE,
                                     out, sizeof(out));
    TEST_ASSERT_EQUAL_INT(0, rc);

    /* The mock frame derives from a centred MNIST digit ("3"); the
     * outermost pixel is part of the black background after the
     * centred 1232x1232 crop. Pin the IEEE 754 bit pattern of pixel
     * (0, 0) to 0x00000000 to verify the algorithm exited cleanly
     * without (e.g.) writing uninitialised stack data. */
    uint32_t bits;
    __builtin_memcpy(&bits, &out[0], sizeof(bits));
    TEST_ASSERT_EQUAL_HEX32(0x00000000u, bits);
}

/*
 * Test: T_R16 and RAW10_PACKED produce byte-identical fp32 output
 * when the high-8-bit samples match. Synthesises a 4 MB T_R16
 * buffer from the embedded mock RAW10 frame, runs preprocess on
 * both, and asserts the outputs are equal. Catches regressions in
 * `t_r16_hi8` (the IMX219 backend's read path) without needing
 * real Jetson hardware. Skipped when MOCK_CAMERA_FRAME=OFF.
 */
static uint8_t t_r16_synth_buffer[1640u * 1232u * 2u];

static void test_camera_preprocess_t_r16_matches_raw10(void)
{
    if (!mock_frame_embedded()) {
        TEST_IGNORE_MESSAGE("MOCK_CAMERA_FRAME=OFF — mock backend skipped");
    }
    struct camera_frame frame;
    TEST_ASSERT_EQUAL_INT(0, camera_open("mock", &frame));

    /* For each pixel, copy the RAW10 high-8 byte into the high byte
     * of a u16 (little-endian: byte[i*2 + 1]); leave the low byte
     * zero (matches `pad0_en=0` behaviour — VI writes the low 6
     * bits + 2 high bits of the 10-bit sample, but our reader
     * discards those anyway). */
    const uint8_t *raw10 = frame.data;
    for (uint32_t pi = 0; pi < 1640u * 1232u; pi++) {
        uint32_t group  = pi >> 2;
        uint32_t in_grp = pi & 3u;
        t_r16_synth_buffer[pi * 2u]     = 0u;
        t_r16_synth_buffer[pi * 2u + 1u] = raw10[group * 5u + in_grp];
    }

    uint8_t out_raw10[CAMERA_MNIST_OUT_BYTES];
    uint8_t out_t_r16[CAMERA_MNIST_OUT_BYTES];

    TEST_ASSERT_EQUAL_INT(0, camera_preprocess_mnist(
        frame.data, frame.size, frame.width, frame.height,
        frame.bayer, CAMERA_FORMAT_RAW10_PACKED,
        /*invert=*/false, /*center_crop=*/false, CAMERA_NORMALIZE_NONE,
        out_raw10, sizeof(out_raw10)));
    TEST_ASSERT_EQUAL_INT(0, camera_preprocess_mnist(
        t_r16_synth_buffer, sizeof(t_r16_synth_buffer),
        frame.width, frame.height, frame.bayer,
        CAMERA_FORMAT_T_R16,
        /*invert=*/false, /*center_crop=*/false, CAMERA_NORMALIZE_NONE,
        out_t_r16, sizeof(out_t_r16)));

    for (uint32_t i = 0; i < CAMERA_MNIST_OUT_BYTES; i++) {
        TEST_ASSERT_EQUAL_UINT8(out_raw10[i], out_t_r16[i]);
    }
}

/*
 * Test: invert=true must produce a complemented output relative to
 * invert=false for the same input. The math is num' = denom - num,
 * so for every cell, out[i] (invert=true) and out[i] (invert=false)
 * are fp32 values whose pre-division numerators sum to denom. After
 * fp32_div_bits, that round-trips to fp32 values that sum to ~1.0.
 *
 * Mock frame is partially black (numerator 0 → fp32 0.0) and partially
 * bright (numerator near denom → fp32 near 1.0). With invert=true the
 * mapping swaps. The test picks a couple of pixels at known positions
 * (one bright, one dark in the mock) and asserts the swap.
 */
static void test_camera_preprocess_invert_flips_polarity(void)
{
    if (!mock_frame_embedded()) {
        TEST_IGNORE_MESSAGE("MOCK_CAMERA_FRAME=OFF — mock backend skipped");
    }
    struct camera_frame frame;
    TEST_ASSERT_EQUAL_INT(0, camera_open("mock", &frame));

    uint8_t out_norm[CAMERA_MNIST_OUT_BYTES];
    uint8_t out_inv [CAMERA_MNIST_OUT_BYTES];

    TEST_ASSERT_EQUAL_INT(0, camera_preprocess_mnist(
        frame.data, frame.size, frame.width, frame.height,
        frame.bayer, frame.format,
        /*invert=*/false, /*center_crop=*/false,
        CAMERA_NORMALIZE_NONE,
        out_norm, sizeof(out_norm)));
    TEST_ASSERT_EQUAL_INT(0, camera_preprocess_mnist(
        frame.data, frame.size, frame.width, frame.height,
        frame.bayer, frame.format,
        /*invert=*/true,  /*center_crop=*/false,
        CAMERA_NORMALIZE_NONE,
        out_inv,  sizeof(out_inv)));

    /* For every cell, normal_fp32 + inverted_fp32 ≈ 1.0. Decode the
     * fp32 by reinterpreting the four bytes — kernel build is
     * little-endian with no float regs (-mgeneral-regs-only), so
     * use the integer bit pattern + a software comparison. The
     * sum-to-1 invariant collapses to: the two numerators sum to
     * denom = 968*255 = 246840 at full-frame block size. A simpler
     * stricter check works: cells that are 0.0 normal must be ~1.0
     * inverted, and cells that are ~1.0 normal must be 0.0 inverted.
     * Use the bit pattern: 0x00000000 == 0.0f, 0x3f800000 == 1.0f. */
    uint32_t saw_complement_pair = 0;
    for (uint32_t i = 0; i < CAMERA_MNIST_OUT_BYTES; i += 4) {
        uint32_t n, v;
        __builtin_memcpy(&n, out_norm + i, sizeof(n));
        __builtin_memcpy(&v, out_inv  + i, sizeof(v));
        if (n == 0u && v == 0x3f800000u) {
            saw_complement_pair++;
        }
        if (n == 0x3f800000u && v == 0u) {
            saw_complement_pair++;
        }
    }
    /* The mock contains both fully-dark and fully-bright cells, so
     * we should see at least one of each complement direction. */
    TEST_ASSERT_TRUE(saw_complement_pair >= 2u);
}

/*
 * Test: center_crop=true must produce different output than
 * center_crop=false for a frame whose content differs between the
 * full-frame and the centred 616×616 region. The mock frame is
 * MNIST-shaped digit centred in the source, so the center-crop
 * region has noticeably different green-channel statistics from
 * the full frame. Any nonzero difference proves the new arg path
 * is actually live (regression-catches the case where the arg is
 * accidentally dropped or hard-coded).
 */
static void test_camera_preprocess_center_crop_changes_output(void)
{
    if (!mock_frame_embedded()) {
        TEST_IGNORE_MESSAGE("MOCK_CAMERA_FRAME=OFF — mock backend skipped");
    }
    struct camera_frame frame;
    TEST_ASSERT_EQUAL_INT(0, camera_open("mock", &frame));

    uint8_t out_full[CAMERA_MNIST_OUT_BYTES];
    uint8_t out_crop[CAMERA_MNIST_OUT_BYTES];
    TEST_ASSERT_EQUAL_INT(0, camera_preprocess_mnist(
        frame.data, frame.size, frame.width, frame.height,
        frame.bayer, frame.format,
        /*invert=*/false, /*center_crop=*/false,
        CAMERA_NORMALIZE_NONE,
        out_full, sizeof(out_full)));
    TEST_ASSERT_EQUAL_INT(0, camera_preprocess_mnist(
        frame.data, frame.size, frame.width, frame.height,
        frame.bayer, frame.format,
        /*invert=*/false, /*center_crop=*/true,
        CAMERA_NORMALIZE_NONE,
        out_crop, sizeof(out_crop)));

    bool any_differ = false;
    for (uint32_t i = 0; i < CAMERA_MNIST_OUT_BYTES; i++) {
        if (out_full[i] != out_crop[i]) {
            any_differ = true;
            break;
        }
    }
    TEST_ASSERT_TRUE(any_differ);
}

/*
 * Test: camera_open populates the per-backend defaults.
 *   mock     → both false (MNIST-shape, full frame)
 *   imx219-0 → both true (raw photo data, wide-angle vignette)
 *
 * On QEMU only the mock branch is reachable; the imx219 branch
 * needs a Jetson build to capture, so it's not asserted here.
 */
static void test_camera_open_populates_recommended_defaults(void)
{
    if (!mock_frame_embedded()) {
        TEST_IGNORE_MESSAGE("MOCK_CAMERA_FRAME=OFF — mock backend skipped");
    }
    struct camera_frame frame = {0};
    TEST_ASSERT_EQUAL_INT(0, camera_open("mock", &frame));
    TEST_ASSERT_FALSE(frame.recommended_invert);
    TEST_ASSERT_FALSE(frame.recommended_center_crop);
}

/* ---- IMX219 runtime gain/exposure (admin bindings) ----
 *
 * The imx219_*_runtime_* surface is the real implementation on every
 * platform (it only reaches the sensor through tegra_i2c_*). With no
 * capture session open the setters only stage the value: round-trip
 * set → get must observe it, the setters return 0, and no I2C MMIO
 * happens.
 */
static void test_imx219_runtime_gain_exposure_stubs(void)
{
    TEST_ASSERT_FALSE(imx219_session_is_open());
    uint32_t before = i2c_mmio_count();
    TEST_ASSERT_EQUAL_INT(0, imx219_set_runtime_gain(192u, 0x0100u));
    uint8_t  a = 0u;
    uint16_t d = 0u;
    imx219_get_runtime_gain(&a, &d);
    TEST_ASSERT_EQUAL_HEX8(192u, a);
    TEST_ASSERT_EQUAL_HEX16(0x0100u, d);

    TEST_ASSERT_EQUAL_INT(0, imx219_set_runtime_exposure(0x0123u));
    TEST_ASSERT_EQUAL_HEX16(0x0123u, imx219_get_runtime_exposure());

    /* NULL-safe: both NULL must be a no-op, one NULL must work. */
    imx219_get_runtime_gain(NULL, NULL);
    a = 0xAAu;
    imx219_get_runtime_gain(&a, NULL);
    TEST_ASSERT_EQUAL_HEX8(192u, a);

    TEST_ASSERT_EQUAL_UINT32(before, i2c_mmio_count());

    /* Restore the shipped defaults so any later test capture sees
     * the values the rest of the driver assumes. */
    imx219_set_runtime_gain(232u, 0x0200u);
    imx219_set_runtime_exposure(0x0640u);
}

static void test_camera_flatfield_roundtrip(void)
{
    if (!mock_frame_embedded()) {
        TEST_IGNORE_MESSAGE("MOCK_CAMERA_FRAME=OFF — mock backend skipped");
    }
    struct camera_frame frame;
    TEST_ASSERT_EQUAL_INT(0, camera_open("mock", &frame));

    /* No reference yet → preprocess in a FLATFIELD_* mode must error. */
    uint8_t out[CAMERA_MNIST_OUT_BYTES];
    camera_flatfield_clear();
    TEST_ASSERT_FALSE(camera_flatfield_is_valid());
    TEST_ASSERT_EQUAL_INT(-3, camera_preprocess_mnist(
        frame.data, frame.size, frame.width, frame.height,
        frame.bayer, frame.format,
        /*invert=*/false, /*center_crop=*/true,
        CAMERA_NORMALIZE_FLATFIELD_CENTER,
        out, sizeof(out)));

    /* Capture and verify anchors are populated. */
    TEST_ASSERT_EQUAL_INT(0, camera_flatfield_capture(
        frame.data, frame.size, frame.width, frame.height,
        frame.bayer, frame.format));
    TEST_ASSERT_TRUE(camera_flatfield_is_valid());
    uint32_t anchor_c   = camera_flatfield_anchor(CAMERA_NORMALIZE_FLATFIELD_CENTER);
    uint32_t anchor_max = camera_flatfield_anchor(CAMERA_NORMALIZE_FLATFIELD_MAX);
    TEST_ASSERT_TRUE(anchor_max >= anchor_c);
    TEST_ASSERT_TRUE(anchor_max > 0u);

    /* Flat-field divide must require center_crop=true (the geometry
     * the reference was captured at). */
    TEST_ASSERT_EQUAL_INT(-2, camera_preprocess_mnist(
        frame.data, frame.size, frame.width, frame.height,
        frame.bayer, frame.format,
        /*invert=*/false, /*center_crop=*/false,
        CAMERA_NORMALIZE_FLATFIELD_CENTER,
        out, sizeof(out)));

    /* With the reference loaded, FLATFIELD_MAX preprocess of the
     * same frame should succeed without errors. The output values
     * after divide+anchor land back near the original sum/denom
     * pattern (they would be exactly equal under uniform input;
     * they're approximately equal for a real frame because we
     * divide each block's sum by itself, scaled by the global max).
     */
    TEST_ASSERT_EQUAL_INT(0, camera_preprocess_mnist(
        frame.data, frame.size, frame.width, frame.height,
        frame.bayer, frame.format,
        /*invert=*/false, /*center_crop=*/true,
        CAMERA_NORMALIZE_FLATFIELD_MAX,
        out, sizeof(out)));

    /* Clear drops the reference. Both anchor and get return
     * UINT32_MAX as the "no data" sentinel. */
    camera_flatfield_clear();
    TEST_ASSERT_FALSE(camera_flatfield_is_valid());
    TEST_ASSERT_EQUAL_INT(UINT32_MAX,
        camera_flatfield_anchor(CAMERA_NORMALIZE_FLATFIELD_CENTER));
    TEST_ASSERT_EQUAL_INT(UINT32_MAX, camera_flatfield_get(0u, 0u));
}

/*
 * Test: under perfectly-uniform input, the flat-field divide path
 * must reproduce the same per-pixel output as the no-divide path.
 * Captures a synthetic uniform frame (every 16-bit T_R16 sample =
 * 0x4000), uses it as both the reference and the live input, then
 * asserts every output byte matches the no-divide baseline. This
 * is the load-bearing arithmetic identity: corrected = sum × ref / ref
 * = sum, renormalized to the same denominator.
 */
static void test_camera_flatfield_uniform_input_is_identity(void)
{
    /* Reuse the existing 4 MB BSS T_R16 buffer that the
     * t_r16_matches_raw10 test already uses — keeps the test
     * suite's static footprint flat and sidesteps both the
     * mid-test PMM-failure case and the leak-on-assert-abort
     * case the heap-alloc shape had. */
    const uint32_t W = 1640u, H = 1232u;
    const size_t   n = sizeof(t_r16_synth_buffer);
    /* Fill with high-byte=0x40 (mid-grey-ish). Low byte irrelevant —
     * preprocess only reads the high 8 bits. */
    __builtin_memset(t_r16_synth_buffer, 0, n);
    for (size_t k = 1; k < n; k += 2) {
        t_r16_synth_buffer[k] = 0x40u;
    }

    uint8_t out_none[CAMERA_MNIST_OUT_BYTES];
    uint8_t out_ff  [CAMERA_MNIST_OUT_BYTES];

    /* Baseline: NONE mode. */
    camera_flatfield_clear();
    TEST_ASSERT_EQUAL_INT(0, camera_preprocess_mnist(
        t_r16_synth_buffer, n, W, H,
        CAMERA_BAYER_RGGB, CAMERA_FORMAT_T_R16,
        /*invert=*/false, /*center_crop=*/true,
        CAMERA_NORMALIZE_NONE, out_none, sizeof(out_none)));

    /* Capture the same buffer as the flat-field reference, then
     * preprocess it again under each FLATFIELD_* mode. Output must
     * be byte-identical to the NONE baseline. */
    TEST_ASSERT_EQUAL_INT(0, camera_flatfield_capture(
        t_r16_synth_buffer, n, W, H,
        CAMERA_BAYER_RGGB, CAMERA_FORMAT_T_R16));
    TEST_ASSERT_TRUE(camera_flatfield_is_valid());

    const uint32_t modes[] = {
        CAMERA_NORMALIZE_FLATFIELD_CENTER,
        CAMERA_NORMALIZE_FLATFIELD_MAX,
        CAMERA_NORMALIZE_FLATFIELD_MID_EDGE,
    };
    for (size_t m = 0; m < sizeof(modes) / sizeof(modes[0]); m++) {
        TEST_ASSERT_EQUAL_INT(0, camera_preprocess_mnist(
            t_r16_synth_buffer, n, W, H,
            CAMERA_BAYER_RGGB, CAMERA_FORMAT_T_R16,
            /*invert=*/false, /*center_crop=*/true,
            modes[m], out_ff, sizeof(out_ff)));
        for (uint32_t i = 0; i < CAMERA_MNIST_OUT_BYTES; i++) {
            TEST_ASSERT_EQUAL_UINT8(out_none[i], out_ff[i]);
        }
    }

    camera_flatfield_clear();
}

/* ---- Tegra HSI2C driver ----
 *
 * The driver is Jetson-only; on QEMU the included `i2c_tegra.h` resolves
 * to a stub backend whose every function returns -1 with no MMIO access.
 * The tests below exercise the cross-platform stub branch so a future
 * patch that breaks the stub linkage trips QEMU CI before it reaches
 * Jetson hardware.
 *
 * The `tegra_i2c_cam_bus` instance carries the bus base + BPMP IDs the
 * future IMX219 sensor driver will consume. Pinning its fields
 * compile-time on Jetson and runtime on QEMU guards against accidental
 * reconfig (e.g. someone changing TEGRA234_CAM_I2C_BASE without also
 * updating the bus instance — they currently share the constant via
 * the struct initializer).
 */

/*
 * Test: on non-Jetson builds tegra_i2c_init is a stub that returns -1
 * and leaves the cam_i2c bus unpowered, so every transfer on it is
 * refused by the guard (tests below). On Jetson, tegra_i2c_init runs
 * against real hardware and is exercised by the `imx219` shell command
 * — not by this unit test, which would hang if the BPMP IPC stack
 * isn't initialised in the test harness.
 */
static void test_tegra_i2c_stubs_return_minus_one(void)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    TEST_IGNORE_MESSAGE("Jetson build: stubs not active "
                        "(driver runs on real hardware via `imx219` cmd)");
#else
    TEST_ASSERT_EQUAL_INT(-1, tegra_i2c_init(&tegra_i2c_cam_bus));
    TEST_ASSERT_FALSE(tegra_i2c_bus_is_powered(&tegra_i2c_cam_bus));
#endif
}

/*
 * Tests: each public tegra_i2c entry point refuses an unpowered bus with
 * TEGRA_I2C_ERR_NOT_POWERED and does no MMIO: the access counter does
 * not move, the RAM register file keeps its poison, and out-params are
 * not written (#1235).
 */
static void test_tegra_i2c_guard_write_reg16_unpowered(void)
{
    struct tegra_i2c_bus *bus = test_bus_setup(false);
    uint32_t before = i2c_mmio_count();
    TEST_ASSERT_EQUAL_INT(TEGRA_I2C_ERR_NOT_POWERED,
        tegra_i2c_write_reg16(bus, 0x10u, 0x0100u, 0u));
    TEST_ASSERT_EQUAL_UINT32(before, i2c_mmio_count());
    TEST_ASSERT_TRUE(fake_i2c_regs_untouched());
}

static void test_tegra_i2c_guard_write_reg16_val16_unpowered(void)
{
    struct tegra_i2c_bus *bus = test_bus_setup(false);
    uint32_t before = i2c_mmio_count();
    TEST_ASSERT_EQUAL_INT(TEGRA_I2C_ERR_NOT_POWERED,
        tegra_i2c_write_reg16_val16(bus, 0x10u, 0x0158u, 0x0200u));
    TEST_ASSERT_EQUAL_UINT32(before, i2c_mmio_count());
    TEST_ASSERT_TRUE(fake_i2c_regs_untouched());
}

static void test_tegra_i2c_guard_read_reg16_unpowered(void)
{
    struct tegra_i2c_bus *bus = test_bus_setup(false);
    uint32_t before = i2c_mmio_count();
    uint8_t out = 0xAAu;
    TEST_ASSERT_EQUAL_INT(TEGRA_I2C_ERR_NOT_POWERED,
        tegra_i2c_read_reg16(bus, 0x10u, 0x0000u, &out));
    TEST_ASSERT_EQUAL_UINT32(before, i2c_mmio_count());
    TEST_ASSERT_TRUE(fake_i2c_regs_untouched());
    TEST_ASSERT_EQUAL_HEX8(0xAAu, out);
}

static void test_tegra_i2c_guard_dump_status_unpowered(void)
{
    struct tegra_i2c_bus *bus = test_bus_setup(false);
    struct tegra_i2c_regdump_entry regs[10] = {0};
    uint32_t before = i2c_mmio_count();
    TEST_ASSERT_EQUAL_INT(TEGRA_I2C_ERR_NOT_POWERED,
        tegra_i2c_dump_status(bus, regs, 10u));
    TEST_ASSERT_EQUAL_UINT32(before, i2c_mmio_count());
    for (uint32_t i = 0; i < 10u; i++) {
        TEST_ASSERT_NULL(regs[i].name);
        TEST_ASSERT_EQUAL_UINT32(0u, regs[i].value);
    }
}

/*
 * Test: argument errors are reported before the powered check, so -1
 * keeps meaning "bad arguments" on a powered or unpowered bus, and the
 * refusal is warned about once per bus: the first refusal sets
 * not_powered_warned, which suppresses the WARN on every later one.
 */
static void test_tegra_i2c_guard_arg_order_and_warn_once(void)
{
    struct tegra_i2c_bus *bus = test_bus_setup(false);
    uint8_t out = 0u;
    TEST_ASSERT_EQUAL_INT(-1, tegra_i2c_write_reg16(bus, 0x80u, 0u, 0u));
    TEST_ASSERT_EQUAL_INT(-1, tegra_i2c_read_reg16(bus, 0x10u, 0u, NULL));
    TEST_ASSERT_EQUAL_INT(-1, tegra_i2c_dump_status(NULL, NULL, 0u));
    TEST_ASSERT_EQUAL_INT(-1, tegra_i2c_dump_status(bus, NULL, 1u));
    /* Argument errors are not refusals: nothing warned yet. */
    TEST_ASSERT_FALSE(bus->not_powered_warned);

    TEST_ASSERT_EQUAL_INT(TEGRA_I2C_ERR_NOT_POWERED,
        tegra_i2c_read_reg16(bus, 0x10u, 0u, &out));
    TEST_ASSERT_TRUE(bus->not_powered_warned);
    TEST_ASSERT_EQUAL_INT(TEGRA_I2C_ERR_NOT_POWERED,
        tegra_i2c_read_reg16(bus, 0x10u, 0u, &out));
    TEST_ASSERT_TRUE(bus->not_powered_warned);
    TEST_ASSERT_TRUE(fake_i2c_regs_untouched());
}

/*
 * Test: a powered bus is not refused and does reach the controller. The
 * RAM register file does not emulate the FIFO flush, so the write times
 * out (-2) after its 10 ms flush poll, but the accesses must have
 * happened: the counter moves, MST_FIFO_CONTROL holds the flush bits
 * the engine wrote, and dump_status returns the RAM contents. This is
 * the "guard must not refuse a bus tegra_i2c_init powered" half of the
 * contract.
 */
static void test_tegra_i2c_powered_bus_does_access(void)
{
    struct tegra_i2c_bus *bus = test_bus_setup(true);
    for (uint32_t i = 0; i < FAKE_I2C_REG_WORDS; i++) {
        fake_i2c_regs[i] = 0u;
    }
    fake_i2c_regs[0x068u / 4u] = 0x00001234u;   /* INT_STATUS */

    struct tegra_i2c_regdump_entry regs[10] = {0};
    uint32_t before = i2c_mmio_count();
    TEST_ASSERT_EQUAL_INT(0, tegra_i2c_dump_status(bus, regs, 10u));
    TEST_ASSERT_TRUE(i2c_mmio_count() - before >= 10u);
    TEST_ASSERT_EQUAL_STRING("INT_STATUS", regs[2].name);
    TEST_ASSERT_EQUAL_HEX32(0x00001234u, regs[2].value);

    before = i2c_mmio_count();
    int rc = tegra_i2c_write_reg16(bus, 0x10u, 0x0100u, 0u);
    TEST_ASSERT_TRUE(rc != TEGRA_I2C_ERR_NOT_POWERED);
    TEST_ASSERT_EQUAL_INT(-2, rc);
    TEST_ASSERT_TRUE(i2c_mmio_count() > before);
    TEST_ASSERT_EQUAL_HEX32(0x3u, fake_i2c_regs[0x0B4u / 4u] & 0x3u);
    TEST_ASSERT_FALSE(bus->not_powered_warned);
}

/*
 * Tests: the imx219 functions that only talk to the sensor over cam_i2c
 * pass the bus refusal through as IMX219_ERR_NOT_POWERED, with no MMIO.
 * The streaming_disable case is csidiag's stream-off path, which runs
 * even when camera_open was refused (#1235 item 2).
 */
static void test_imx219_stream_off_refused_on_unpowered_bus(void)
{
    cam_bus_borrow_unpowered();
    uint32_t before = i2c_mmio_count();
    int rc = imx219_streaming_disable();
    uint32_t after = i2c_mmio_count();
    bool untouched = fake_i2c_regs_untouched();
    cam_bus_restore();
    TEST_ASSERT_EQUAL_INT(IMX219_ERR_NOT_POWERED, rc);
    TEST_ASSERT_EQUAL_UINT32(before, after);
    TEST_ASSERT_TRUE(untouched);
}

static void test_imx219_register_access_refused_on_unpowered_bus(void)
{
    cam_bus_borrow_unpowered();
    uint32_t before = i2c_mmio_count();
    uint16_t chip_id = 0xBEEFu;
    int rc_chip   = imx219_read_chip_id(&chip_id);
    int rc_stream = imx219_streaming_enable();
    int rc_mode   = imx219_set_mode_binning_1640x1232();
    uint32_t after = i2c_mmio_count();
    bool untouched = fake_i2c_regs_untouched();
    cam_bus_restore();
    TEST_ASSERT_EQUAL_INT(IMX219_ERR_NOT_POWERED, rc_chip);
    TEST_ASSERT_EQUAL_HEX16(0xBEEFu, chip_id);
    TEST_ASSERT_EQUAL_INT(IMX219_ERR_NOT_POWERED, rc_stream);
    TEST_ASSERT_EQUAL_INT(IMX219_ERR_NOT_POWERED, rc_mode);
    TEST_ASSERT_EQUAL_UINT32(before, after);
    TEST_ASSERT_TRUE(untouched);
}

/*
 * Test: after a UEFI-direct boot, an unpowered cam_i2c bus never
 * reaches tegra_i2c_init (which does controller MMIO with no powered
 * check by design) unless a cold bring-up clocked the controller first.
 * The boot source is forced to UEFI and the bus borrowed unpowered;
 * ensure_powered and a capture must both refuse with -6, with zero
 * tegra_i2c_init calls, zero I2C MMIO and no RCE bring-up.
 *
 * QEMU only: the UEFI arm's cold bring-up cannot succeed there (no
 * BPMP-backed controller), so the invariant reduces to "init is not
 * called". On Jetson the UEFI arm is the real BPMP cold bring-up
 * (tegra_i2c_cam_bring_up, i2c_tegra_cold.c), so the test would drive
 * the real controller and is skipped.
 */
static void test_imx219_uefi_unpowered_bus_never_reaches_init(void)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    TEST_IGNORE_MESSAGE("Jetson: the UEFI arm would drive the real controller");
#else
    uint32_t saved_source = slmos_boot_source;
    slmos_boot_source = BOOT_SOURCE_UEFI;
    cam_bus_borrow_unpowered();
    uint32_t init_before = i2c_init_count();
    uint32_t mmio_before = i2c_mmio_count();
    uint32_t rce_before  = camrtc_init_count();

    int rc_bus = imx219_cam_bus_ensure_powered();
    struct camera_frame frame = { .width = 0xC0FFEEu };
    int rc_cap = imx219_capture_one_frame(&frame);

    uint32_t init_after = i2c_init_count();
    uint32_t mmio_after = i2c_mmio_count();
    uint32_t rce_after  = camrtc_init_count();
    bool still_unpowered = !tegra_i2c_bus_is_powered(&tegra_i2c_cam_bus);
    cam_bus_restore();
    slmos_boot_source = saved_source;

    TEST_ASSERT_EQUAL_INT(IMX219_ERR_NOT_POWERED, rc_bus);
    TEST_ASSERT_EQUAL_INT(IMX219_ERR_NOT_POWERED, rc_cap);
    TEST_ASSERT_TRUE(still_unpowered);
    /* tegra_i2c_init may only run after a successful cold bring-up,
     * which left the bus powered; it is still unpowered, so no call. */
    TEST_ASSERT_EQUAL_UINT32(init_before, init_after);
    TEST_ASSERT_EQUAL_UINT32(mmio_before, mmio_after);
    TEST_ASSERT_EQUAL_UINT32(rce_before, rce_after);
    TEST_ASSERT_EQUAL_HEX32(0xC0FFEEu, frame.width);
#endif
}

/*
 * Test: the "never refuse a powered bus" half of the contract. With the
 * cam bus borrowed POWERED (on the RAM register file), for both the
 * DIRECT (not a UEFI boot) and the UEFI boot source,
 * imx219_cam_bus_ensure_powered
 * returns 0 at once: no tegra_i2c_init call (no re-init of a bus that
 * tegra_i2c_init already powered) and no MMIO. On QEMU a capture then
 * gets past the bus check and returns the capture-pipeline stub's -1,
 * not IMX219_ERR_NOT_POWERED. On Jetson the capture would be real, so
 * only the ensure_powered half runs there.
 */
static void test_imx219_ensure_powered_accepts_powered_bus(void)
{
    static const uint32_t sources[] = { BOOT_SOURCE_DIRECT, BOOT_SOURCE_UEFI };
    uint32_t saved_source = slmos_boot_source;
    for (uint32_t i = 0; i < 2u; i++) {
        slmos_boot_source = sources[i];
        cam_bus_borrow(true);
        uint32_t init_before = i2c_init_count();
        uint32_t mmio_before = i2c_mmio_count();
        int rc_bus = imx219_cam_bus_ensure_powered();
        uint32_t init_after = i2c_init_count();
        uint32_t mmio_after = i2c_mmio_count();
#if !defined(PLATFORM_JETSON_ORIN_NANO)
        struct camera_frame frame = { .width = 0xC0FFEEu };
        int rc_cap = imx219_capture_one_frame(&frame);
#endif
        cam_bus_restore();
        slmos_boot_source = saved_source;

        TEST_ASSERT_EQUAL_INT(0, rc_bus);
        TEST_ASSERT_EQUAL_UINT32(init_before, init_after);
        TEST_ASSERT_EQUAL_UINT32(mmio_before, mmio_after);
#if !defined(PLATFORM_JETSON_ORIN_NANO)
        TEST_ASSERT_EQUAL_INT(-1, rc_cap);
        TEST_ASSERT_EQUAL_HEX32(0xC0FFEEu, frame.width);
#endif
    }
}

/*
 * Test: a wedged cam_i2c controller is sticky. Once the bring-up has
 * reported IMX219_ERR_BUS_WEDGED, ensure_powered and capture return it
 * again without re-running tegra_i2c_init (up to 1 s of polling with
 * IRQs off) and without MMIO; camera_open would report it as -3.
 * Leaving the state (imx219_test_clear_cam_bus_wedged here; in
 * production imx219_cam_bus_reset, slm.camera.imx219_session_reset)
 * makes the next call retry the bring-up. QEMU only: the retry would
 * drive the real controller on Jetson.
 */
static void test_imx219_wedged_bus_is_sticky(void)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    TEST_IGNORE_MESSAGE("Jetson: the retry would drive the real controller");
#elif !defined(ENABLE_BOOT_TESTS)
    TEST_IGNORE_MESSAGE("needs the test-kernel wedged-state hook");
#else
    uint32_t saved_source = slmos_boot_source;
    slmos_boot_source = BOOT_SOURCE_DIRECT;
    cam_bus_borrow_unpowered();
    imx219_test_set_cam_bus_wedged();
    uint32_t init_before = i2c_init_count();
    uint32_t mmio_before = i2c_mmio_count();
    int rc_bus = imx219_cam_bus_ensure_powered();
    struct camera_frame frame = { .width = 0xC0FFEEu };
    int rc_cap = imx219_capture_one_frame(&frame);
    uint32_t init_mid = i2c_init_count();
    uint32_t mmio_mid = i2c_mmio_count();
    bool wedged_mid = imx219_cam_bus_is_wedged();

    imx219_test_clear_cam_bus_wedged();
    int rc_retry = imx219_cam_bus_ensure_powered();
    uint32_t init_after = i2c_init_count();
    bool wedged_after = imx219_cam_bus_is_wedged();
    cam_bus_restore();
    slmos_boot_source = saved_source;

    TEST_ASSERT_EQUAL_INT(IMX219_ERR_BUS_WEDGED, rc_bus);
    TEST_ASSERT_EQUAL_INT(IMX219_ERR_BUS_WEDGED, rc_cap);
    TEST_ASSERT_EQUAL_INT(-3, camera_open_rc_from_imx219(rc_cap));
    TEST_ASSERT_TRUE(wedged_mid);
    TEST_ASSERT_EQUAL_UINT32(init_before, init_mid);
    TEST_ASSERT_EQUAL_UINT32(mmio_before, mmio_mid);
    /* After the reset the bring-up is retried once (the QEMU init stub
     * fails before MMIO, so it is "not powered" now, not wedged). */
    TEST_ASSERT_EQUAL_INT(IMX219_ERR_NOT_POWERED, rc_retry);
    TEST_ASSERT_EQUAL_UINT32(init_mid + 1u, init_after);
    TEST_ASSERT_FALSE(wedged_after);
#endif
}

/*
 * Test: the wedged transition itself. A real ensure_powered call whose
 * bring-up returns -4 (forced through the test-kernel override, since
 * QEMU cannot produce one) returns IMX219_ERR_BUS_WEDGED and sets the
 * sticky flag; a second call then makes no tegra_i2c_init call. While
 * the bus is powered, imx219_cam_bus_is_wedged() reports false even
 * with the flag set, so csidiag cannot mislabel a usable bus.
 */
static void test_imx219_wedged_transition_sets_sticky_flag(void)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    TEST_IGNORE_MESSAGE("Jetson: the bring-up would drive the real controller");
#elif !defined(ENABLE_BOOT_TESTS)
    TEST_IGNORE_MESSAGE("needs the test-kernel bring-up override");
#else
    uint32_t saved_source = slmos_boot_source;
    slmos_boot_source = BOOT_SOURCE_DIRECT;
    imx219_test_clear_cam_bus_wedged();
    cam_bus_borrow_unpowered();

    imx219_test_override_bring_up_rc(-4);
    int rc_first = imx219_cam_bus_ensure_powered();
    bool flag_after_first = imx219_test_cam_bus_wedged_flag();
    bool wedged_after_first = imx219_cam_bus_is_wedged();

    uint32_t init_before = i2c_init_count();
    int rc_second = imx219_cam_bus_ensure_powered();
    uint32_t init_after = i2c_init_count();

    /* Same flag, bus now powered: not reported wedged. */
    __atomic_store_n(&tegra_i2c_cam_bus.powered, true, __ATOMIC_RELEASE);
    bool wedged_when_powered = imx219_cam_bus_is_wedged();

    cam_bus_restore();
    imx219_test_clear_cam_bus_wedged();
    slmos_boot_source = saved_source;

    TEST_ASSERT_EQUAL_INT(IMX219_ERR_BUS_WEDGED, rc_first);
    TEST_ASSERT_TRUE(flag_after_first);
    TEST_ASSERT_TRUE(wedged_after_first);
    TEST_ASSERT_EQUAL_INT(IMX219_ERR_BUS_WEDGED, rc_second);
    TEST_ASSERT_EQUAL_UINT32(init_before, init_after);
    TEST_ASSERT_FALSE(wedged_when_powered);
#endif
}

/*
 * Test: imx219_cam_bus_rc_from_init keeps a refusal (bring-up skipped
 * or failed before any controller MMIO) apart from a controller that
 * was reached but wedged (tegra_i2c_init -4, a FIFO flush or
 * CONFIG_LOAD timeout after MMIO). Only the first is
 * IMX219_ERR_NOT_POWERED ("no I2C access made"); the second is
 * IMX219_ERR_BUS_WEDGED, which camera_open reports as -3.
 */
static void test_imx219_cam_bus_rc_from_init_mapping(void)
{
    TEST_ASSERT_EQUAL_INT(0, imx219_cam_bus_rc_from_init(0, true));
    TEST_ASSERT_EQUAL_INT(IMX219_ERR_NOT_POWERED,
                          imx219_cam_bus_rc_from_init(0, false));
    TEST_ASSERT_EQUAL_INT(IMX219_ERR_BUS_WEDGED,
                          imx219_cam_bus_rc_from_init(-4, false));
    TEST_ASSERT_EQUAL_INT(IMX219_ERR_NOT_POWERED,
                          imx219_cam_bus_rc_from_init(-1, false));
    TEST_ASSERT_EQUAL_INT(IMX219_ERR_NOT_POWERED,
                          imx219_cam_bus_rc_from_init(-2, false));
    TEST_ASSERT_EQUAL_INT(IMX219_ERR_NOT_POWERED,
                          imx219_cam_bus_rc_from_init(-3, false));
    TEST_ASSERT_EQUAL_INT(IMX219_ERR_NOT_POWERED,
                          imx219_cam_bus_rc_from_init(IMX219_ERR_NOT_POWERED,
                                                      false));
    TEST_ASSERT_TRUE(IMX219_ERR_BUS_WEDGED != IMX219_ERR_NOT_POWERED);
    /* A wedged controller is a real capture failure at the camera API. */
    TEST_ASSERT_EQUAL_INT(-3, camera_open_rc_from_imx219(IMX219_ERR_BUS_WEDGED));
}

/*
 * Test: imx219_cam_bus_ensure_powered reports an unpowerable bus as
 * IMX219_ERR_NOT_POWERED. On QEMU tegra_i2c_init is a stub, so it must
 * refuse. On Jetson it would power the real controller; skipped there.
 */
static void test_imx219_cam_bus_ensure_powered_refuses(void)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    TEST_IGNORE_MESSAGE("Jetson: would power the real cam_i2c controller");
#else
    cam_bus_borrow_unpowered();
    uint32_t before = i2c_mmio_count();
    int rc = imx219_cam_bus_ensure_powered();
    uint32_t after = i2c_mmio_count();
    cam_bus_restore();
    TEST_ASSERT_EQUAL_INT(IMX219_ERR_NOT_POWERED, rc);
    TEST_ASSERT_EQUAL_UINT32(before, after);
#endif
}

/*
 * Test: tegra_i2c_cam_bus carries the DT's clock and reset for the
 * 0x03180000 controller (tegra234.dtsi cam_i2c): TEGRA234_CLK_I2C3 (50)
 * with parent TEGRA234_CLK_PLLP_OUT0 (102), TEGRA234_RESET_I2C3 (30)
 * (#1235). With I2C2's ids (49/29) the clock SLM-OS enables is not this
 * controller's, which after a UEFI-direct boot leaves it unclocked and
 * the first register access stops the board in EL3. The descriptor is
 * built from TEGRA_I2C_CAM_BUS_INIT on every platform, so this runs on
 * QEMU too; only the base differs off Jetson.
 */
static void test_tegra_i2c_cam_bus_wiring(void)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    TEST_ASSERT_EQUAL_HEX64((uint64_t)TEGRA234_CAM_I2C_BASE,
                            (uint64_t)tegra_i2c_cam_bus.base);
#else
    TEST_ASSERT_EQUAL_HEX64(0u, (uint64_t)tegra_i2c_cam_bus.base);
#endif
    TEST_ASSERT_EQUAL_UINT32(50u, tegra_i2c_cam_bus.clk_id);
    TEST_ASSERT_EQUAL_UINT32(TEGRA234_CLK_I2C3, tegra_i2c_cam_bus.clk_id);
    TEST_ASSERT_EQUAL_INT32(30, tegra_i2c_cam_bus.reset_id);
    TEST_ASSERT_EQUAL_INT32((int32_t)TEGRA234_RESET_I2C3, tegra_i2c_cam_bus.reset_id);
    TEST_ASSERT_EQUAL_UINT32(102u, tegra_i2c_cam_bus.parent_clk_id);
    TEST_ASSERT_EQUAL_UINT32(TEGRA234_CLK_PLLP_OUT0, tegra_i2c_cam_bus.parent_clk_id);
    /* Linux's standard-mode div-clk: 100 kHz * (8 + 7 + 2) * (0x4F + 1). */
    TEST_ASSERT_EQUAL_UINT64(136000000u, tegra_i2c_cam_bus.clk_rate_hz);
    TEST_ASSERT_NOT_NULL(tegra_i2c_cam_bus.name);
}

/*
 * Test: the boot hook's result reaches the sticky wedged state. A cold
 * run whose tegra_i2c_init timed out (-4) sets it, so the first imx219 /
 * capture does not rerun the up-to-1 s IRQs-off poll; a refusal before
 * MMIO (a TEGRA_I2C_COLD_ERR_* code, -1..-3), success and
 * TEGRA_I2C_CAM_HOOK_SKIPPED leave it clear. No MMIO either way.
 */
static void test_imx219_boot_hook_timeout_sets_wedged(void)
{
#if !defined(ENABLE_BOOT_TESTS)
    TEST_IGNORE_MESSAGE("needs the test-kernel wedged-flag hook");
#else
    bool saved_flag = imx219_test_cam_bus_wedged_flag();
    cam_bus_borrow_unpowered();
    uint32_t mmio_before = i2c_mmio_count();
    const int clear_rcs[] = { 0, TEGRA_I2C_CAM_HOOK_SKIPPED, -1, -2, -3,
                              TEGRA_I2C_COLD_ERR_BPMP, TEGRA_I2C_COLD_ERR_RATE,
                              TEGRA_I2C_COLD_ERR_RESET };
    bool set_by_clear = false;
    for (unsigned i = 0; i < sizeof(clear_rcs) / sizeof(clear_rcs[0]); i++) {
        imx219_test_clear_cam_bus_wedged();
        imx219_cam_bus_note_boot_bring_up(clear_rcs[i]);
        set_by_clear = set_by_clear || imx219_test_cam_bus_wedged_flag();
    }
    imx219_test_clear_cam_bus_wedged();
    imx219_cam_bus_note_boot_bring_up(-4);
    bool set_by_timeout = imx219_test_cam_bus_wedged_flag();
    bool reported = imx219_cam_bus_is_wedged();
    uint32_t mmio_after = i2c_mmio_count();
    cam_bus_restore();
    imx219_test_clear_cam_bus_wedged();
    if (saved_flag) {
        imx219_test_set_cam_bus_wedged();
    }

    TEST_ASSERT_FALSE(set_by_clear);
    TEST_ASSERT_TRUE(set_by_timeout);
    TEST_ASSERT_TRUE(reported);
    TEST_ASSERT_EQUAL_UINT32(mmio_before, mmio_after);
#endif
}

/*
 * Test: imx219_cam_bus_reset (slm.camera.imx219_session_reset) clears
 * the wedged flag and marks a powered bus unpowered, with no MMIO, so
 * the next bus check brings a faulted controller up again instead of
 * trusting it for the rest of the boot. tegra_i2c_bus_mark_unpowered
 * takes NULL. Runs on the RAM register file, so on Jetson too.
 */
static void test_imx219_cam_bus_reset_unpowers_and_unwedges(void)
{
#if !defined(ENABLE_BOOT_TESTS)
    TEST_IGNORE_MESSAGE("needs the test-kernel wedged-flag hook");
#else
    bool saved_flag = imx219_test_cam_bus_wedged_flag();
    tegra_i2c_bus_mark_unpowered(NULL);
    cam_bus_borrow(true);
    imx219_test_set_cam_bus_wedged();
    uint32_t mmio_before = i2c_mmio_count();
    bool powered_before = tegra_i2c_bus_is_powered(&tegra_i2c_cam_bus);
    int rc = imx219_cam_bus_reset();
    bool powered_after = tegra_i2c_bus_is_powered(&tegra_i2c_cam_bus);
    bool flag_after = imx219_test_cam_bus_wedged_flag();
    uint32_t mmio_after = i2c_mmio_count();
    cam_bus_restore();
    imx219_test_clear_cam_bus_wedged();
    if (saved_flag) {
        imx219_test_set_cam_bus_wedged();
    }

    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_TRUE(powered_before);
    TEST_ASSERT_FALSE(powered_after);
    TEST_ASSERT_FALSE(flag_after);
    TEST_ASSERT_EQUAL_UINT32(mmio_before, mmio_after);
#endif
}

/*
 * Test: off Jetson there is no camera I2C controller, so the cold
 * bring-up refuses and leaves the bus unpowered (it must not claim a
 * powered bus the guard in the transfer path would then trust). The
 * real ops table runs here against the BPMP stubs, whose set_rate
 * reports 0 Hz, so the run stops at the rate check, before
 * tegra_i2c_init.
 */
static void test_tegra_i2c_cam_cold_refuses_off_jetson(void)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    TEST_IGNORE_MESSAGE("Jetson build: cold bring-up runs on hardware at boot");
#else
    TEST_ASSERT_FALSE(tegra_i2c_bus_is_powered(&tegra_i2c_cam_bus));
    struct tegra_i2c_cold_result r;
    int rc = tegra_i2c_cold_run(tegra_i2c_cam_cold_ops(), &tegra_i2c_cam_bus, &r);
    TEST_ASSERT_TRUE(rc < 0);
    TEST_ASSERT_EQUAL_INT(TEGRA_I2C_COLD_ERR_RATE, rc);
    TEST_ASSERT_FALSE(tegra_i2c_bus_is_powered(&tegra_i2c_cam_bus));
    TEST_ASSERT_FALSE(tegra_i2c_cam_bus.powered);
    TEST_ASSERT_TRUE(r.ran);
    TEST_ASSERT_EQUAL_INT(TEGRA_I2C_COLD_ERR_RATE, r.rc);
#endif
}

/*
 * Test: the ops table tegra_i2c_cam_boot_hook / tegra_i2c_cam_bring_up use
 * wires every step to its own BPMP call and the init step to
 * tegra_i2c_init. A swapped field (reset_module -> bpmp_reset_deassert,
 * a different init) would let the mock-tested order run the wrong
 * request on hardware.
 */
static void test_tegra_i2c_cam_cold_ops_wiring(void)
{
    const struct tegra_i2c_cold_ops *ops = tegra_i2c_cam_cold_ops();
    TEST_ASSERT_NOT_NULL(ops);
    TEST_ASSERT_TRUE(ops->bpmp_init == bpmp_init);
    TEST_ASSERT_TRUE(ops->clk_set_parent == bpmp_clk_set_parent);
    TEST_ASSERT_TRUE(ops->clk_set_rate == bpmp_clk_set_rate);
    TEST_ASSERT_TRUE(ops->clk_enable == bpmp_clk_enable);
    TEST_ASSERT_TRUE(ops->clk_is_enabled == bpmp_clk_is_enabled);
    TEST_ASSERT_TRUE(ops->reset_module == bpmp_reset_module);
    TEST_ASSERT_TRUE(ops->reset_deassert == bpmp_reset_deassert);
    TEST_ASSERT_TRUE(ops->init == tegra_i2c_init);
}

/*
 * Test: tegra_i2c_cam_bring_up (what imx219_power_on calls) takes the
 * cold path exactly when the boot source reads UEFI. Off Jetson the
 * cold path ends at the rate check (TEGRA_I2C_COLD_ERR_RATE, stub
 * set_rate) and the plain path at the tegra_i2c_init stub (-1), so the
 * return code tells the two apart. The module state (recorded result,
 * warn dedup key) is saved and restored around it.
 */
static void test_tegra_i2c_cam_bring_up_follows_boot_source(void)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    TEST_IGNORE_MESSAGE("Jetson build: would drive the real controller");
#else
    struct tegra_i2c_cold_state saved_state;
    tegra_i2c_cam_cold_state_save(&saved_state);
    uint32_t saved = slmos_boot_source;
    slmos_boot_source = BOOT_SOURCE_UEFI;
    int uefi_rc = tegra_i2c_cam_bring_up();
    slmos_boot_source = BOOT_SOURCE_DIRECT;
    int direct_rc = tegra_i2c_cam_bring_up();
    slmos_boot_source = saved;
    tegra_i2c_cam_cold_state_restore(&saved_state);
    TEST_ASSERT_EQUAL_INT(TEGRA_I2C_COLD_ERR_RATE, uefi_rc);
    TEST_ASSERT_EQUAL_INT(-1, direct_rc);
    TEST_ASSERT_FALSE(tegra_i2c_cam_bus.powered);
#endif
}

/* ---- cam_i2c cold sequence against a mock BPMP (#1235) ----
 *
 * tegra_i2c_cold_run / tegra_i2c_bring_up_ops are the real code the
 * Jetson build runs (kernel/drivers/i2c/i2c_tegra_cold.c), built on
 * every platform. The mock logs each call; `init` stands for the first
 * controller register access. */

enum cold_mock_step {
    CM_BPMP_INIT = 1, CM_SET_PARENT, CM_SET_RATE, CM_ENABLE, CM_IS_ENABLED,
    CM_RESET_MODULE, CM_RESET_DEASSERT, CM_INIT,
};

static struct {
    int      log[16];
    unsigned n;
    int      fail_step;       /* step that returns an error (0 = none) */
    uint32_t parent_reply;    /* parent the mock reports */
    uint64_t rate_reply;      /* rate the mock reports */
    int      enabled_reply;   /* is_enabled state */
    uint32_t clk_seen, parent_seen, reset_seen;
    uint64_t rate_seen;
} cm;

static void cm_reset(void)
{
    cm = (typeof(cm)){ .parent_reply = TEGRA_I2C_CAM_CLK_PARENT_ID,
                       .rate_reply = TEGRA_I2C_CAM_CLK_RATE_HZ,
                       .enabled_reply = 1 };
}

static int cm_step(int step)
{
    if (cm.n < 16u) {
        cm.log[cm.n++] = step;
    }
    return cm.fail_step == step ? 7 : 0;
}

static int cm_bpmp_init(void) { return cm_step(CM_BPMP_INIT); }
static int cm_set_parent(uint32_t clk, uint32_t parent, uint32_t *out)
{
    cm.clk_seen = clk;
    cm.parent_seen = parent;
    if (out) {
        *out = cm.parent_reply;
    }
    return cm_step(CM_SET_PARENT);
}
static int cm_set_rate(uint32_t clk, uint64_t hz, uint64_t *out)
{
    (void)clk;
    cm.rate_seen = hz;
    if (out) {
        *out = cm.rate_reply;
    }
    return cm_step(CM_SET_RATE);
}
static int cm_enable(uint32_t clk) { (void)clk; return cm_step(CM_ENABLE); }
static int cm_is_enabled(uint32_t clk, int *on)
{
    (void)clk;
    if (on) {
        *on = cm.enabled_reply;
    }
    return cm_step(CM_IS_ENABLED);
}
static int cm_reset_module(uint32_t id) { cm.reset_seen = id; return cm_step(CM_RESET_MODULE); }
static int cm_reset_deassert(uint32_t id) { cm.reset_seen = id; return cm_step(CM_RESET_DEASSERT); }
static int cm_init(struct tegra_i2c_bus *bus)
{
    int rc = cm_step(CM_INIT);
    if (rc == 0) {
        bus->powered = true;
    }
    return rc == 0 ? 0 : -4;
}

static const struct tegra_i2c_cold_ops cm_ops = {
    .bpmp_init = cm_bpmp_init, .clk_set_parent = cm_set_parent,
    .clk_set_rate = cm_set_rate, .clk_enable = cm_enable,
    .clk_is_enabled = cm_is_enabled, .reset_module = cm_reset_module,
    .reset_deassert = cm_reset_deassert, .init = cm_init,
};

static bool cm_init_called(void)
{
    for (unsigned i = 0; i < cm.n; i++) {
        if (cm.log[i] == CM_INIT) {
            return true;
        }
    }
    return false;
}

/*
 * Test: the cold sequence runs bpmp_init -> set_parent(I2C3, PLLP_OUT0)
 * -> set_rate(136 MHz) -> clk_enable -> clk_is_enabled -> reset pulse ->
 * init, in that order and nothing else, and leaves the bus powered.
 */
static void test_tegra_i2c_cold_run_order(void)
{
    struct tegra_i2c_bus bus = TEGRA_I2C_CAM_BUS_INIT(0);
    struct tegra_i2c_cold_result r;
    cm_reset();
    TEST_ASSERT_EQUAL_INT(0, tegra_i2c_cold_run(&cm_ops, &bus, &r));
    static const int want[] = { CM_BPMP_INIT, CM_SET_PARENT, CM_SET_RATE, CM_ENABLE,
                                CM_IS_ENABLED, CM_RESET_MODULE, CM_INIT };
    TEST_ASSERT_EQUAL_UINT(7u, cm.n);
    for (unsigned i = 0; i < 7u; i++) {
        TEST_ASSERT_EQUAL_INT(want[i], cm.log[i]);
    }
    TEST_ASSERT_EQUAL_UINT32(TEGRA_I2C_CAM_CLK_ID, cm.clk_seen);
    TEST_ASSERT_EQUAL_UINT32(TEGRA_I2C_CAM_CLK_PARENT_ID, cm.parent_seen);
    TEST_ASSERT_EQUAL_UINT64(TEGRA_I2C_CAM_CLK_RATE_HZ, cm.rate_seen);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)TEGRA_I2C_CAM_RESET_ID, cm.reset_seen);
    TEST_ASSERT_TRUE(bus.powered);
    TEST_ASSERT_TRUE(r.ran);
    TEST_ASSERT_TRUE(r.reset_pulsed);
    TEST_ASSERT_EQUAL_UINT64(TEGRA_I2C_CAM_CLK_RATE_HZ, r.rate_hz);
}

/*
 * Test: every BPMP failure (and a parent/rate/clock-state BPMP did not
 * grant) returns its own code before the controller is touched, and
 * leaves the bus unpowered.
 */
static void test_tegra_i2c_cold_run_failures_stop_before_mmio(void)
{
    static const struct { int step; int want; } fails[] = {
        { CM_BPMP_INIT,   TEGRA_I2C_COLD_ERR_BPMP },
        { CM_SET_PARENT,  TEGRA_I2C_COLD_ERR_PARENT },
        { CM_SET_RATE,    TEGRA_I2C_COLD_ERR_RATE },
        { CM_ENABLE,      TEGRA_I2C_COLD_ERR_ENABLE },
        { CM_IS_ENABLED,  TEGRA_I2C_COLD_ERR_CLK_OFF },
    };
    for (unsigned i = 0; i < sizeof(fails) / sizeof(fails[0]); i++) {
        struct tegra_i2c_bus bus = TEGRA_I2C_CAM_BUS_INIT(0);
        cm_reset();
        cm.fail_step = fails[i].step;
        TEST_ASSERT_EQUAL_INT(fails[i].want, tegra_i2c_cold_run(&cm_ops, &bus, NULL));
        TEST_ASSERT_FALSE(cm_init_called());
        TEST_ASSERT_FALSE(bus.powered);
        TEST_ASSERT_EQUAL_INT(fails[i].step, cm.log[cm.n - 1u]);
    }

    struct tegra_i2c_bus bus = TEGRA_I2C_CAM_BUS_INIT(0);
    /* Another parent reported back. */
    cm_reset();
    cm.parent_reply = 101u;
    TEST_ASSERT_EQUAL_INT(TEGRA_I2C_COLD_ERR_PARENT, tegra_i2c_cold_run(&cm_ops, &bus, NULL));
    TEST_ASSERT_FALSE(cm_init_called());
    /* BPMP grants 163.2 MHz instead of 136 MHz: the 100 kHz timing breaks. */
    cm_reset();
    cm.rate_reply = 163200000u;
    TEST_ASSERT_EQUAL_INT(TEGRA_I2C_COLD_ERR_RATE, tegra_i2c_cold_run(&cm_ops, &bus, NULL));
    TEST_ASSERT_FALSE(cm_init_called());
    /* Clock reads off after enable. */
    cm_reset();
    cm.enabled_reply = 0;
    TEST_ASSERT_EQUAL_INT(TEGRA_I2C_COLD_ERR_CLK_OFF, tegra_i2c_cold_run(&cm_ops, &bus, NULL));
    TEST_ASSERT_FALSE(cm_init_called());
    TEST_ASSERT_FALSE(bus.powered);
}

/*
 * Test: the rate check accepts BPMP's rate within 1% of 136 MHz and
 * refuses anything further off, including a rate whose distance times
 * 100 wraps a uint64_t to a small value (the old diff * 100 <= want
 * check accepted 136 MHz + ceil(2^64 / 100) Hz).
 */
static void test_tegra_i2c_cold_run_rate_tolerance(void)
{
    const uint64_t want = TEGRA_I2C_CAM_CLK_RATE_HZ;
    static const struct { int64_t delta; bool ok; } cases[] = {
        { 0, true },
        { 1360000, true },     /* +1% exactly */
        { -1360000, true },    /* -1% exactly */
        { 1360001, false },
        { -1360001, false },
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        struct tegra_i2c_bus bus = TEGRA_I2C_CAM_BUS_INIT(0);
        cm_reset();
        cm.rate_reply = (uint64_t)((int64_t)want + cases[i].delta);
        int rc = tegra_i2c_cold_run(&cm_ops, &bus, NULL);
        TEST_ASSERT_EQUAL_INT(cases[i].ok ? 0 : TEGRA_I2C_COLD_ERR_RATE, rc);
        TEST_ASSERT_EQUAL(cases[i].ok, cm_init_called());
        TEST_ASSERT_EQUAL(cases[i].ok, bus.powered);
    }

    struct tegra_i2c_bus bus = TEGRA_I2C_CAM_BUS_INIT(0);
    cm_reset();
    cm.rate_reply = want + 184467440737095517ull;  /* diff * 100 == 84 mod 2^64 */
    TEST_ASSERT_EQUAL_INT(TEGRA_I2C_COLD_ERR_RATE, tegra_i2c_cold_run(&cm_ops, &bus, NULL));
    TEST_ASSERT_FALSE(cm_init_called());
    TEST_ASSERT_FALSE(bus.powered);
}

/*
 * Test: a refused reset pulse falls back to a plain deassert before
 * init; if that fails too, init is never reached.
 */
static void test_tegra_i2c_cold_run_reset_fallback(void)
{
    struct tegra_i2c_bus bus = TEGRA_I2C_CAM_BUS_INIT(0);
    struct tegra_i2c_cold_result r;
    cm_reset();
    cm.fail_step = CM_RESET_MODULE;
    TEST_ASSERT_EQUAL_INT(0, tegra_i2c_cold_run(&cm_ops, &bus, &r));
    TEST_ASSERT_EQUAL_INT(CM_RESET_MODULE, cm.log[5]);
    TEST_ASSERT_EQUAL_INT(CM_RESET_DEASSERT, cm.log[6]);
    TEST_ASSERT_EQUAL_INT(CM_INIT, cm.log[7]);
    TEST_ASSERT_FALSE(r.reset_pulsed);

    struct tegra_i2c_bus bus2 = TEGRA_I2C_CAM_BUS_INIT(0);
    cm_reset();
    cm.fail_step = CM_RESET_DEASSERT;   /* the pulse succeeds: no deassert */
    TEST_ASSERT_EQUAL_INT(0, tegra_i2c_cold_run(&cm_ops, &bus2, NULL));

    /* Both refused: module fails via fail_step, deassert via a wrapper. */
    struct tegra_i2c_bus bus3 = TEGRA_I2C_CAM_BUS_INIT(0);
    struct tegra_i2c_cold_ops ops = cm_ops;
    ops.reset_deassert = cm_reset_module;   /* logs RESET_MODULE, returns 7 */
    cm_reset();
    cm.fail_step = CM_RESET_MODULE;
    TEST_ASSERT_EQUAL_INT(TEGRA_I2C_COLD_ERR_RESET, tegra_i2c_cold_run(&ops, &bus3, NULL));
    TEST_ASSERT_FALSE(cm_init_called());
    TEST_ASSERT_FALSE(bus3.powered);

    /* init itself fails: its code is returned, bus stays unpowered. */
    struct tegra_i2c_bus bus4 = TEGRA_I2C_CAM_BUS_INIT(0);
    cm_reset();
    cm.fail_step = CM_INIT;
    TEST_ASSERT_EQUAL_INT(-4, tegra_i2c_cold_run(&cm_ops, &bus4, NULL));
    TEST_ASSERT_FALSE(bus4.powered);
}

/*
 * Test: imx219_power_on's bring-up choice. UEFI with the bus unpowered
 * runs the cold sequence (set_parent before init); a boot that is not
 * UEFI-direct (the QEMU DIRECT arm), or a bus already powered, runs init
 * alone.
 */
static void test_tegra_i2c_bring_up_choice(void)
{
    struct tegra_i2c_bus bus = TEGRA_I2C_CAM_BUS_INIT(0);
    struct tegra_i2c_cold_result r = { .ran = false };
    cm_reset();
    TEST_ASSERT_EQUAL_INT(0, tegra_i2c_bring_up_ops(&cm_ops, &bus, true, &r));
    TEST_ASSERT_EQUAL_UINT(7u, cm.n);
    TEST_ASSERT_EQUAL_INT(CM_SET_PARENT, cm.log[1]);
    TEST_ASSERT_EQUAL_INT(CM_INIT, cm.log[6]);
    TEST_ASSERT_TRUE(r.ran);

    /* UEFI, bus now powered: init only. */
    cm_reset();
    r.ran = false;
    TEST_ASSERT_EQUAL_INT(0, tegra_i2c_bring_up_ops(&cm_ops, &bus, true, &r));
    TEST_ASSERT_EQUAL_UINT(1u, cm.n);
    TEST_ASSERT_EQUAL_INT(CM_INIT, cm.log[0]);
    TEST_ASSERT_FALSE(r.ran);

    /* Not a UEFI boot, bus unpowered: init only (the DIRECT arm). */
    struct tegra_i2c_bus bus2 = TEGRA_I2C_CAM_BUS_INIT(0);
    cm_reset();
    TEST_ASSERT_EQUAL_INT(0, tegra_i2c_bring_up_ops(&cm_ops, &bus2, false, &r));
    TEST_ASSERT_EQUAL_UINT(1u, cm.n);
    TEST_ASSERT_EQUAL_INT(CM_INIT, cm.log[0]);
}

/*
 * Test: main.c's boot hook decision table, on the mock. Only BPMP up
 * (rc 0) AND a UEFI-direct boot runs the cold sequence; every other
 * combination returns TEGRA_I2C_CAM_HOOK_SKIPPED without a single BPMP
 * or controller call. The uefi=false rows are the "not a UEFI boot"
 * arm that QEMU, Pi 5 and x86-64 take.
 */
static void test_tegra_i2c_cam_boot_hook_decision(void)
{
    static const struct { int bpmp_rc; bool uefi; bool runs; } rows[] = {
        { 0,  true,  true  },
        { -1, true,  false },
        { 0,  false, false },
        { -1, false, false },
    };
    for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        struct tegra_i2c_bus bus = TEGRA_I2C_CAM_BUS_INIT(0);
        struct tegra_i2c_cold_result r = { .ran = false };
        cm_reset();
        int rc = tegra_i2c_cam_boot_hook_ops(&cm_ops, &bus, rows[i].bpmp_rc,
                                             rows[i].uefi, &r);
        if (rows[i].runs) {
            TEST_ASSERT_EQUAL_INT(0, rc);
            TEST_ASSERT_EQUAL_UINT(7u, cm.n);
            TEST_ASSERT_EQUAL_INT(CM_SET_PARENT, cm.log[1]);
            TEST_ASSERT_TRUE(r.ran);
            TEST_ASSERT_TRUE(bus.powered);
        } else {
            TEST_ASSERT_EQUAL_INT(TEGRA_I2C_CAM_HOOK_SKIPPED, rc);
            TEST_ASSERT_EQUAL_UINT(0u, cm.n);
            TEST_ASSERT_FALSE(r.ran);
            TEST_ASSERT_FALSE(bus.powered);
        }
    }
}

/*
 * Test: the real tegra_i2c_cam_boot_hook (what main.c calls) reads the
 * boot source and passes bpmp_rc through: the recorded cold result shows
 * a run only for UEFI + rc 0, and every other row returns
 * TEGRA_I2C_CAM_HOOK_SKIPPED. Off Jetson the run itself refuses against
 * the BPMP stubs, so only rc < 0 is asserted for it. The module state
 * (recorded result, warn dedup key) is saved and restored around it.
 */
static void test_tegra_i2c_cam_boot_hook_real_entry(void)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    TEST_IGNORE_MESSAGE("Jetson build: would drive the real controller");
#else
    struct tegra_i2c_cold_state saved_state;
    tegra_i2c_cam_cold_state_save(&saved_state);
    const struct tegra_i2c_cold_state clear = { .result = { .ran = false }, .warn_key = 0 };
    uint32_t saved = slmos_boot_source;
    struct tegra_i2c_cold_result r;
    struct { uint32_t source; int bpmp_rc; bool runs; int ran; int rc; } rows[] = {
        { BOOT_SOURCE_UEFI,   0,  true,  0, 0 },
        { BOOT_SOURCE_UEFI,   -1, false, 0, 0 },
        { BOOT_SOURCE_DIRECT, 0,  false, 0, 0 },
        { BOOT_SOURCE_DIRECT, -1, false, 0, 0 },
    };
    for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        tegra_i2c_cam_cold_state_restore(&clear);
        slmos_boot_source = rows[i].source;
        rows[i].rc = tegra_i2c_cam_boot_hook(rows[i].bpmp_rc);
        tegra_i2c_cam_cold_result(&r);
        rows[i].ran = r.ran ? 1 : 0;
    }
    slmos_boot_source = saved;
    tegra_i2c_cam_cold_state_restore(&saved_state);

    for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        /* The recorded result says whether the cold run happened,
         * whatever the stubs made it return. */
        TEST_ASSERT_EQUAL_INT(rows[i].runs ? 1 : 0, rows[i].ran);
        if (rows[i].runs) {
            TEST_ASSERT_TRUE(rows[i].rc < 0);   /* refused off Jetson */
        } else {
            TEST_ASSERT_EQUAL_INT(TEGRA_I2C_CAM_HOOK_SKIPPED, rows[i].rc);
        }
    }
    TEST_ASSERT_FALSE(tegra_i2c_cam_bus.powered);
#endif
}

/*
 * Test: the public API rejects NULL bus / NULL out / out-of-range slave
 * addresses on every platform without needing hardware. The stub branch
 * returns -1 unconditionally; the real driver returns -1 specifically
 * for these argument errors per the rc table in i2c_tegra.h.
 */
static void test_tegra_i2c_api_arg_validation(void)
{
    /* NULL bus */
    TEST_ASSERT_EQUAL_INT(-1, tegra_i2c_init(NULL));
    TEST_ASSERT_EQUAL_INT(-1,
        tegra_i2c_write_reg16(NULL, 0x10u, 0x0000u, 0u));
    uint8_t out = 0;
    TEST_ASSERT_EQUAL_INT(-1,
        tegra_i2c_read_reg16(NULL, 0x10u, 0x0000u, &out));

    /* read_reg16 also rejects NULL out_ptr */
    TEST_ASSERT_EQUAL_INT(-1,
        tegra_i2c_read_reg16(&tegra_i2c_cam_bus, 0x10u, 0x0000u, NULL));

    /* Slave > 0x7F is an invalid 7-bit address; the argument check
     * comes before the powered check, so -1 on every platform. */
    TEST_ASSERT_EQUAL_INT(-1,
        tegra_i2c_write_reg16(&tegra_i2c_cam_bus, 0x80u, 0x0000u, 0u));
    TEST_ASSERT_EQUAL_INT(-1,
        tegra_i2c_read_reg16(&tegra_i2c_cam_bus, 0xFFu, 0x0000u, &out));
}

/* ---- Tegra234 GPIO driver ---- */

/*
 * Test: gpio_tegra_drive_output / set_value / read_input reject NULL
 * pins on every platform without dereferencing them. read_input also
 * rejects NULL out-pointer.
 */
static void test_gpio_tegra_null_safe(void)
{
    int dummy = 42;
    TEST_ASSERT_EQUAL_INT(-1, gpio_tegra_drive_output(NULL, 1));
    TEST_ASSERT_EQUAL_INT(-1, gpio_tegra_set_value(NULL, 0));
    TEST_ASSERT_EQUAL_INT(-1, gpio_tegra_read_input(NULL, &dummy));
    TEST_ASSERT_EQUAL_INT(-1, gpio_tegra_read_input(&gpio_tegra_cam_reset,
                                                   NULL));
    /* read_input must not write through a NULL out-pointer. */
    TEST_ASSERT_EQUAL_INT(42, dummy);
}

/*
 * Test: the three pre-configured camera pin instances point at the
 * MMIO addresses derived from platform.h. Catches a future refactor
 * that desyncs the per-pin offsets from the pin definitions.
 */
static void test_gpio_tegra_cam_pin_wiring(void)
{
    TEST_ASSERT_NOT_NULL(gpio_tegra_cam_reset.name);
    TEST_ASSERT_NOT_NULL(gpio_tegra_cam_pwr.name);
    TEST_ASSERT_NOT_NULL(gpio_tegra_cam_mux_sel.name);
#if defined(PLATFORM_JETSON_ORIN_NANO)
    TEST_ASSERT_EQUAL_HEX64((uint64_t)(TEGRA234_GPIO_MAIN_BASE
                                       + TEGRA234_GPIO_CAM_RESET_OFF),
                            (uint64_t)gpio_tegra_cam_reset.base);
    TEST_ASSERT_EQUAL_HEX64((uint64_t)(TEGRA234_GPIO_MAIN_BASE
                                       + TEGRA234_GPIO_CAM_PWR_OFF),
                            (uint64_t)gpio_tegra_cam_pwr.base);
    TEST_ASSERT_EQUAL_HEX64((uint64_t)(TEGRA234_GPIO_AON_BASE
                                       + TEGRA234_GPIO_CAM_MUX_OFF),
                            (uint64_t)gpio_tegra_cam_mux_sel.base);
#else
    /* Stub instance: base 0. */
    TEST_ASSERT_EQUAL_HEX64(0u, (uint64_t)gpio_tegra_cam_reset.base);
    TEST_ASSERT_EQUAL_HEX64(0u, (uint64_t)gpio_tegra_cam_pwr.base);
    TEST_ASSERT_EQUAL_HEX64(0u, (uint64_t)gpio_tegra_cam_mux_sel.base);
#endif
}

/* ---- IMX219 sensor driver ---- */

/*
 * Test: imx219_read_chip_id rejects NULL out-pointer without touching
 * the I²C bus. Real reads happen through the `imx219` shell command
 * on Jetson; QEMU exercises the stub branch.
 */
static void test_imx219_read_chip_id_null_safe(void)
{
    TEST_ASSERT_EQUAL_INT(-1, imx219_read_chip_id(NULL));
}

/*
 * Test: imx219_power_off is best-effort and returns void; calling it
 * even without a prior power_on must not crash. On QEMU it short-
 * circuits via the stub.
 */
static void test_imx219_power_off_safe(void)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    TEST_IGNORE_MESSAGE("Jetson build: power_off touches real BPMP/GPIO "
                        "(verified via `imx219` shell command)");
#else
    /* Stub branch is a no-op — must compile and link, must not crash. */
    imx219_power_off();
#endif
}

/* ---- Tegra HSI2C diagnostic dump ---- */

/*
 * Test: tegra_i2c_dump_status on the real cam_i2c bus, on every
 * platform and boot path. `n=0` leaves the array untouched. With the
 * bus powered (tegra_i2c_init succeeded) the dump reads the live
 * registers and clamps n to its 10-entry table; with it unpowered
 * (QEMU always; Jetson until something powers cam_i2c, e.g. a
 * UEFI-direct boot) the guard refuses with TEGRA_I2C_ERR_NOT_POWERED
 * and does no MMIO. Before the guard this test had to be skipped after
 * a UEFI-direct boot, where the read stopped the board with
 * "Unhandled Exception in EL3" (#1235).
 */
static void test_tegra_i2c_dump_status_bounds(void)
{
    struct tegra_i2c_regdump_entry regs[10] = {0};
    bool powered = tegra_i2c_bus_is_powered(&tegra_i2c_cam_bus);
    int rc = tegra_i2c_dump_status(&tegra_i2c_cam_bus, regs, 0u);
    TEST_ASSERT_EQUAL_INT(powered ? 0 : TEGRA_I2C_ERR_NOT_POWERED, rc);
    for (uint32_t i = 0; i < 10; i++) {
        TEST_ASSERT_NULL(regs[i].name);
        TEST_ASSERT_EQUAL_UINT32(0u, regs[i].value);
    }
    rc = tegra_i2c_dump_status(&tegra_i2c_cam_bus, regs, 999u);
    if (powered) {
        TEST_ASSERT_EQUAL_INT(0, rc);
        TEST_ASSERT_NOT_NULL(regs[0].name);
        TEST_ASSERT_NOT_NULL(regs[9].name);
    } else {
        TEST_ASSERT_EQUAL_INT(TEGRA_I2C_ERR_NOT_POWERED, rc);
        TEST_ASSERT_NULL(regs[0].name);
    }
}

/* ---- NVCSI receiver driver ---- */

/*
 * Test: nvcsi_stream_init / stop / get_intr_status reject NULL port
 * pointers without dereferencing them. get_intr_status also rejects
 * NULL out-pointers. Stub branch returns -1; Jetson branch validates
 * the same arg-error paths before any MMIO touches.
 */
static void test_nvcsi_null_safe(void)
{
    uint32_t intr = 0xDEADBEEFu, err = 0xDEADBEEFu;
    TEST_ASSERT_EQUAL_INT(-1, nvcsi_stream_init(NULL));
    TEST_ASSERT_EQUAL_INT(-1, nvcsi_get_intr_status(NULL, &intr, &err));
    TEST_ASSERT_EQUAL_INT(-1, nvcsi_get_intr_status(&nvcsi_imx219_a_port,
                                                   NULL, &err));
    TEST_ASSERT_EQUAL_INT(-1, nvcsi_get_intr_status(&nvcsi_imx219_a_port,
                                                   &intr, NULL));
    /* get_intr_status must not write through the out-pointers when
     * it returns -1 due to bad args. */
    TEST_ASSERT_EQUAL_HEX32(0xDEADBEEFu, intr);
    TEST_ASSERT_EQUAL_HEX32(0xDEADBEEFu, err);
    /* stream_stop is best-effort void — must compile / link / not
     * crash on NULL. */
    nvcsi_stream_stop(NULL);
}

/*
 * Test: the pre-configured `nvcsi_imx219_a_port` matches the L4T
 * IMX219-A overlay's CSI port mapping. The Orin Nano dev-kit DT
 * exposes `port-index = <0x01>` for `rbpcv2_imx219_a@10`, which is
 * NVCSI_PORT_B = (PHY brick 0, CIL_B). NOT CIL_A — the connector
 * naming is independent of the underlying PHY half. Pinning this
 * catches a future patch that swaps cil_half back to 0 thinking
 * connector A == CIL_A.
 */
static void test_nvcsi_imx219_a_port_wiring(void)
{
    TEST_ASSERT_NOT_NULL(nvcsi_imx219_a_port.name);
#if defined(PLATFORM_JETSON_ORIN_NANO)
    TEST_ASSERT_EQUAL_UINT32(0u, nvcsi_imx219_a_port.phy_brick);
    TEST_ASSERT_EQUAL_UINT32(1u, nvcsi_imx219_a_port.cil_half);  /* CIL_B */
    TEST_ASSERT_EQUAL_UINT32(2u, nvcsi_imx219_a_port.num_data_lanes);
    TEST_ASSERT_EQUAL_UINT32(456u, nvcsi_imx219_a_port.mipi_clk_mhz);
#else
    /* Stub: zeroed instance. */
    TEST_ASSERT_EQUAL_UINT32(0u, nvcsi_imx219_a_port.num_data_lanes);
#endif
}

/*
 * Test: nvcsi_stream_init rejects unsupported lane counts, out-of-range
 * cil_half, and out-of-range phy_brick. Important on Jetson where
 * this is the only arg-validation gate before MMIO; on QEMU the stub
 * returns -1 unconditionally so this is a link/compile check.
 */
static void test_nvcsi_stream_init_arg_validation(void)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    struct nvcsi_port bad_lanes = nvcsi_imx219_a_port;
    bad_lanes.num_data_lanes = 4u;
    TEST_ASSERT_EQUAL_INT(-1, nvcsi_stream_init(&bad_lanes));

    /* cil_half must be 0 (CIL_A) or 1 (CIL_B). */
    struct nvcsi_port bad_cil = nvcsi_imx219_a_port;
    bad_cil.cil_half = 2u;
    TEST_ASSERT_EQUAL_INT(-1, nvcsi_stream_init(&bad_cil));

    /* phy_brick must be 0..3 (T234 has 4 PHY bricks). */
    struct nvcsi_port bad_phy = nvcsi_imx219_a_port;
    bad_phy.phy_brick = 4u;
    TEST_ASSERT_EQUAL_INT(-1, nvcsi_stream_init(&bad_phy));
#else
    TEST_IGNORE_MESSAGE("Jetson-only — stub returns -1 for any input");
#endif
}

/* ---- Camera RTCPU (RCE) HSP-VM transport ---- */

/*
 * Test: camrtc stubs return -1 on QEMU. The Jetson branch needs the
 * RCE HSP block + a live RCE firmware to test for real — exercised
 * via the `rcediag` shell command on hardware, not in QEMU CI.
 *
 * `camrtc_diag_dump` is a peek-only helper; on QEMU the stub returns
 * -1 (no MMIO to dump), on Jetson it touches real hardware. The
 * cross-platform test only verifies the symbol resolves and doesn't
 * crash on the stub path.
 */
static void test_camrtc_stubs_return_minus_one(void)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    TEST_IGNORE_MESSAGE("Jetson build: stubs not active "
                        "(driver runs on real hardware via `rcediag` cmd)");
#else
    TEST_ASSERT_EQUAL_INT(-1, camrtc_init());
    TEST_ASSERT_EQUAL_INT(-1, camrtc_diag_dump());
    uint32_t resp = 0xDEADBEEFu;
    TEST_ASSERT_EQUAL_INT(-1, camrtc_send_msg(0x40, 0u, &resp, 1000u));
    /* Stub must clear the out-pointer to a defined value. */
    TEST_ASSERT_EQUAL_HEX32(0u, resp);
#endif
}

/*
 * Test: camrtc_send_msg with NULL resp_param is allowed (caller
 * doesn't care about the response param). Both stub and Jetson
 * branches must accept it without dereferencing NULL.
 */
static void test_camrtc_send_msg_null_resp_allowed(void)
{
    /* On QEMU the stub returns -1 immediately; on Jetson the call
     * fails with -1 because camrtc_init wasn't run in the test
     * harness. Either way the call must not crash on NULL resp. */
    int rc = camrtc_send_msg(0x45u /* PING */, 0u, NULL, 1000u);
    TEST_ASSERT_TRUE(rc < 0);
}

/*
 * Test: camrtc_send_irq returns -1 when uninitialised (both QEMU
 * stub and Jetson before camrtc_init). The IVC notify path uses
 * this as a fire-and-forget kick; the contract is "never crashes,
 * always returns negative until camrtc_init succeeds."
 */
static void test_camrtc_send_irq_uninit_returns_negative(void)
{
    int rc = camrtc_send_irq(CAMRTC_HSP_IRQ, 1u, 1000u);
    TEST_ASSERT_TRUE(rc < 0);
}

/* ---- camrtc_ivc ---- */

/*
 * Test: camrtc_ivc_init rejects bad arguments before touching the
 * (potentially invalid) IOVAs. NULL channel, zero rx/tx IOVAs,
 * zero/non-power-of-two nframes, zero/non-64-aligned frame_size
 * all return -1 on Jetson. On QEMU the stub returns -1 for any
 * args. Either way rc must be negative without dereferencing
 * `ch` when it is NULL.
 */
static void test_camrtc_ivc_init_arg_validation(void)
{
    struct camrtc_ivc_channel ch = {0};

    /* NULL channel pointer. */
    TEST_ASSERT_EQUAL_INT(-1,
        camrtc_ivc_init(NULL, 0xa0001000u, 0xa0006080u, 64u, 320u, 1u));

    /* Zero rx_iova / tx_iova. */
    TEST_ASSERT_TRUE(camrtc_ivc_init(&ch, 0u, 0xa0006080u,
                                      64u, 320u, 1u) < 0);
    TEST_ASSERT_TRUE(camrtc_ivc_init(&ch, 0xa0001000u, 0u,
                                      64u, 320u, 1u) < 0);

    /* Zero / non-power-of-two nframes. */
    TEST_ASSERT_TRUE(camrtc_ivc_init(&ch, 0xa0001000u, 0xa0006080u,
                                      0u, 320u, 1u) < 0);
    TEST_ASSERT_TRUE(camrtc_ivc_init(&ch, 0xa0001000u, 0xa0006080u,
                                      3u, 320u, 1u) < 0);

    /* Zero / non-64-aligned frame_size. */
    TEST_ASSERT_TRUE(camrtc_ivc_init(&ch, 0xa0001000u, 0xa0006080u,
                                      64u, 0u, 1u) < 0);
    TEST_ASSERT_TRUE(camrtc_ivc_init(&ch, 0xa0001000u, 0xa0006080u,
                                      64u, 32u, 1u) < 0);
}

/*
 * Test: camrtc_ivc predicate functions are NULL-safe and return
 * `false` for an uninitialised channel. Both stub and Jetson
 * branches share this contract.
 */
static void test_camrtc_ivc_predicates_uninit_safe(void)
{
    struct camrtc_ivc_channel ch = {0};

    TEST_ASSERT_FALSE(camrtc_ivc_can_send(NULL));
    TEST_ASSERT_FALSE(camrtc_ivc_can_recv(NULL));
    TEST_ASSERT_FALSE(camrtc_ivc_can_send(&ch));
    TEST_ASSERT_FALSE(camrtc_ivc_can_recv(&ch));
}

/*
 * Test: camrtc_ivc send/recv return negative on uninitialised
 * channel without dereferencing NULL pointers.
 */
static void test_camrtc_ivc_send_recv_uninit_returns_negative(void)
{
    struct camrtc_ivc_channel ch = {0};
    uint8_t buf[8] = {0};
    uint32_t out_len = 0xDEADBEEFu;

    /* NULL channel. */
    TEST_ASSERT_TRUE(camrtc_ivc_send(NULL, buf, sizeof(buf)) < 0);
    TEST_ASSERT_TRUE(camrtc_ivc_recv(NULL, buf, sizeof(buf), &out_len) < 0);
    TEST_ASSERT_TRUE(camrtc_ivc_recv_wait(NULL, buf, sizeof(buf),
                                          &out_len, 1000u) < 0);

    /* Uninitialised channel. */
    TEST_ASSERT_TRUE(camrtc_ivc_send(&ch, buf, sizeof(buf)) < 0);
    TEST_ASSERT_TRUE(camrtc_ivc_recv(&ch, buf, sizeof(buf), &out_len) < 0);
}

/* ---- camrtc_capture ---- */

/*
 * Test: camrtc_capture stubs return -1 on QEMU. Same Jetson-skip
 * pattern as test_camrtc_stubs_return_minus_one — the wrappers
 * exercise real RCE hardware via the `csidiag` shell command.
 */
static void test_camrtc_capture_stubs_return_minus_one(void)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    TEST_IGNORE_MESSAGE("Jetson build: stubs not active "
                        "(driver runs on real hardware via `csidiag` cmd)");
#else
    TEST_ASSERT_EQUAL_INT(-1, camrtc_capture_init());

    uint32_t result = 0xDEADBEEFu;
    TEST_ASSERT_EQUAL_INT(-1, camrtc_capture_phy_stream_open(0u, 0u, 0u,
                                                              &result));
    /* Stub must clear the out-pointer to a defined sentinel so callers
     * that ignore rc don't read stack garbage. */
    TEST_ASSERT_EQUAL_HEX32(0xFFFFFFFFu, result);

    result = 0xDEADBEEFu;
    TEST_ASSERT_EQUAL_INT(-1, camrtc_capture_csi_stream_set_config(
        0u, 0u, 2u, 456000u, &result));
    TEST_ASSERT_EQUAL_HEX32(0xFFFFFFFFu, result);

    /* CHANNEL_SETUP stub returns -1; out triple cleared. */
    result = 0xDEADBEEFu;
    uint32_t channel_id     = 0xDEADBEEFu;
    uint64_t vi_channel_mask = 0xDEADBEEFDEADBEEFull;
    TEST_ASSERT_EQUAL_INT(-1, camrtc_capture_channel_setup(
        0u, 0u, 0u, 0u, 0u, 0u, 0u,
        &result, &channel_id, &vi_channel_mask));
    TEST_ASSERT_EQUAL_HEX32(0xFFFFFFFFu, result);
    TEST_ASSERT_EQUAL_HEX32(0xFFFFFFFFu, channel_id);
    TEST_ASSERT_EQUAL_HEX64(0u, vi_channel_mask);

    /* CAPTURE_REQUEST stub returns -1; out_status_index sentinel. */
    uint32_t status_index = 0xDEADBEEFu;
    TEST_ASSERT_EQUAL_INT(-1, camrtc_capture_request(0u, &status_index,
                                                      1000u));
    TEST_ASSERT_EQUAL_HEX32(0xFFFFFFFFu, status_index);
#endif
}

/*
 * Test: capture wrappers tolerate NULL out_result on both stub
 * and Jetson branches. Useful for callers that only care about
 * the transport-level rc and not the RCE-side `result` field.
 */
static void test_camrtc_capture_null_out_result_safe(void)
{
    int rc;
    rc = camrtc_capture_phy_stream_open(0u, 0u, 0u, NULL);
    TEST_ASSERT_TRUE(rc < 0);   /* Stub: -1, Jetson uninit: -1. */
    rc = camrtc_capture_csi_stream_set_config(0u, 0u, 2u, 456000u, NULL);
    TEST_ASSERT_TRUE(rc < 0);
    /* CHANNEL_SETUP accepts NULL for any/all of out_result,
     * out_channel_id, out_vi_channel_mask. */
    rc = camrtc_capture_channel_setup(0u, 0u, 0u, 0u, 0u, 0u, 0u,
                                      NULL, NULL, NULL);
    TEST_ASSERT_TRUE(rc < 0);
    /* CAPTURE_REQUEST accepts NULL for out_status_index. */
    rc = camrtc_capture_request(0u, NULL, 1000u);
    TEST_ASSERT_TRUE(rc < 0);
}

/*
 * Test: the session reset reaches the RCE driver's owed replies even when
 * no session is open, which is the state a late control reply leaves
 * (#1874). host-tools/camrtc covers what the driver does with it. Not on a
 * Jetson, where closing would leak an open session's VI channel.
 */
static void test_imx219_session_close_resets_rce_replies(void)
{
#if defined(ENABLE_BOOT_TESTS) && !defined(PLATFORM_JETSON_ORIN_NANO)
    TEST_ASSERT_FALSE(imx219_session_is_open());
    uint32_t before = __atomic_load_n(&camrtc_test_session_reset_calls,
                                      __ATOMIC_RELAXED);
    imx219_session_close();
    TEST_ASSERT_EQUAL_UINT32(before + 1u,
                             __atomic_load_n(&camrtc_test_session_reset_calls,
                                             __ATOMIC_RELAXED));
#else
    TEST_IGNORE_MESSAGE("needs a test kernel for another board than the Jetson");
#endif
}

/*
 * Test: VI request region accessors return constant values that
 * agree with the static_asserts in camrtc.c. On QEMU the stubs
 * return 0; on Jetson they return the carveout's IOVAs / geometry
 * directly. Either way the returned-IOVA-vs-region-end invariant
 * (ring offset + queue * size <= meminfo offset; meminfo + queue *
 * size <= region size) is enforced at compile time inside camrtc.c
 * — this runtime test pins the cross-platform contract.
 */
static void test_camrtc_vi_req_accessors(void)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    /* On Jetson, the carveout sits at 0xBDFD0000 and the geometry
     * is fixed: queue_depth=16, request_size=1024, meminfo_size=128. */
    TEST_ASSERT_EQUAL_HEX64(0xBDFD0000ull,
                            (uint64_t)camrtc_vi_req_ring_iova());
    TEST_ASSERT_EQUAL_HEX64(0xBDFD4000ull,
                            (uint64_t)camrtc_vi_req_meminfo_iova());
    TEST_ASSERT_EQUAL_UINT32(16u,   camrtc_vi_req_queue_depth());
    TEST_ASSERT_EQUAL_UINT32(1024u, camrtc_vi_req_request_size());
    TEST_ASSERT_EQUAL_UINT32(128u,  camrtc_vi_req_meminfo_size());
    /* Sanity: ring fits before meminfo offset and meminfo fits in
     * the carveout. The static_asserts in camrtc.c pin these at
     * build time; this runtime check protects against a future
     * refactor that drops the asserts. */
    TEST_ASSERT_TRUE(camrtc_vi_req_ring_iova()
                     + camrtc_vi_req_queue_depth() * camrtc_vi_req_request_size()
                     <= camrtc_vi_req_meminfo_iova());
#else
    /* QEMU stubs return 0 for everything. */
    TEST_ASSERT_EQUAL_HEX64(0ull, (uint64_t)camrtc_vi_req_ring_iova());
    TEST_ASSERT_EQUAL_HEX64(0ull, (uint64_t)camrtc_vi_req_meminfo_iova());
    TEST_ASSERT_EQUAL_UINT32(0u, camrtc_vi_req_queue_depth());
    TEST_ASSERT_EQUAL_UINT32(0u, camrtc_vi_req_request_size());
    TEST_ASSERT_EQUAL_UINT32(0u, camrtc_vi_req_meminfo_size());
#endif
}

/*
 * Test: capture-channel-setup accessors return zero before
 * camrtc_ch_setup_capture_control runs. On Jetson the diagnostic
 * accessors stay zero until the first successful CH_SETUP; on
 * QEMU they always return zero. Both branches share this
 * uninit-safety contract.
 */
static void test_camrtc_ch_setup_accessors_uninit_zero(void)
{
    /* On QEMU the stubs always return 0. On Jetson, in the test
     * harness camrtc_init was never called so g_ch_setup_*_iova
     * stay 0. */
    TEST_ASSERT_EQUAL_HEX64(0ull, (uint64_t)camrtc_ch_setup_region_phys());
    TEST_ASSERT_EQUAL_HEX64(0ull,
                            (uint64_t)camrtc_ch_setup_capture_rx_iova());
    TEST_ASSERT_EQUAL_HEX64(0ull,
                            (uint64_t)camrtc_ch_setup_capture_tx_iova());
}

/*
 * Test: frame buffer accessors return the carveout's IOVA +
 * geometry on Jetson and zero on QEMU. Pins both that the carveout
 * is in RCE's VM1 IOVA aperture (0xA0000000-0xC0000000) and that
 * the IMX219 binning-mode stride math (= width * 2 for T_R16) is
 * the value csidiag will write to vi_channel_config.atomp.surface_stride[0].
 */
static void test_camrtc_frame_buffer_accessors(void)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    TEST_ASSERT_EQUAL_HEX64(0xA1000000ull,
                            (uint64_t)camrtc_frame_buffer_iova());
    TEST_ASSERT_EQUAL_UINT32(0x00400000u, camrtc_frame_buffer_size());  /* 4 MB */
    TEST_ASSERT_EQUAL_UINT32(1640u,  camrtc_frame_buffer_width());
    TEST_ASSERT_EQUAL_UINT32(1232u,  camrtc_frame_buffer_height());
    TEST_ASSERT_EQUAL_UINT32(3280u,  camrtc_frame_buffer_stride());     /* 1640 * 2 */
    /* Carveout must lie inside RCE's VM1 IOVA aperture
     * 0xA0000000-0xC0000000 and end before the NC mapping
     * (0xBDE00000). */
    TEST_ASSERT_TRUE(camrtc_frame_buffer_iova() >= 0xA0000000ull);
    TEST_ASSERT_TRUE(camrtc_frame_buffer_iova() + camrtc_frame_buffer_size()
                     <= 0xBDE00000ull);
    /* Stride * height must fit inside the carveout. */
    TEST_ASSERT_TRUE((uint64_t)camrtc_frame_buffer_stride()
                     * camrtc_frame_buffer_height()
                     <= camrtc_frame_buffer_size());
#else
    TEST_ASSERT_EQUAL_HEX64(0ull, (uint64_t)camrtc_frame_buffer_iova());
    TEST_ASSERT_EQUAL_UINT32(0u, camrtc_frame_buffer_size());
    TEST_ASSERT_EQUAL_UINT32(0u, camrtc_frame_buffer_width());
    TEST_ASSERT_EQUAL_UINT32(0u, camrtc_frame_buffer_height());
    TEST_ASSERT_EQUAL_UINT32(0u, camrtc_frame_buffer_stride());
#endif
}

/*
 * Test: capture_descriptor_memoryinfo overlay write-then-read
 * round-trip. csidiag writes the surface IOVA + size into slot 0
 * of the meminfo ring (NOT into vi_channel_config.atomp.surface,
 * a critical L4T-divergence fix from hardware iteration). This
 * test validates the typed overlay produces the exact byte
 * sequence at the expected offsets — a regression in struct
 * layout would silently send the wrong IOVA to RCE.
 */
static void test_camrtc_memoryinfo_overlay_roundtrip(void)
{
    struct camrtc_capture_descriptor_memoryinfo m;
    /* Zero the whole struct first (no specific contract on
     * uninitialized memoryinfo, but we want a deterministic
     * baseline). */
    for (size_t i = 0; i < sizeof(m); i++) {
        ((volatile uint8_t *)&m)[i] = 0u;
    }

    /* Write a recognizable IOVA + size to surface[0]. */
    m.surface[0].base_address = 0xCAFEF00DDEADBEEFull;
    m.surface[0].size         = 0x123456789ABCDEF0ull;

    /* Read back at offset 0 (surface[0].base_address) and 8
     * (surface[0].size). The struct layout MUST match the
     * compile-time `_Static_assert`s above. */
    uint64_t base = *(volatile uint64_t *)((uintptr_t)&m + 0);
    uint64_t size = *(volatile uint64_t *)((uintptr_t)&m + 8);
    TEST_ASSERT_EQUAL_HEX64(0xCAFEF00DDEADBEEFull, base);
    TEST_ASSERT_EQUAL_HEX64(0x123456789ABCDEF0ull, size);

    /* surface[3] sits at offset 48 — write-and-readback verifies
     * the array stride is 16 (not 12 or 24). */
    m.surface[3].base_address = 0xAAAAAAAABBBBBBBBull;
    base = *(volatile uint64_t *)((uintptr_t)&m + 48);
    TEST_ASSERT_EQUAL_HEX64(0xAAAAAAAABBBBBBBBull, base);

    /* engine_status_surface_base_address sits at offset 64. */
    m.engine_status_surface_base_address = 0xEEEEEEEEFFFFFFFFull;
    base = *(volatile uint64_t *)((uintptr_t)&m + 64);
    TEST_ASSERT_EQUAL_HEX64(0xEEEEEEEEFFFFFFFFull, base);
}

/* ---- camera_bayer_stats / camera_last_frame (#1235) ----
 *
 * The statistics helper behind scripts/camera_metrics.lua. Expected
 * values for the mock frame were computed by a Python mirror over
 * build/kernel/mock_camera_frame.bin (MIPI RAW10 unpack: high byte << 2
 * | 2 low bits from byte 4), independently of the C code. */

static void test_camera_bayer_stats_mock_known_values(void)
{
    if (!mock_frame_embedded()) {
        TEST_IGNORE_MESSAGE("mock frame not embedded");
        return;
    }
    struct camera_frame f;
    TEST_ASSERT_EQUAL_INT(0, camera_open("mock", &f));
    struct camera_bayer_stats st;
    TEST_ASSERT_EQUAL_INT(0, camera_bayer_stats(f.data, f.size, f.width,
                                                f.height, f.bayer, f.format,
                                                &st));
    /* R = G = B in the mock (grey digit), so all four channels match. */
    static const uint32_t hist[CAMERA_STATS_HIST_BINS] = {
        410256u, 4356u, 5808u, 4840u, 3388u, 5324u, 2904u, 1936u,
        1936u, 4356u, 2420u, 4356u, 1452u, 3872u, 2420u, 45496u,
    };
    for (uint32_t ch = 0; ch < CAMERA_BAYER_CH_COUNT; ch++) {
        TEST_ASSERT_EQUAL_UINT32(505120u, st.count[ch]);
        TEST_ASSERT_EQUAL_UINT64(68800600ull, st.sum[ch]);
        TEST_ASSERT_EQUAL_UINT64(60280715088ull, st.sumsq[ch]);
        TEST_ASSERT_EQUAL_UINT16(0u, st.min[ch]);
        TEST_ASSERT_EQUAL_UINT16(1023u, st.max[ch]);
        TEST_ASSERT_EQUAL_MEMORY(hist, st.hist[ch], sizeof(hist));
        /* Fixed-point view handed to the 32-bit Lua: 68800600 / 505120
         * = 136.206..., population variance 100787.198... */
        uint32_t mean_milli = 0u, var_milli = 0u;
        TEST_ASSERT_EQUAL_INT(0, camera_bayer_mean_var_milli(&st, ch, &mean_milli,
                                                             &var_milli));
        TEST_ASSERT_EQUAL_UINT32(136206u, mean_milli);
        TEST_ASSERT_EQUAL_UINT32(100787198u, var_milli);
        /* Zeros: the black border and background (Python mirror). */
        TEST_ASSERT_EQUAL_UINT32(403480u, st.zero_count[ch]);
        TEST_ASSERT_EQUAL_UINT32(616u, st.zero_rows[ch]);
        TEST_ASSERT_EQUAL_UINT32((ch >> 1), st.zero_row_min[ch]);
        TEST_ASSERT_EQUAL_UINT32(1230u + (ch >> 1), st.zero_row_max[ch]);
        TEST_ASSERT_EQUAL_UINT32((ch & 1u), st.zero_col_min[ch]);
        TEST_ASSERT_EQUAL_UINT32(1638u + (ch & 1u), st.zero_col_max[ch]);
    }
    uint32_t m = 0u, v = 0u;
    TEST_ASSERT_EQUAL_INT(-1, camera_bayer_mean_var_milli(NULL, 0u, &m, &v));
    TEST_ASSERT_EQUAL_INT(-1, camera_bayer_mean_var_milli(&st, CAMERA_BAYER_CH_COUNT,
                                                          &m, &v));
}

/* Store a 10-bit sample as T_R16 (bits [15:6], little-endian). The low
 * six bits are filled with ones to check they are discarded. */
static void t_r16_put(uint8_t *buf, uint32_t idx, uint16_t v)
{
    uint16_t w = (uint16_t)((v << 6) | 0x3Fu);
    buf[idx * 2u]      = (uint8_t)(w & 0xFFu);
    buf[idx * 2u + 1u] = (uint8_t)(w >> 8);
}

/* A 4x4 RGGB T_R16 frame with a distinct value set per channel pins
 * the channel mapping (R at even row/even col, Gr even/odd, Gb
 * odd/even, B odd/odd) and the per-channel arithmetic. */
static void test_camera_bayer_stats_t_r16_channel_mapping(void)
{
    uint8_t buf[4u * 4u * 2u];
    static const uint16_t r_vals[4] = { 100u, 110u, 120u, 130u };
    uint32_t r_i = 0;
    for (uint32_t r = 0; r < 4u; r++) {
        for (uint32_t c = 0; c < 4u; c++) {
            uint16_t v;
            if ((r & 1u) == 0u && (c & 1u) == 0u) {
                v = r_vals[r_i++];
            } else if ((r & 1u) == 0u) {
                v = 200u;          /* Gr */
            } else if ((c & 1u) == 0u) {
                v = 1023u;         /* Gb */
            } else {
                v = 0u;            /* B */
            }
            t_r16_put(buf, r * 4u + c, v);
        }
    }
    struct camera_bayer_stats st;
    TEST_ASSERT_EQUAL_INT(0, camera_bayer_stats(buf, sizeof(buf), 4u, 4u,
                                                CAMERA_BAYER_RGGB,
                                                CAMERA_FORMAT_T_R16, &st));
    for (uint32_t ch = 0; ch < CAMERA_BAYER_CH_COUNT; ch++) {
        TEST_ASSERT_EQUAL_UINT32(4u, st.count[ch]);
    }
    TEST_ASSERT_EQUAL_UINT64(460u, st.sum[CAMERA_BAYER_CH_R]);
    TEST_ASSERT_EQUAL_UINT64(53400u, st.sumsq[CAMERA_BAYER_CH_R]);
    /* R = {100, 110, 120, 130}: mean 115, population variance 125. */
    uint32_t mean_milli = 0u, var_milli = 0u;
    TEST_ASSERT_EQUAL_INT(0, camera_bayer_mean_var_milli(&st, CAMERA_BAYER_CH_R,
                                                         &mean_milli, &var_milli));
    TEST_ASSERT_EQUAL_UINT32(115000u, mean_milli);
    TEST_ASSERT_EQUAL_UINT32(125000u, var_milli);
    TEST_ASSERT_EQUAL_UINT16(100u, st.min[CAMERA_BAYER_CH_R]);
    TEST_ASSERT_EQUAL_UINT16(130u, st.max[CAMERA_BAYER_CH_R]);
    TEST_ASSERT_EQUAL_UINT32(3u, st.hist[CAMERA_BAYER_CH_R][1]);
    TEST_ASSERT_EQUAL_UINT32(1u, st.hist[CAMERA_BAYER_CH_R][2]);

    TEST_ASSERT_EQUAL_UINT64(800u, st.sum[CAMERA_BAYER_CH_GR]);
    TEST_ASSERT_EQUAL_UINT64(160000u, st.sumsq[CAMERA_BAYER_CH_GR]);
    TEST_ASSERT_EQUAL_UINT32(4u, st.hist[CAMERA_BAYER_CH_GR][3]);

    TEST_ASSERT_EQUAL_UINT64(4092u, st.sum[CAMERA_BAYER_CH_GB]);
    TEST_ASSERT_EQUAL_UINT16(1023u, st.min[CAMERA_BAYER_CH_GB]);
    TEST_ASSERT_EQUAL_UINT32(4u, st.hist[CAMERA_BAYER_CH_GB][15]);

    TEST_ASSERT_EQUAL_UINT64(0u, st.sum[CAMERA_BAYER_CH_B]);
    TEST_ASSERT_EQUAL_UINT16(0u, st.max[CAMERA_BAYER_CH_B]);
    TEST_ASSERT_EQUAL_UINT32(4u, st.hist[CAMERA_BAYER_CH_B][0]);

    /* Zero-sample placement: all four B samples (rows 1, 3; cols 1, 3)
     * are zero, no other channel has one. */
    TEST_ASSERT_EQUAL_UINT32(4u, st.zero_count[CAMERA_BAYER_CH_B]);
    TEST_ASSERT_EQUAL_UINT32(2u, st.zero_rows[CAMERA_BAYER_CH_B]);
    TEST_ASSERT_EQUAL_UINT32(1u, st.zero_row_min[CAMERA_BAYER_CH_B]);
    TEST_ASSERT_EQUAL_UINT32(3u, st.zero_row_max[CAMERA_BAYER_CH_B]);
    TEST_ASSERT_EQUAL_UINT32(1u, st.zero_col_min[CAMERA_BAYER_CH_B]);
    TEST_ASSERT_EQUAL_UINT32(3u, st.zero_col_max[CAMERA_BAYER_CH_B]);
    for (uint32_t ch = 0; ch < CAMERA_BAYER_CH_B; ch++) {
        TEST_ASSERT_EQUAL_UINT32(0u, st.zero_count[ch]);
        TEST_ASSERT_EQUAL_UINT32(0u, st.zero_rows[ch]);
        TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, st.zero_row_min[ch]);
        TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, st.zero_col_min[ch]);
    }
}

static void test_camera_bayer_stats_bad_args(void)
{
    uint8_t buf[8u * 2u * 2u] = {0};
    struct camera_bayer_stats st;
    TEST_ASSERT_EQUAL_INT(-1, camera_bayer_stats(NULL, sizeof(buf), 8u, 2u,
                                                 CAMERA_BAYER_RGGB,
                                                 CAMERA_FORMAT_T_R16, &st));
    TEST_ASSERT_EQUAL_INT(-1, camera_bayer_stats(buf, sizeof(buf), 8u, 2u,
                                                 CAMERA_BAYER_RGGB,
                                                 CAMERA_FORMAT_T_R16, NULL));
    /* Too short: 8x4 T_R16 needs 64 bytes. */
    TEST_ASSERT_EQUAL_INT(-1, camera_bayer_stats(buf, sizeof(buf), 8u, 4u,
                                                 CAMERA_BAYER_RGGB,
                                                 CAMERA_FORMAT_T_R16, &st));
    /* Odd geometry breaks the 2x2 Bayer tile. */
    TEST_ASSERT_EQUAL_INT(-2, camera_bayer_stats(buf, sizeof(buf), 7u, 2u,
                                                 CAMERA_BAYER_RGGB,
                                                 CAMERA_FORMAT_T_R16, &st));
    TEST_ASSERT_EQUAL_INT(-2, camera_bayer_stats(buf, sizeof(buf), 8u, 1u,
                                                 CAMERA_BAYER_RGGB,
                                                 CAMERA_FORMAT_T_R16, &st));
    TEST_ASSERT_EQUAL_INT(-2, camera_bayer_stats(buf, sizeof(buf), 8u, 2u,
                                                 CAMERA_BAYER_RGGB + 1u,
                                                 CAMERA_FORMAT_T_R16, &st));
    TEST_ASSERT_EQUAL_INT(-2, camera_bayer_stats(buf, sizeof(buf), 8u, 2u,
                                                 CAMERA_BAYER_RGGB, 0xFFu, &st));
    /* RAW10 packs 4 pixels per 5 bytes: width must be a multiple of 4. */
    TEST_ASSERT_EQUAL_INT(-2, camera_bayer_stats(buf, sizeof(buf), 6u, 2u,
                                                 CAMERA_BAYER_RGGB,
                                                 CAMERA_FORMAT_RAW10_PACKED, &st));
}

static void test_camera_last_frame(void)
{
    struct camera_frame f;
    TEST_ASSERT_EQUAL_INT(-1, camera_last_frame(NULL, &f));
    TEST_ASSERT_EQUAL_INT(-1, camera_last_frame("mock", NULL));
    TEST_ASSERT_EQUAL_INT(-1, camera_last_frame("nope", &f));
#if !defined(PLATFORM_JETSON_ORIN_NANO)
    TEST_ASSERT_EQUAL_INT(-2, camera_last_frame("imx219-0", &f));
    TEST_ASSERT_EQUAL_INT(-1, imx219_last_capture_status(NULL));
#endif
    if (mock_frame_embedded()) {
        TEST_ASSERT_EQUAL_INT(0, camera_last_frame("mock", &f));
        TEST_ASSERT_EQUAL_UINT32(1640u, f.width);
        TEST_ASSERT_EQUAL_UINT32(1232u, f.height);
        TEST_ASSERT_EQUAL_UINT32(CAMERA_FORMAT_RAW10_PACKED, f.format);
    }
}

/* ---- IMX219 capture-session state machine (#1235) ----
 *
 * After a capture the session held an open RCE channel and assumed a
 * streaming sensor. csidiag's stream-off (and the `imx219` command's
 * LP-11 step) put the sensor in standby without telling the session,
 * so the next capture skipped sensor bring-up and timed out with no
 * SOF: status=14 err_data=0x1 notify_bits=0x400002000000 on
 * jetson-nano-1 after a UEFI-direct boot. These tests pin the rule
 * that fixes it: a capture on an open channel restarts the sensor
 * whenever something stopped it, and never re-runs CHANNEL_SETUP for
 * that (the RCE channel pool has no release and runs out). */

/* Drive a fresh session through one successful full bring-up, the
 * way imx219_capture_one_frame does. */
static void imx219_sess_bring_up(struct imx219_session *s)
{
    TEST_ASSERT_EQUAL_INT(IMX219_PLAN_FULL_BRINGUP, imx219_session_plan(s));
    imx219_session_note_power_on(s, true);
    imx219_session_note_channel_open(s);
    imx219_session_note_stream_on(s, true);
}

static void test_imx219_session_fresh_needs_full_bringup(void)
{
    struct imx219_session s = IMX219_SESSION_INIT;
    TEST_ASSERT_FALSE(s.channel_open);
    TEST_ASSERT_EQUAL_INT(IMX219_SENSOR_OFF, s.sensor);
    TEST_ASSERT_EQUAL_INT(IMX219_PLAN_FULL_BRINGUP, imx219_session_plan(&s));
    TEST_ASSERT_EQUAL_INT(IMX219_PLAN_FULL_BRINGUP, imx219_session_plan(NULL));
    imx219_sess_bring_up(&s);
    TEST_ASSERT_EQUAL_INT(IMX219_PLAN_CAPTURE_ONLY, imx219_session_plan(&s));
}

/* The csidiag-then-capture case: stream-off on an open session. */
static void test_imx219_session_stream_off_restarts_streaming(void)
{
    struct imx219_session s = IMX219_SESSION_INIT;
    imx219_sess_bring_up(&s);
    imx219_session_note_stream_off(&s);
    TEST_ASSERT_TRUE(s.channel_open);
    TEST_ASSERT_EQUAL_INT(IMX219_PLAN_RESTREAM, imx219_session_plan(&s));
    /* The restart (mode-init + stream-on) brings it back to a
     * capture-only session on the same channel. */
    imx219_session_note_stream_on(&s, true);
    TEST_ASSERT_EQUAL_INT(IMX219_PLAN_CAPTURE_ONLY, imx219_session_plan(&s));
}

/* The `imx219`-command case: power_on's LP-11 step (MODE_SELECT 1->0)
 * on a streaming session leaves the sensor in standby. */
static void test_imx219_session_power_on_while_streaming_restarts(void)
{
    struct imx219_session s = IMX219_SESSION_INIT;
    imx219_sess_bring_up(&s);
    imx219_session_note_power_on(&s, true);
    TEST_ASSERT_EQUAL_INT(IMX219_PLAN_RESTREAM, imx219_session_plan(&s));
}

/* Power-off or a failed power-on: the restart must power the sensor
 * first, still without a new CHANNEL_SETUP. */
static void test_imx219_session_power_off_powers_and_restreams(void)
{
    struct imx219_session s = IMX219_SESSION_INIT;
    imx219_sess_bring_up(&s);
    imx219_session_note_power_off(&s);
    TEST_ASSERT_EQUAL_INT(IMX219_PLAN_POWER_AND_STREAM, imx219_session_plan(&s));
    /* A stream-on attempt on a powered-off sensor can't make it
     * streaming. */
    imx219_session_note_stream_on(&s, true);
    TEST_ASSERT_EQUAL_INT(IMX219_PLAN_POWER_AND_STREAM, imx219_session_plan(&s));

    struct imx219_session t = IMX219_SESSION_INIT;
    imx219_sess_bring_up(&t);
    imx219_session_note_power_on(&t, false);
    TEST_ASSERT_EQUAL_INT(IMX219_PLAN_POWER_AND_STREAM, imx219_session_plan(&t));
}

/* A failed stream-on leaves the restart pending. */
static void test_imx219_session_failed_stream_on_stays_pending(void)
{
    struct imx219_session s = IMX219_SESSION_INIT;
    imx219_session_note_power_on(&s, true);
    imx219_session_note_channel_open(&s);
    imx219_session_note_stream_on(&s, false);
    TEST_ASSERT_EQUAL_INT(IMX219_PLAN_RESTREAM, imx219_session_plan(&s));
}

/* Sequence numbers rise per channel and survive sensor restarts;
 * only a session close (new channel) starts them over. */
static void test_imx219_session_seq_per_channel(void)
{
    struct imx219_session s = IMX219_SESSION_INIT;
    imx219_sess_bring_up(&s);
    TEST_ASSERT_EQUAL_UINT32(1u, imx219_session_next_seq(&s));
    TEST_ASSERT_EQUAL_UINT32(2u, imx219_session_next_seq(&s));
    imx219_session_note_stream_off(&s);
    imx219_session_note_stream_on(&s, true);
    TEST_ASSERT_EQUAL_UINT32(3u, imx219_session_next_seq(&s));
    imx219_session_note_close(&s);
    TEST_ASSERT_FALSE(s.channel_open);
    TEST_ASSERT_EQUAL_INT(IMX219_PLAN_FULL_BRINGUP, imx219_session_plan(&s));
    imx219_session_note_channel_open(&s);
    TEST_ASSERT_EQUAL_UINT32(1u, imx219_session_next_seq(&s));
    TEST_ASSERT_EQUAL_UINT32(0u, imx219_session_next_seq(NULL));
}

/* ---- imx219_session_write_table: the register funnel (#1235) ----
 *
 * The driver writes every register through this funnel, and the funnel
 * reports MODE_SELECT writes to the session itself, so a register table
 * declared any way at all (here with an explicit size, which the old
 * table-pattern check missed) keeps the session right. */
struct fake_i2c {
    uint32_t n;
    uint16_t reg[8];
    uint16_t val[8];
    int      fail_at;   /* index whose write fails, or -1 */
};

static int fake_i2c_write(void *ctx, uint16_t reg, uint16_t val, uint8_t width)
{
    struct fake_i2c *w = ctx;
    (void)width;
    uint32_t i = w->n++;
    if (i < 8u) {
        w->reg[i] = reg;
        w->val[i] = val;
    }
    return ((int)i == w->fail_at) ? -5 : 0;
}

static void test_imx219_funnel_sized_table_stops_stream(void)
{
    struct imx219_session s = IMX219_SESSION_INIT;
    imx219_sess_bring_up(&s);
    TEST_ASSERT_EQUAL_INT(IMX219_SENSOR_STREAMING, s.sensor);

    static const struct imx219_reg_seq hold[2] = {
        { 0x0104u, 1u, 1u },
        { 0x0100u, 0u, 1u },      /* MODE_SELECT = standby */
    };
    struct fake_i2c w = { .n = 0u, .fail_at = -1 };
    size_t at = 99u;
    TEST_ASSERT_EQUAL_INT(0, imx219_session_write_table(&s, hold, 2u,
                                                        fake_i2c_write, &w, &at));
    TEST_ASSERT_EQUAL_UINT32(2u, w.n);
    TEST_ASSERT_EQUAL_UINT16(0x0100u, w.reg[1]);
    TEST_ASSERT_EQUAL_INT(IMX219_SENSOR_STANDBY, s.sensor);
    TEST_ASSERT_TRUE(s.channel_open);
    TEST_ASSERT_EQUAL_INT(IMX219_PLAN_RESTREAM, imx219_session_plan(&s));
}

static void test_imx219_funnel_mode_select_on_off(void)
{
    struct imx219_session s = IMX219_SESSION_INIT;
    imx219_sess_bring_up(&s);
    imx219_session_note_stream_off(&s);
    struct fake_i2c w = { .n = 0u, .fail_at = -1 };

    /* A successful MODE_SELECT=1 starts streaming. */
    const struct imx219_reg_seq on[1] = { { 0x0100u, 1u, 1u } };
    TEST_ASSERT_EQUAL_INT(0, imx219_session_write_table(&s, on, 1u,
                                                        fake_i2c_write, &w, NULL));
    TEST_ASSERT_EQUAL_INT(IMX219_SENSOR_STREAMING, s.sensor);

    /* Other registers leave the state alone. */
    const struct imx219_reg_seq gain[2] = { { 0x0157u, 0xe8u, 1u },
                                            { 0x0158u, 0x0200u, 2u } };
    TEST_ASSERT_EQUAL_INT(0, imx219_session_write_table(&s, gain, 2u,
                                                        fake_i2c_write, &w, NULL));
    TEST_ASSERT_EQUAL_INT(IMX219_SENSOR_STREAMING, s.sensor);

    /* A failed MODE_SELECT=0 still counts as a stop; a failed
     * MODE_SELECT=1 does not start streaming. */
    const struct imx219_reg_seq off[1] = { { 0x0100u, 0u, 1u } };
    w.n = 0u;
    w.fail_at = 0;
    size_t at = 99u;
    TEST_ASSERT_EQUAL_INT(-5, imx219_session_write_table(&s, off, 1u,
                                                         fake_i2c_write, &w, &at));
    TEST_ASSERT_EQUAL_UINT32(0u, (uint32_t)at);
    TEST_ASSERT_EQUAL_INT(IMX219_SENSOR_STANDBY, s.sensor);
    w.n = 0u;
    TEST_ASSERT_EQUAL_INT(-5, imx219_session_write_table(&s, on, 1u,
                                                         fake_i2c_write, &w, NULL));
    TEST_ASSERT_EQUAL_INT(IMX219_SENSOR_STANDBY, s.sensor);
}

/* MODE_SELECT may only be written as one byte: a 16-bit write at 0x0100
 * puts the value's high byte (0x00, standby) there, and one at 0x00FF
 * its low byte, while the funnel would record the 16-bit value. Such
 * tables, and widths other than 1 or 2, are refused whole: no write
 * runs and the session is unchanged. */
static void test_imx219_funnel_refuses_wide_mode_select(void)
{
    static const struct imx219_reg_seq wide_on[2] = {
        { 0x0157u, 0xe8u, 1u },
        { 0x0100u, 0x0001u, 2u },     /* R16(MODE_SELECT, STREAMING) typo */
    };
    static const struct imx219_reg_seq wide_ff[1] = {
        { 0x00FFu, 0x0000u, 2u },     /* low byte lands in 0x0100 */
    };
    static const struct imx219_reg_seq width3[2] = {
        { 0x0157u, 0xe8u, 1u },
        { 0x0158u, 0x0200u, 3u },
    };
    /* 1-byte entries whose value doesn't fit the byte sent: 0x0101 would
     * go out as 0x01 (a start) while the session compared 0x0101. */
    static const struct imx219_reg_seq big_mode[1] = {
        { 0x0100u, 0x0101u, 1u },
    };
    static const struct imx219_reg_seq big_gain[2] = {
        { 0x0158u, 0x0200u, 2u },
        { 0x0157u, 0x0100u, 1u },
    };
    struct {
        const struct imx219_reg_seq *seq;
        size_t n;
        size_t bad;
    } cases[5] = { { wide_on, 2u, 1u }, { wide_ff, 1u, 0u }, { width3, 2u, 1u },
                   { big_mode, 1u, 0u }, { big_gain, 2u, 1u } };

    for (uint32_t k = 0; k < 5u; k++) {
        struct imx219_session s = IMX219_SESSION_INIT;
        imx219_sess_bring_up(&s);
        imx219_session_note_stream_off(&s);           /* STANDBY */
        struct fake_i2c w = { .n = 0u, .fail_at = -1 };
        size_t at = 99u;
        TEST_ASSERT_EQUAL_INT(IMX219_SESS_ERR_ARGS,
                              imx219_session_write_table(&s, cases[k].seq, cases[k].n,
                                                         fake_i2c_write, &w, &at));
        TEST_ASSERT_EQUAL_UINT32(0u, w.n);               /* nothing written */
        TEST_ASSERT_EQUAL_UINT32((uint32_t)cases[k].bad, (uint32_t)at);
        TEST_ASSERT_EQUAL_INT(IMX219_SENSOR_STANDBY, s.sensor);
        TEST_ASSERT_TRUE(s.channel_open);
    }

    /* 16-bit entries elsewhere (gain, exposure, VTS) are fine. */
    struct imx219_session s = IMX219_SESSION_INIT;
    imx219_sess_bring_up(&s);
    static const struct imx219_reg_seq ok[3] = {
        { 0x0158u, 0x0200u, 2u }, { 0x015au, 0x0640u, 2u }, { 0x0160u, 1763u, 2u },
    };
    struct fake_i2c w = { .n = 0u, .fail_at = -1 };
    TEST_ASSERT_EQUAL_INT(0, imx219_session_write_table(&s, ok, 3u, fake_i2c_write,
                                                        &w, NULL));
    TEST_ASSERT_EQUAL_UINT32(3u, w.n);
    TEST_ASSERT_EQUAL_INT(IMX219_SENSOR_STREAMING, s.sensor);
}

/* A write touching SW_RESET (0x0103) can drop the sensor to standby, so
 * it counts as a stop, attempted or successful, whatever its width. */
static void test_imx219_funnel_sw_reset_stops_stream(void)
{
    static const struct imx219_reg_seq reset1[1] = { { 0x0103u, 0x01u, 1u } };
    static const struct imx219_reg_seq reset2[1] = { { 0x0102u, 0x0001u, 2u } };
    static const struct imx219_reg_seq reset3[1] = { { 0x0103u, 0x0100u, 2u } };
    const struct imx219_reg_seq *tables[3] = { reset1, reset2, reset3 };
    for (uint32_t k = 0; k < 3u; k++) {
        for (int fail = -1; fail <= 0; fail++) {
            struct imx219_session s = IMX219_SESSION_INIT;
            imx219_sess_bring_up(&s);
            TEST_ASSERT_EQUAL_INT(IMX219_SENSOR_STREAMING, s.sensor);
            struct fake_i2c w = { .n = 0u, .fail_at = fail };
            int rc = imx219_session_write_table(&s, tables[k], 1u, fake_i2c_write,
                                                &w, NULL);
            TEST_ASSERT_EQUAL_INT(fail < 0 ? 0 : -5, rc);
            TEST_ASSERT_EQUAL_UINT32(1u, w.n);
            TEST_ASSERT_EQUAL_INT(IMX219_SENSOR_STANDBY, s.sensor);
            TEST_ASSERT_EQUAL_INT(IMX219_PLAN_RESTREAM, imx219_session_plan(&s));
        }
    }
    /* A 1-byte write at 0x0102 does not touch 0x0103. */
    struct imx219_session s = IMX219_SESSION_INIT;
    imx219_sess_bring_up(&s);
    static const struct imx219_reg_seq near[1] = { { 0x0102u, 0x01u, 1u } };
    struct fake_i2c w = { .n = 0u, .fail_at = -1 };
    TEST_ASSERT_EQUAL_INT(0, imx219_session_write_table(&s, near, 1u, fake_i2c_write,
                                                        &w, NULL));
    TEST_ASSERT_EQUAL_INT(IMX219_SENSOR_STREAMING, s.sensor);
}

static void test_imx219_funnel_stops_at_failure(void)
{
    struct imx219_session s = IMX219_SESSION_INIT;
    imx219_sess_bring_up(&s);
    const struct imx219_reg_seq seq[3] = {
        { 0x0157u, 1u, 1u }, { 0x0158u, 2u, 2u }, { 0x0100u, 0u, 1u },
    };
    struct fake_i2c w = { .n = 0u, .fail_at = 1 };
    size_t at = 99u;
    TEST_ASSERT_EQUAL_INT(-5, imx219_session_write_table(&s, seq, 3u,
                                                         fake_i2c_write, &w, &at));
    TEST_ASSERT_EQUAL_UINT32(2u, w.n);              /* third entry not written */
    TEST_ASSERT_EQUAL_UINT32(1u, (uint32_t)at);
    TEST_ASSERT_EQUAL_INT(IMX219_SENSOR_STREAMING, s.sensor);
    TEST_ASSERT_EQUAL_INT(IMX219_SESS_ERR_ARGS,
                          imx219_session_write_table(NULL, seq, 3u, fake_i2c_write, &w, NULL));
    TEST_ASSERT_EQUAL_INT(IMX219_SESS_ERR_ARGS,
                          imx219_session_write_table(&s, seq, 3u, NULL, &w, NULL));
    TEST_ASSERT_EQUAL_INT(IMX219_SESS_ERR_ARGS,
                          imx219_session_write_table(&s, NULL, 1u, fake_i2c_write, &w, NULL));
    TEST_ASSERT_EQUAL_INT(0, imx219_session_write_table(&s, NULL, 0u, fake_i2c_write, &w, NULL));
}

/* ---- imx219_session_capture_locked over fake ops (#1235) ----
 *
 * The driver (kernel/drivers/camera/imx219.c) hands its real steps to
 * this runner, so these tests exercise the code that decides what a
 * capture on the board does. Each fake step appends a letter to a log:
 * P power-on, R RCE open (PHY/CSI/CHANNEL_SETUP), M mode-init,
 * S stream-on, T settle, C capture. */

struct fake_cam {
    char     log[64];
    uint32_t n;
    int      fail_power, fail_rce, fail_mode, fail_stream, fail_capture;
    uint32_t last_seq;
};

static void fake_log(struct fake_cam *f, char c)
{
    if (f->n + 1u < sizeof(f->log)) {
        f->log[f->n++] = c;
        f->log[f->n]   = '\0';
    }
}

static int fake_power_on(void *ctx)
{
    struct fake_cam *f = ctx;
    fake_log(f, 'P');
    return f->fail_power;
}

static int fake_rce_open(void *ctx)
{
    struct fake_cam *f = ctx;
    fake_log(f, 'R');
    return f->fail_rce;
}

static int fake_mode_init(void *ctx)
{
    struct fake_cam *f = ctx;
    fake_log(f, 'M');
    return f->fail_mode;
}

static int fake_stream_on(void *ctx)
{
    struct fake_cam *f = ctx;
    fake_log(f, 'S');
    return f->fail_stream;
}

static void fake_settle(void *ctx)
{
    fake_log((struct fake_cam *)ctx, 'T');
}

static int fake_capture(void *ctx, uint32_t seq)
{
    struct fake_cam *f = ctx;
    fake_log(f, 'C');
    f->last_seq = seq;
    return f->fail_capture;
}

static const struct imx219_session_ops fake_ops = {
    .power_on  = fake_power_on,
    .rce_open  = fake_rce_open,
    .mode_init = fake_mode_init,
    .stream_on = fake_stream_on,
    .settle    = fake_settle,
    .capture   = fake_capture,
};

/* One capture through the runner, the way imx219_capture_one_frame
 * calls it (lock held). Returns the rc; the fake's log is reset first
 * so it shows only this call's steps. */
static int run_capture(struct imx219_session *s, struct fake_cam *f)
{
    f->n = 0u;
    f->log[0] = '\0';
    int rc = imx219_session_lock(s);
    if (rc != 0) {
        return rc;   /* the callers' rc assertions then fail */
    }
    rc = imx219_session_capture_locked(s, &fake_ops, f, NULL);
    imx219_session_unlock(s);
    return rc;
}

static void test_imx219_runner_refuses_without_lock(void)
{
    struct imx219_session s = IMX219_SESSION_INIT;
    struct fake_cam f = {0};
    TEST_ASSERT_EQUAL_INT(IMX219_SESS_ERR_NOT_LOCKED,
                          imx219_session_capture_locked(&s, &fake_ops, &f, NULL));
    TEST_ASSERT_EQUAL_UINT32(0u, f.n);
    TEST_ASSERT_EQUAL_INT(0, imx219_session_lock(&s));
    TEST_ASSERT_EQUAL_INT(IMX219_SESS_ERR_ARGS,
                          imx219_session_capture_locked(&s, NULL, &f, NULL));
    imx219_session_unlock(&s);
}

/* First capture does everything once; later ones only capture. */
static void test_imx219_runner_full_bringup_then_capture_only(void)
{
    struct imx219_session s = IMX219_SESSION_INIT;
    struct fake_cam f = {0};
    TEST_ASSERT_EQUAL_INT(0, run_capture(&s, &f));
    TEST_ASSERT_EQUAL_STRING("PRMSTC", f.log);
    TEST_ASSERT_EQUAL_UINT32(1u, f.last_seq);
    TEST_ASSERT_EQUAL_INT(0, run_capture(&s, &f));
    TEST_ASSERT_EQUAL_STRING("C", f.log);
    TEST_ASSERT_EQUAL_UINT32(2u, f.last_seq);
}

/* The #1235 bug: csidiag stops streaming at its end; the next capture
 * must restart the sensor (mode-init + stream-on) on the same channel. */
static void test_imx219_runner_restreams_after_csidiag_stream_off(void)
{
    struct imx219_session s = IMX219_SESSION_INIT;
    struct fake_cam f = {0};
    TEST_ASSERT_EQUAL_INT(0, run_capture(&s, &f));
    imx219_session_note_stream_off(&s);          /* csidiag's tail */
    TEST_ASSERT_EQUAL_INT(0, run_capture(&s, &f));
    TEST_ASSERT_EQUAL_STRING("MSTC", f.log);
    TEST_ASSERT_EQUAL_UINT32(2u, f.last_seq);    /* same channel */
}

/* The `imx219` command's power-on (LP-11 step) on a streaming session. */
static void test_imx219_runner_restreams_after_imx219_power_on(void)
{
    struct imx219_session s = IMX219_SESSION_INIT;
    struct fake_cam f = {0};
    TEST_ASSERT_EQUAL_INT(0, run_capture(&s, &f));
    imx219_session_note_power_on(&s, true);
    TEST_ASSERT_EQUAL_INT(0, run_capture(&s, &f));
    TEST_ASSERT_EQUAL_STRING("MSTC", f.log);
}

static void test_imx219_runner_powers_on_after_power_off(void)
{
    struct imx219_session s = IMX219_SESSION_INIT;
    struct fake_cam f = {0};
    TEST_ASSERT_EQUAL_INT(0, run_capture(&s, &f));
    imx219_session_note_power_off(&s);
    TEST_ASSERT_EQUAL_INT(0, run_capture(&s, &f));
    TEST_ASSERT_EQUAL_STRING("PMSTC", f.log);
}

/* A capture without a frame (status != SUCCESS, or no STATUS_IND)
 * restarts streaming on the next call instead of failing forever. */
static void test_imx219_runner_no_frame_restarts_stream(void)
{
    struct imx219_session s = IMX219_SESSION_INIT;
    struct fake_cam f = {0};
    TEST_ASSERT_EQUAL_INT(0, run_capture(&s, &f));
    f.fail_capture = IMX219_CAPTURE_NO_FRAME;
    TEST_ASSERT_EQUAL_INT(IMX219_CAPTURE_NO_FRAME, run_capture(&s, &f));
    TEST_ASSERT_EQUAL_STRING("C", f.log);
    f.fail_capture = 0;
    TEST_ASSERT_EQUAL_INT(0, run_capture(&s, &f));
    TEST_ASSERT_EQUAL_STRING("MSTC", f.log);
    /* Any other capture error is not a stream problem: no restart. */
    f.fail_capture = -5;
    TEST_ASSERT_EQUAL_INT(-5, run_capture(&s, &f));
    f.fail_capture = 0;
    TEST_ASSERT_EQUAL_INT(0, run_capture(&s, &f));
    TEST_ASSERT_EQUAL_STRING("C", f.log);
}

/* Each step's failure: the rc comes back, later steps don't run, and
 * the retry resumes without a second CHANNEL_SETUP once one succeeded. */
static void test_imx219_runner_step_failures(void)
{
    struct fake_cam f = {0};

    struct imx219_session s1 = IMX219_SESSION_INIT;
    f.fail_power = -2;
    TEST_ASSERT_EQUAL_INT(-2, run_capture(&s1, &f));
    TEST_ASSERT_EQUAL_STRING("P", f.log);
    TEST_ASSERT_EQUAL_INT(IMX219_SENSOR_OFF, s1.sensor);
    TEST_ASSERT_FALSE(s1.channel_open);
    f.fail_power = 0;
    TEST_ASSERT_EQUAL_INT(0, run_capture(&s1, &f));
    TEST_ASSERT_EQUAL_STRING("PRMSTC", f.log);

    struct imx219_session s2 = IMX219_SESSION_INIT;
    f.fail_rce = -1;
    TEST_ASSERT_EQUAL_INT(-1, run_capture(&s2, &f));
    TEST_ASSERT_EQUAL_STRING("PR", f.log);
    TEST_ASSERT_FALSE(s2.channel_open);
    f.fail_rce = 0;
    TEST_ASSERT_EQUAL_INT(0, run_capture(&s2, &f));
    TEST_ASSERT_EQUAL_STRING("PRMSTC", f.log);

    struct imx219_session s3 = IMX219_SESSION_INIT;
    f.fail_mode = -3;
    TEST_ASSERT_EQUAL_INT(-3, run_capture(&s3, &f));
    TEST_ASSERT_EQUAL_STRING("PRM", f.log);
    TEST_ASSERT_TRUE(s3.channel_open);
    f.fail_mode = 0;
    TEST_ASSERT_EQUAL_INT(0, run_capture(&s3, &f));
    TEST_ASSERT_EQUAL_STRING("MSTC", f.log);     /* no second R */

    struct imx219_session s4 = IMX219_SESSION_INIT;
    f.fail_stream = -4;
    TEST_ASSERT_EQUAL_INT(-4, run_capture(&s4, &f));
    TEST_ASSERT_EQUAL_STRING("PRMS", f.log);
    TEST_ASSERT_EQUAL_INT(IMX219_SENSOR_STANDBY, s4.sensor);
    f.fail_stream = 0;
    TEST_ASSERT_EQUAL_INT(0, run_capture(&s4, &f));
    TEST_ASSERT_EQUAL_STRING("MSTC", f.log);
}

/* Any order of stops and captures through the runner: one RCE open,
 * and every capture step finds a streaming sensor. */
static void test_imx219_session_mixed_order_one_channel_setup(void)
{
    struct imx219_session s = IMX219_SESSION_INIT;
    struct fake_cam f = {0};
    unsigned setups = 0u, restarts = 0u, captures = 0u;
    /* 'c' = capture, 'd' = stream-off (csidiag tail),
     * 'p' = power_on (imx219 command), 'o' = power_off. */
    const char *seq = "cdcccpcdpccocdc";
    for (const char *op = seq; *op != '\0'; op++) {
        if (*op == 'd') {
            imx219_session_note_stream_off(&s);
        } else if (*op == 'p') {
            imx219_session_note_power_on(&s, true);
        } else if (*op == 'o') {
            imx219_session_note_power_off(&s);
        } else {
            TEST_ASSERT_EQUAL_INT(0, run_capture(&s, &f));
            TEST_ASSERT_EQUAL_INT(IMX219_SENSOR_STREAMING, s.sensor);
            for (uint32_t i = 0; i < f.n; i++) {
                setups   += (f.log[i] == 'R') ? 1u : 0u;
                restarts += (f.log[i] == 'S') ? 1u : 0u;
            }
            captures++;
        }
    }
    TEST_ASSERT_EQUAL_UINT(1u, setups);
    TEST_ASSERT_EQUAL_UINT(9u, captures);
    /* Initial bring-up + restarts after d, p, d+p, o, d. */
    TEST_ASSERT_EQUAL_UINT(6u, restarts);
    TEST_ASSERT_EQUAL_UINT32(9u, s.capture_seq);
}

/* pi_mutex has no recursion check: a helper that calls a public,
 * locking imx219_* function while the lock is held would hang its task
 * forever. imx219_session_lock() refuses instead, and the lock stays
 * usable. */
static void test_imx219_session_lock_refuses_recursion(void)
{
    struct imx219_session s = IMX219_SESSION_INIT;
    TEST_ASSERT_EQUAL_INT(IMX219_SESS_ERR_ARGS, imx219_session_lock(NULL));
    TEST_ASSERT_EQUAL_INT(0, imx219_session_lock(&s));
    TEST_ASSERT_EQUAL_INT(IMX219_SESS_ERR_RECURSIVE, imx219_session_lock(&s));
    TEST_ASSERT_TRUE(pi_mutex_held_by_self(&s.lock));   /* still ours, once */
    imx219_session_unlock(&s);
    TEST_ASSERT_FALSE(pi_mutex_held_by_self(&s.lock));
    TEST_ASSERT_EQUAL_INT(0, imx219_session_lock(&s));
    imx219_session_unlock(&s);
}

/* The driver-shaped case: a capture step (running under the lock)
 * calls a public wrapper, modelled by a step that takes the session
 * lock. The capture fails with IMX219_SESS_ERR_RECURSIVE and returns;
 * the next capture works. */
static struct imx219_session recursive_sess = IMX219_SESSION_INIT;

static int fake_stream_on_recursive(void *ctx)
{
    struct fake_cam *f = ctx;
    fake_log(f, 'S');
    int rc = imx219_session_lock(&recursive_sess);
    if (rc == 0) {
        imx219_session_unlock(&recursive_sess);   /* not reached when refused */
    }
    return rc;
}

static void test_imx219_runner_helper_calling_public_fails_fast(void)
{
    struct imx219_session_ops ops = fake_ops;
    ops.stream_on = fake_stream_on_recursive;
    struct fake_cam f = {0};
    pi_mutex_init(&recursive_sess.lock);
    recursive_sess.channel_open = false;
    recursive_sess.sensor = IMX219_SENSOR_OFF;
    recursive_sess.capture_seq = 0u;

    TEST_ASSERT_EQUAL_INT(0, imx219_session_lock(&recursive_sess));
    int rc = imx219_session_capture_locked(&recursive_sess, &ops, &f, NULL);
    imx219_session_unlock(&recursive_sess);
    TEST_ASSERT_EQUAL_INT(IMX219_SESS_ERR_RECURSIVE, rc);
    TEST_ASSERT_EQUAL_STRING("PRMS", f.log);
    TEST_ASSERT_FALSE(pi_mutex_held_by_self(&recursive_sess.lock));

    f.n = 0u;
    f.log[0] = '\0';
    TEST_ASSERT_EQUAL_INT(0, imx219_session_lock(&recursive_sess));
    rc = imx219_session_capture_locked(&recursive_sess, &fake_ops, &f, NULL);
    imx219_session_unlock(&recursive_sess);
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_STRING("MSTC", f.log);
}

/* The session lock is a real sleeping mutex: a second task asking for
 * it while a capture holds it waits until the capture lets go. */
static struct imx219_session lock_sess = IMX219_SESSION_INIT;
static volatile int lock_waiter_got;
static volatile int lock_waiter_done;

static void lock_waiter_entry(void *arg)
{
    (void)arg;
    if (imx219_session_lock(&lock_sess) != 0) {
        lock_waiter_done = 1;
        task_exit();
    }
    lock_waiter_got = 1;
    imx219_session_unlock(&lock_sess);
    lock_waiter_done = 1;
    task_exit();
}

static void test_imx219_session_lock_blocks_second_task(void)
{
    lock_waiter_got  = 0;
    lock_waiter_done = 0;
    pi_mutex_init(&lock_sess.lock);

    TEST_ASSERT_EQUAL_INT(0, imx219_session_lock(&lock_sess));
    struct task *t = task_create_with_priority("imx219_lockw", lock_waiter_entry,
                                               NULL, TASK_PRIORITY_NORMAL);
    if (t == NULL) {
        imx219_session_unlock(&lock_sess);
    }
    TEST_ASSERT_NOT_NULL(t);
    task_set_affinity(t, 0);
    scheduler_add_task_to_cpu(t, 0);
    /* Give the waiter time to run and block on the lock. */
    task_sleep_ms(30);
    int got_while_held = lock_waiter_got;
    bool waiter_queued = (lock_sess.lock.wait_head != NULL);
    imx219_session_unlock(&lock_sess);
    for (uint32_t ms = 0; ms < 2000u && !lock_waiter_done; ms++) {
        task_sleep_ms(1);
    }
    if (!lock_waiter_done) {
        scheduler_terminate_task(t);
        task_destroy(t);
    }
    TEST_ASSERT_EQUAL_INT(0, got_while_held);
    TEST_ASSERT_TRUE_MESSAGE(waiter_queued, "second task did not block on the lock");
    TEST_ASSERT_EQUAL_INT(1, lock_waiter_got);
    TEST_ASSERT_EQUAL_INT(1, lock_waiter_done);
}

/*
 * Test: imx219_streaming_enable / _disable return -1 on QEMU
 * (stub path) and validate the I²C parameter encoding constants
 * the real Jetson driver uses. MODE_SELECT register address +
 * STREAMING / STANDBY values are wire-format bytes the sensor
 * latches directly; pin them so an accidental rename in
 * imx219.h breaks the build.
 */
static void test_imx219_streaming_constants_and_stubs(void)
{
    /* Constants — pin the IMX219 datasheet values. */
    TEST_ASSERT_EQUAL_HEX16(0x0100u, IMX219_REG_MODE_SELECT);
    TEST_ASSERT_EQUAL_HEX8(0x00u,    IMX219_MODE_STANDBY);
    TEST_ASSERT_EQUAL_HEX8(0x01u,    IMX219_MODE_STREAMING);
    /* Pixel array geometry — IMX219 datasheet §6.1. */
    TEST_ASSERT_EQUAL_UINT32(8u,    IMX219_PIXEL_ARRAY_LEFT);
    TEST_ASSERT_EQUAL_UINT32(8u,    IMX219_PIXEL_ARRAY_TOP);
    TEST_ASSERT_EQUAL_UINT32(3280u, IMX219_PIXEL_ARRAY_WIDTH);
    TEST_ASSERT_EQUAL_UINT32(2464u, IMX219_PIXEL_ARRAY_HEIGHT);
    TEST_ASSERT_EQUAL_UINT32(24000000u, IMX219_XCLK_FREQ_HZ);
    /* Binning mode register values. */
    TEST_ASSERT_EQUAL_HEX8(0x00u, IMX219_BINNING_NONE);
    TEST_ASSERT_EQUAL_HEX8(0x01u, IMX219_BINNING_X2);
    TEST_ASSERT_EQUAL_HEX8(0x03u, IMX219_BINNING_X2_ANALOG);
    /* The streaming calls themselves are covered on an unpowered bus
     * by test_imx219_stream_off_refused_on_unpowered_bus and
     * test_imx219_register_access_refused_on_unpowered_bus. */
}

/*
 * Test: tegra_i2c_write_reg16_val16 argument validation is symmetric
 * with tegra_i2c_write_reg16. Its refusal on an unpowered bus is
 * covered by test_tegra_i2c_guard_write_reg16_val16_unpowered; the
 * big-endian wire format is exercised on hardware via
 * imx219_set_mode_binning_1640x1232.
 */
static void test_tegra_i2c_write_reg16_val16_arg_validation(void)
{
    /* NULL bus → -1. */
    TEST_ASSERT_EQUAL_INT(-1,
        tegra_i2c_write_reg16_val16(NULL, 0x10u, 0x0000u, 0x0000u));
    /* Invalid 8-bit slave → -1 (slave > 0x7F). */
    TEST_ASSERT_EQUAL_INT(-1,
        tegra_i2c_write_reg16_val16(&tegra_i2c_cam_bus, 0x80u,
                                    0x0000u, 0x0000u));
}

/*
 * Test: vi_channel_config bitfield bit positions match the L4T
 * comment ordering. _Static_assert can pin offsets but cannot see
 * inside bit-packed members, so this runtime test sets each flag
 * individually on a zero-init struct and verifies the underlying
 * 32-bit container word reads back as the expected (1u << bit_pos).
 * Also verifies the bitfield write doesn't bleed into byte 4
 * (`match.datatype`, which sits immediately after the container).
 *
 * If a future toolchain or struct reorder changes the bit packing,
 * RCE will program VI registers with the wrong flags and capture
 * silently does the wrong thing — this test catches it before any
 * hardware deploy.
 */
static void test_camrtc_vi_channel_config_bitfield_positions(void)
{
    struct camrtc_vi_channel_config cfg;

    /* Each iteration zeroes the whole struct, sets one bitfield to
     * 1, reads the underlying 4-byte container word, and checks
     * that the adjacent `match.datatype` byte at offset 4 stays
     * zero (no write-bleed past the container). */
    #define CHECK_BIT(field, bit) do {                              \
        for (size_t _i = 0; _i < sizeof(cfg); _i++) {               \
            ((volatile uint8_t *)&cfg)[_i] = 0u;                    \
        }                                                           \
        cfg.field = 1u;                                             \
        uint32_t _word = *(volatile uint32_t *)&cfg;                \
        TEST_ASSERT_EQUAL_HEX32(((uint32_t)1u) << (bit), _word);    \
        TEST_ASSERT_EQUAL_HEX8(0u, cfg.match.datatype);             \
    } while (0)

    CHECK_BIT(dt_enable,                  0);
    CHECK_BIT(embdata_enable,             1);
    CHECK_BIT(flush_enable,               2);
    CHECK_BIT(flush_periodic,             3);
    CHECK_BIT(line_timer_enable,          4);
    CHECK_BIT(line_timer_periodic,        5);
    CHECK_BIT(pixfmt_enable,              6);
    CHECK_BIT(pixfmt_wide_enable,         7);
    CHECK_BIT(pixfmt_wide_endian,         8);
    CHECK_BIT(pixfmt_pdaf_replace_enable, 9);
    CHECK_BIT(ispbufa_enable,             10);
    CHECK_BIT(ispbufb_enable,             11);
    CHECK_BIT(compand_enable,             12);

    #undef CHECK_BIT

    /* Set all 13 single-bit flags simultaneously; underlying word
     * must read back as bits 0..12 set (= 0x1FFF). pad_flags__:19
     * stays untouched so bits 13..31 remain zero. */
    for (size_t i = 0; i < sizeof(cfg); i++) {
        ((volatile uint8_t *)&cfg)[i] = 0u;
    }
    cfg.dt_enable                  = 1u;
    cfg.embdata_enable             = 1u;
    cfg.flush_enable               = 1u;
    cfg.flush_periodic             = 1u;
    cfg.line_timer_enable          = 1u;
    cfg.line_timer_periodic        = 1u;
    cfg.pixfmt_enable              = 1u;
    cfg.pixfmt_wide_enable         = 1u;
    cfg.pixfmt_wide_endian         = 1u;
    cfg.pixfmt_pdaf_replace_enable = 1u;
    cfg.ispbufa_enable             = 1u;
    cfg.ispbufb_enable             = 1u;
    cfg.compand_enable             = 1u;
    TEST_ASSERT_EQUAL_HEX32(0x1FFFu, *(volatile uint32_t *)&cfg);
    /* And `match.datatype` at offset 4 still zero. */
    TEST_ASSERT_EQUAL_HEX8(0u, cfg.match.datatype);
}

int test_suite_camera(void)
{
    UnityBegin("Camera C-API tests");
    RUN_TEST(test_camera_open_mock);
    RUN_TEST(test_camera_open_unknown_returns_minus_one);
    RUN_TEST(test_camera_open_rc_maps_not_powered_distinctly);
    RUN_TEST(test_camera_imx219_capture_refused_when_bus_unpowered);
    RUN_TEST(test_camera_open_null_safe);
    RUN_TEST(test_camera_preprocess_bad_args);
    RUN_TEST(test_camera_preprocess_mock_first_pixel);
    RUN_TEST(test_camera_preprocess_t_r16_matches_raw10);
    RUN_TEST(test_camera_preprocess_invert_flips_polarity);
    RUN_TEST(test_camera_preprocess_center_crop_changes_output);
    RUN_TEST(test_camera_open_populates_recommended_defaults);
    RUN_TEST(test_imx219_runtime_gain_exposure_stubs);
    RUN_TEST(test_camera_flatfield_roundtrip);
    RUN_TEST(test_camera_flatfield_uniform_input_is_identity);
    RUN_TEST(test_tegra_i2c_stubs_return_minus_one);
    RUN_TEST(test_tegra_i2c_guard_write_reg16_unpowered);
    RUN_TEST(test_tegra_i2c_guard_write_reg16_val16_unpowered);
    RUN_TEST(test_tegra_i2c_guard_read_reg16_unpowered);
    RUN_TEST(test_tegra_i2c_guard_dump_status_unpowered);
    RUN_TEST(test_tegra_i2c_guard_arg_order_and_warn_once);
    RUN_TEST(test_tegra_i2c_powered_bus_does_access);
    RUN_TEST(test_imx219_stream_off_refused_on_unpowered_bus);
    RUN_TEST(test_imx219_register_access_refused_on_unpowered_bus);
    RUN_TEST(test_imx219_cam_bus_ensure_powered_refuses);
    RUN_TEST(test_imx219_uefi_unpowered_bus_never_reaches_init);
    RUN_TEST(test_imx219_cam_bus_rc_from_init_mapping);
    RUN_TEST(test_imx219_ensure_powered_accepts_powered_bus);
    RUN_TEST(test_imx219_wedged_bus_is_sticky);
    RUN_TEST(test_imx219_wedged_transition_sets_sticky_flag);
    RUN_TEST(test_imx219_boot_hook_timeout_sets_wedged);
    RUN_TEST(test_imx219_cam_bus_reset_unpowers_and_unwedges);
    RUN_TEST(test_tegra_i2c_cam_bus_wiring);
    RUN_TEST(test_tegra_i2c_cam_cold_refuses_off_jetson);
    RUN_TEST(test_tegra_i2c_cam_cold_ops_wiring);
    RUN_TEST(test_tegra_i2c_cam_bring_up_follows_boot_source);
    RUN_TEST(test_tegra_i2c_cold_run_order);
    RUN_TEST(test_tegra_i2c_cold_run_failures_stop_before_mmio);
    RUN_TEST(test_tegra_i2c_cold_run_rate_tolerance);
    RUN_TEST(test_tegra_i2c_cold_run_reset_fallback);
    RUN_TEST(test_tegra_i2c_bring_up_choice);
    RUN_TEST(test_tegra_i2c_cam_boot_hook_decision);
    RUN_TEST(test_tegra_i2c_cam_boot_hook_real_entry);
    RUN_TEST(test_tegra_i2c_api_arg_validation);
    RUN_TEST(test_gpio_tegra_null_safe);
    RUN_TEST(test_gpio_tegra_cam_pin_wiring);
    RUN_TEST(test_imx219_read_chip_id_null_safe);
    RUN_TEST(test_imx219_power_off_safe);
    RUN_TEST(test_tegra_i2c_dump_status_bounds);
    RUN_TEST(test_nvcsi_null_safe);
    RUN_TEST(test_nvcsi_imx219_a_port_wiring);
    RUN_TEST(test_nvcsi_stream_init_arg_validation);
    RUN_TEST(test_camrtc_stubs_return_minus_one);
    RUN_TEST(test_camrtc_send_msg_null_resp_allowed);
    RUN_TEST(test_camrtc_send_irq_uninit_returns_negative);
    RUN_TEST(test_camrtc_ivc_init_arg_validation);
    RUN_TEST(test_camrtc_ivc_predicates_uninit_safe);
    RUN_TEST(test_camrtc_ivc_send_recv_uninit_returns_negative);
    RUN_TEST(test_camrtc_capture_stubs_return_minus_one);
    RUN_TEST(test_camrtc_capture_null_out_result_safe);
    RUN_TEST(test_imx219_session_close_resets_rce_replies);
    RUN_TEST(test_camrtc_vi_req_accessors);
    RUN_TEST(test_camrtc_ch_setup_accessors_uninit_zero);
    RUN_TEST(test_camrtc_vi_channel_config_bitfield_positions);
    RUN_TEST(test_camrtc_frame_buffer_accessors);
    RUN_TEST(test_camrtc_memoryinfo_overlay_roundtrip);
    RUN_TEST(test_imx219_streaming_constants_and_stubs);
    RUN_TEST(test_imx219_session_fresh_needs_full_bringup);
    RUN_TEST(test_imx219_session_stream_off_restarts_streaming);
    RUN_TEST(test_imx219_session_power_on_while_streaming_restarts);
    RUN_TEST(test_imx219_session_power_off_powers_and_restreams);
    RUN_TEST(test_imx219_session_failed_stream_on_stays_pending);
    RUN_TEST(test_imx219_session_seq_per_channel);
    RUN_TEST(test_imx219_runner_refuses_without_lock);
    RUN_TEST(test_imx219_runner_full_bringup_then_capture_only);
    RUN_TEST(test_imx219_runner_restreams_after_csidiag_stream_off);
    RUN_TEST(test_imx219_runner_restreams_after_imx219_power_on);
    RUN_TEST(test_imx219_runner_powers_on_after_power_off);
    RUN_TEST(test_imx219_runner_no_frame_restarts_stream);
    RUN_TEST(test_imx219_runner_step_failures);
    RUN_TEST(test_imx219_session_mixed_order_one_channel_setup);
    RUN_TEST(test_imx219_session_lock_blocks_second_task);
    RUN_TEST(test_imx219_session_lock_refuses_recursion);
    RUN_TEST(test_imx219_runner_helper_calling_public_fails_fast);
    RUN_TEST(test_imx219_funnel_sized_table_stops_stream);
    RUN_TEST(test_imx219_funnel_mode_select_on_off);
    RUN_TEST(test_imx219_funnel_refuses_wide_mode_select);
    RUN_TEST(test_imx219_funnel_sw_reset_stops_stream);
    RUN_TEST(test_imx219_funnel_stops_at_failure);
    RUN_TEST(test_camera_bayer_stats_mock_known_values);
    RUN_TEST(test_camera_bayer_stats_t_r16_channel_mapping);
    RUN_TEST(test_camera_bayer_stats_bad_args);
    RUN_TEST(test_camera_last_frame);
    RUN_TEST(test_tegra_i2c_write_reg16_val16_arg_validation);
    return UnityEnd();
}

/* =============================================================================
 * Tegra234 clock-id pins
 *
 * Compile-time assertions guarding kernel/include/tegra234_clocks.h
 * against accidental value drift. Each #define from the header is
 * pinned to the upstream Linux v6.12 dt-binding value (cached under
 * ~/slmos-ref/linux/linux-dt-bindings-tegra234-{clock,reset,powergate}.h).
 *
 * If a future port of these constants from a newer upstream changes
 * any value, this assertion fires at compile time — much cheaper than
 * discovering the wrong clock gates the wrong peripheral on hardware.
 * ========================================================================== */

_Static_assert(TEGRA234_CLK_I2C1   == 48u,  "TEGRA234_CLK_I2C1 drift");
_Static_assert(TEGRA234_CLK_I2C2   == 49u,  "TEGRA234_CLK_I2C2 drift");
_Static_assert(TEGRA234_CLK_I2C3   == 50u,  "TEGRA234_CLK_I2C3 drift");
_Static_assert(TEGRA234_CLK_I2C4   == 51u,  "TEGRA234_CLK_I2C4 drift");
_Static_assert(TEGRA234_CLK_I2C5   == 305u, "TEGRA234_CLK_I2C5 drift (the BPMP power I2C is at a different position from I2C1..4 / I2C6..9)");
_Static_assert(TEGRA234_CLK_I2C6   == 52u,  "TEGRA234_CLK_I2C6 drift");
_Static_assert(TEGRA234_CLK_I2C7   == 53u,  "TEGRA234_CLK_I2C7 drift");
_Static_assert(TEGRA234_CLK_I2C8   == 54u,  "TEGRA234_CLK_I2C8 drift");
_Static_assert(TEGRA234_CLK_I2C9   == 55u,  "TEGRA234_CLK_I2C9 drift");

_Static_assert(TEGRA234_RESET_I2C1 == 24u, "TEGRA234_RESET_I2C1 drift");
_Static_assert(TEGRA234_RESET_I2C2 == 29u, "TEGRA234_RESET_I2C2 drift");
_Static_assert(TEGRA234_RESET_I2C3 == 30u, "TEGRA234_RESET_I2C3 drift");
_Static_assert(TEGRA234_RESET_I2C4 == 31u, "TEGRA234_RESET_I2C4 drift");
_Static_assert(TEGRA234_RESET_I2C6 == 32u, "TEGRA234_RESET_I2C6 drift");
_Static_assert(TEGRA234_RESET_I2C7 == 33u, "TEGRA234_RESET_I2C7 drift");
_Static_assert(TEGRA234_RESET_I2C8 == 34u, "TEGRA234_RESET_I2C8 drift");
_Static_assert(TEGRA234_RESET_I2C9 == 35u, "TEGRA234_RESET_I2C9 drift");
_Static_assert(TEGRA234_CLK_PLLP_OUT0 == 102u, "TEGRA234_CLK_PLLP_OUT0 drift (I2C assigned-clock-parents)");
_Static_assert(TEGRA_I2C_CAM_CLK_ID == TEGRA234_CLK_I2C3 && TEGRA_I2C_CAM_RESET_ID == (int)TEGRA234_RESET_I2C3, "cam_i2c is I2C3 (tegra234.dtsi i2c@3180000)");

_Static_assert(TEGRA234_CLK_NVCSI    == 81u, "TEGRA234_CLK_NVCSI drift");
_Static_assert(TEGRA234_CLK_NVCSILP  == 82u, "TEGRA234_CLK_NVCSILP drift");
_Static_assert(TEGRA234_RESET_NVCSI  == 43u, "TEGRA234_RESET_NVCSI drift");

_Static_assert(TEGRA234_CLK_VI       == 166u, "TEGRA234_CLK_VI drift");
_Static_assert(TEGRA234_CLK_VI_CONST == 196u, "TEGRA234_CLK_VI_CONST drift");
_Static_assert(TEGRA234_RESET_VI     == 112u, "TEGRA234_RESET_VI drift");
_Static_assert(TEGRA234_RESET_VI2    == 115u, "TEGRA234_RESET_VI2 drift");

/* Camera RTCPU (RCE). Used by `camrtc_init` to power RCE up —
 * see `kernel/drivers/camrtc/camrtc.c` + closed
 * issue #438 for the BPMP poweron sequence that depends on these
 * exact IDs. Pin them against
 * `~/slmos-ref/linux/linux-dt-bindings-tegra234-{clock,reset}.h`. */
_Static_assert(TEGRA234_CLK_RCE_CPU_NIC == 113u,
    "TEGRA234_CLK_RCE_CPU_NIC drift");
_Static_assert(TEGRA234_CLK_RCE_NIC     == 114u,
    "TEGRA234_CLK_RCE_NIC drift");
_Static_assert(TEGRA234_CLK_RCE_CPU     == 433u,
    "TEGRA234_CLK_RCE_CPU drift");
_Static_assert(TEGRA234_RESET_RCE_ALL   ==  81u,
    "TEGRA234_RESET_RCE_ALL drift");

_Static_assert(TEGRA234_POWER_DOMAIN_VI   == 28u,
    "TEGRA234_POWER_DOMAIN_VI drift (Video Input — distinct from VIC at id 29)");
_Static_assert(TEGRA234_POWER_DOMAIN_ISPA == 22u,
    "TEGRA234_POWER_DOMAIN_ISPA drift");

/* CAMRTC CH_SETUP wire-format ABI pins. These constants and struct
 * sizes are exchanged with RCE firmware, so a typo or accidental
 * field reorder must fail the build, not boot. The TLV tag spells
 * 'IVC-SETU' little-endian; the struct is exactly 88 bytes. */
_Static_assert(CAMRTC_TAG_IVC_SETUP
    == ((uint64_t)0x55544553ULL << 32 | (uint64_t)0x2D435649ULL),
    "CAMRTC_TAG_IVC_SETUP must encode 'IVC-SETU' little-endian");
_Static_assert(sizeof(struct camrtc_tlv_ivc_setup) == 88,
    "camrtc_tlv_ivc_setup must be exactly 88 bytes (RCE wire format)");
_Static_assert(offsetof(struct camrtc_tlv_ivc_setup, tag) == 0,
    "camrtc_tlv_ivc_setup.tag must be at offset 0");
_Static_assert(offsetof(struct camrtc_tlv_ivc_setup, len) == 8,
    "camrtc_tlv_ivc_setup.len must be at offset 8");
_Static_assert(offsetof(struct camrtc_tlv_ivc_setup, rx_iova) == 16,
    "camrtc_tlv_ivc_setup.rx_iova must be at offset 16");
_Static_assert(offsetof(struct camrtc_tlv_ivc_setup, tx_iova) == 32,
    "camrtc_tlv_ivc_setup.tx_iova must be at offset 32");
_Static_assert(offsetof(struct camrtc_tlv_ivc_setup, channel_group) == 48,
    "camrtc_tlv_ivc_setup.channel_group must be at offset 48");
_Static_assert(offsetof(struct camrtc_tlv_ivc_setup, ivc_service) == 56,
    "camrtc_tlv_ivc_setup.ivc_service must be at offset 56");
_Static_assert(RTCPU_CH_SUCCESS == 0u, "RTCPU_CH_SUCCESS drift");
_Static_assert(RTCPU_CH_ERR_INVALID_IOVA == 131u,
    "RTCPU_CH_ERR_INVALID_IOVA drift (status returned for an out-of-aperture region)");
_Static_assert(CAMRTC_IVC_CONFIG_SIZE == 4096u,
    "CAMRTC_IVC_CONFIG_SIZE drift (RCE expects exactly 4 KB before the rings)");
_Static_assert(TEGRA_IVC_HEADER_SIZE == 128u,
    "TEGRA_IVC_HEADER_SIZE drift (2 * 64 B per tegra-ivc spec)");
_Static_assert(CAMRTC_HSP_CH_SETUP == 0x44u,
    "CAMRTC_HSP_CH_SETUP opcode drift (RCE protocol ID)");

/* CH_SETUP region size sanity. The region holds the TLV array (4 KB)
 * + capture-control rx (20608 B) + capture-control tx (20608 B) +
 * capture rx (4224 B) + capture tx (4224 B) = 53760 B. The 64 KB
 * carveout in `kernel/drivers/camrtc/camrtc.c:CAMRTC_CTRL_REGION_RESERVED`
 * must comfortably contain it. The number is computed from upstream
 * L4T constants (88 B/TLV, 128 B header, 64 frames per direction)
 * so any future change to nframes/frame_size breaks this assert
 * before it silently overflows the carveout.
 *
 * Calculation guard: 4096 + 2*(128 + 64*320) + 2*(128 + 64*64). */
_Static_assert(
    CAMRTC_IVC_CONFIG_SIZE
    + 2u * (TEGRA_IVC_HEADER_SIZE + 64u * 320u)
    + 2u * (TEGRA_IVC_HEADER_SIZE + 64u *  64u)
    == 53760u,
    "CH_SETUP region used-bytes calculation drift — review camrtc.c "
    "CAMRTC_CTRL_REGION_BYTES vs the carveout reservation");

/* IVC channel geometry pins. The constants in camrtc_layout.h are
 * shared by camrtc.c (CH_SETUP TLV write) and camrtc_capture.c
 * (camrtc_ivc_init) — the pair MUST agree per side, otherwise RCE
 * binds the rings with one geometry while AP walks them with
 * another. These pins fail at build time if any constant drifts
 * from the L4T `tegra234-camera.dtsi` ivccontrol@3 / ivccapture@4
 * defaults. */
_Static_assert(CAMRTC_GROUP_CAPTURE  == 1u,
    "CAMRTC_GROUP_CAPTURE drift — both channels must share group=1");
_Static_assert(CAMRTC_VERSION        == 0u,
    "CAMRTC_VERSION drift — capture-rtcpu protocol version is 0");
_Static_assert(CAMRTC_CTRL_NFRAMES   == 64u,
    "CAMRTC_CTRL_NFRAMES drift — capture-control ring depth");
_Static_assert(CAMRTC_CTRL_FRAME_SIZE == 320u,
    "CAMRTC_CTRL_FRAME_SIZE drift — capture-control frame size");
_Static_assert(CAMRTC_CAP_NFRAMES    == 64u,
    "CAMRTC_CAP_NFRAMES drift — capture ring depth (SLM-OS uses 64; "
    "L4T uses 512 — review the region-size assert if growing this)");
_Static_assert(CAMRTC_CAP_FRAME_SIZE == 64u,
    "CAMRTC_CAP_FRAME_SIZE drift — capture frame size");

/* Capture-control message wire-format pins. The structs are
 * exchanged byte-for-byte with RCE firmware over the IVC ring;
 * these asserts catch field-reorder or struct-resize regressions
 * at compile time. Header is 8 B, PHY_STREAM_OPEN_REQ body is
 * 16 B, PHY_STREAM_OPEN_RESP body is 8 B per L4T's
 * `~/slmos-ref/tegra-l4t/l4t-camrtc-capture-messages.h`. */
_Static_assert(sizeof(struct capture_msg_header) == 8,
    "capture_msg_header must be exactly 8 bytes (RCE wire format)");
_Static_assert(sizeof(struct capture_phy_stream_open_req) == 16,
    "capture_phy_stream_open_req must be exactly 16 bytes (RCE wire format)");
_Static_assert(sizeof(struct capture_phy_stream_open_resp) == 8,
    "capture_phy_stream_open_resp must be exactly 8 bytes (RCE wire format)");
_Static_assert(offsetof(struct capture_msg_header, msg_id) == 0,
    "capture_msg_header.msg_id must be at offset 0");
_Static_assert(offsetof(struct capture_msg_header, transaction) == 4,
    "capture_msg_header.transaction must be at offset 4");
_Static_assert(offsetof(struct capture_phy_stream_open_req, stream_id) == 0,
    "capture_phy_stream_open_req.stream_id must be at offset 0");
_Static_assert(offsetof(struct capture_phy_stream_open_req, csi_port) == 4,
    "capture_phy_stream_open_req.csi_port must be at offset 4");
_Static_assert(offsetof(struct capture_phy_stream_open_req, phy_type) == 8,
    "capture_phy_stream_open_req.phy_type must be at offset 8");
_Static_assert(CAPTURE_PHY_STREAM_OPEN_REQ == 0x36u,
    "CAPTURE_PHY_STREAM_OPEN_REQ opcode drift (L4T msg id)");
_Static_assert(CAPTURE_PHY_STREAM_OPEN_RESP == 0x37u,
    "CAPTURE_PHY_STREAM_OPEN_RESP opcode drift (L4T msg id)");
_Static_assert(CAMRTC_HSP_IRQ == 0x00u,
    "CAMRTC_HSP_IRQ opcode drift (L4T uses 0x00 for unidirectional IVC notify)");

/* CAPTURE_CSI_STREAM_SET_CONFIG_REQ wire-format pins. The brick +
 * CIL + error_config substructs are RCE wire ABI; struct sizes
 * (16 + 16 + 56 = 88 B body + 16 B header = 104 B request total)
 * are pinned here. Per L4T `l4t-camrtc-capture.h:1531/1551/1715`
 * and `l4t-camrtc-capture-messages.h:407`. */
_Static_assert(NVCSI_BRICK_NUM_LANES == 4u,
    "NVCSI_BRICK_NUM_LANES must be 4 (per-brick D-PHY lane count)");
_Static_assert(sizeof(struct nvcsi_brick_config) == 16,
    "nvcsi_brick_config must be exactly 16 bytes (RCE wire format)");
_Static_assert(sizeof(struct nvcsi_cil_config) == 16,
    "nvcsi_cil_config must be exactly 16 bytes (RCE wire format)");
_Static_assert(sizeof(struct vi_hsm_csimux_error_mask_config) == 8,
    "vi_hsm_csimux_error_mask_config must be exactly 8 bytes (RCE wire format)");
_Static_assert(sizeof(struct nvcsi_error_config) == 56,
    "nvcsi_error_config must be exactly 56 bytes (RCE wire format)");
_Static_assert(sizeof(struct capture_csi_stream_set_config_req) == 104,
    "capture_csi_stream_set_config_req must be exactly 104 bytes "
    "(16 header + 16 brick + 16 cil + 56 error)");
_Static_assert(sizeof(struct capture_csi_stream_set_config_resp) == 8,
    "capture_csi_stream_set_config_resp must be exactly 8 bytes (RCE wire format)");
_Static_assert(CAPTURE_CSI_STREAM_SET_CONFIG_REQ == 0x40u,
    "CAPTURE_CSI_STREAM_SET_CONFIG_REQ opcode drift (L4T msg id)");
_Static_assert(CAPTURE_CSI_STREAM_SET_CONFIG_RESP == 0x41u,
    "CAPTURE_CSI_STREAM_SET_CONFIG_RESP opcode drift (L4T msg id)");
_Static_assert(offsetof(struct capture_csi_stream_set_config_req, brick_config) == 16,
    "capture_csi_stream_set_config_req.brick_config must be at offset 16");
_Static_assert(offsetof(struct capture_csi_stream_set_config_req, cil_config) == 32,
    "capture_csi_stream_set_config_req.cil_config must be at offset 32");
_Static_assert(offsetof(struct capture_csi_stream_set_config_req, error_config) == 48,
    "capture_csi_stream_set_config_req.error_config must be at offset 48");

/* CAPTURE_CHANNEL_SETUP_REQ wire-format pins (PR2 of HW Task 4).
 * `capture_channel_config` is the request body — 272 B with the
 * field offsets shown below. csi_stream_config is 16 B,
 * syncpoint_info is 24 B, vi_gos_tables is 12*8 = 96 B.
 * Per L4T `l4t-camrtc-capture.h:369/37/383`. */
_Static_assert(sizeof(struct camrtc_csi_stream_config) == 16,
    "camrtc_csi_stream_config must be exactly 16 bytes (RCE wire format)");
_Static_assert(offsetof(struct camrtc_csi_stream_config, stream_id) == 0,
    "csi_stream_config.stream_id must be at offset 0");
_Static_assert(offsetof(struct camrtc_csi_stream_config, csi_port) == 4,
    "csi_stream_config.csi_port must be at offset 4");
_Static_assert(offsetof(struct camrtc_csi_stream_config, virtual_channel) == 8,
    "csi_stream_config.virtual_channel must be at offset 8");
_Static_assert(sizeof(struct camrtc_syncpoint_info) == 24,
    "camrtc_syncpoint_info must be exactly 24 bytes (RCE wire format)");
_Static_assert(offsetof(struct camrtc_syncpoint_info, id) == 0,
    "syncpoint_info.id must be at offset 0");
_Static_assert(offsetof(struct camrtc_syncpoint_info, threshold) == 4,
    "syncpoint_info.threshold must be at offset 4");
_Static_assert(offsetof(struct camrtc_syncpoint_info, gos_sid) == 8,
    "syncpoint_info.gos_sid must be at offset 8");
_Static_assert(offsetof(struct camrtc_syncpoint_info, gos_index) == 9,
    "syncpoint_info.gos_index must be at offset 9");
_Static_assert(offsetof(struct camrtc_syncpoint_info, gos_offset) == 10,
    "syncpoint_info.gos_offset must be at offset 10");
_Static_assert(offsetof(struct camrtc_syncpoint_info, shim_addr) == 16,
    "syncpoint_info.shim_addr must be at offset 16 (compiler-padded after pad_)");
_Static_assert(VI_NUM_GOS_TABLES == 12u,
    "VI_NUM_GOS_TABLES drift — capture_channel_config.vi_gos_tables array length");
_Static_assert(sizeof(struct camrtc_capture_channel_config) == 272,
    "camrtc_capture_channel_config must be exactly 272 bytes "
    "(16 hdr + 16 vi_masks + 16 csi + 24 ring/queue + 8 slvsec/gos_count "
    "+ 96 gos_tables + 72 syncpoints + 16 error + 8 stop)");
_Static_assert(sizeof(struct camrtc_capture_channel_setup_req) == 272,
    "camrtc_capture_channel_setup_req wraps channel_config (272 B)");
_Static_assert(sizeof(struct camrtc_capture_channel_setup_resp) == 16,
    "camrtc_capture_channel_setup_resp must be exactly 16 bytes (RCE wire format)");
_Static_assert(offsetof(struct camrtc_capture_channel_setup_resp, result) == 0,
    "channel_setup_resp.result must be at offset 0");
_Static_assert(offsetof(struct camrtc_capture_channel_setup_resp, channel_id) == 4,
    "channel_setup_resp.channel_id must be at offset 4");
_Static_assert(offsetof(struct camrtc_capture_channel_setup_resp, vi_channel_mask) == 8,
    "channel_setup_resp.vi_channel_mask must be at offset 8");
_Static_assert(offsetof(struct camrtc_capture_channel_config, vi_channel_mask) == 16,
    "vi_channel_mask must be at offset 16");
_Static_assert(offsetof(struct camrtc_capture_channel_config, csi_stream) == 32,
    "csi_stream must be at offset 32");
_Static_assert(offsetof(struct camrtc_capture_channel_config, requests) == 48,
    "requests must be at offset 48");
_Static_assert(offsetof(struct camrtc_capture_channel_config, queue_depth) == 64,
    "queue_depth must be at offset 64");
_Static_assert(offsetof(struct camrtc_capture_channel_config, num_vi_gos_tables) == 84,
    "num_vi_gos_tables must be at offset 84");
_Static_assert(offsetof(struct camrtc_capture_channel_config, vi_gos_tables) == 88,
    "vi_gos_tables must be at offset 88 (compiler-padded after num_vi_gos_tables)");
_Static_assert(offsetof(struct camrtc_capture_channel_config, progress_sp) == 184,
    "progress_sp must be at offset 184");
_Static_assert(offsetof(struct camrtc_capture_channel_config, error_mask_uncorrectable) == 256,
    "error_mask_uncorrectable must be at offset 256");
_Static_assert(offsetof(struct camrtc_capture_channel_config, stop_on_error_notify_bits) == 264,
    "stop_on_error_notify_bits must be at offset 264");
_Static_assert(CAPTURE_CHANNEL_SETUP_REQ == 0x1Eu,
    "CAPTURE_CHANNEL_SETUP_REQ opcode drift (L4T msg id)");
_Static_assert(CAPTURE_CHANNEL_SETUP_RESP == 0x11u,
    "CAPTURE_CHANNEL_SETUP_RESP opcode drift (L4T msg id)");
_Static_assert(CAPTURE_CHANNEL_RESET_REQ == 0x12u
               && CAPTURE_CHANNEL_RESET_RESP == 0x13u
               && CAPTURE_RESET_BARRIER_IND == 0x03u
               && CAPTURE_CHANNEL_RESET_FLAG_IMMEDIATE == 0x01u,
    "channel reset opcode or flag drift (L4T msg ids)");
_Static_assert(sizeof(struct camrtc_capture_channel_reset_req) == 8
               && sizeof(struct camrtc_capture_channel_reset_resp) == 8,
    "channel reset bodies are 8 bytes in L4T");
_Static_assert(VI_UNIT_VI == 0u,
    "VI_UNIT_VI drift — Orin Nano has VI0 only");
_Static_assert(SLVSEC_STREAM_DISABLED == 0xFFu,
    "SLVSEC_STREAM_DISABLED drift — sentinel for non-SLVSEC sensors");
_Static_assert(CAPTURE_CHANNEL_FLAG_VIDEO == 0x0001u,
    "CAPTURE_CHANNEL_FLAG_VIDEO drift");
_Static_assert(CAPTURE_CHANNEL_FLAG_RAW == 0x0002u,
    "CAPTURE_CHANNEL_FLAG_RAW drift");
_Static_assert(CAPTURE_CHANNEL_FLAG_EMBDATA == 0x0040u,
    "CAPTURE_CHANNEL_FLAG_EMBDATA drift — IMX219 first-light needs this set");
_Static_assert(CAPTURE_CHANNEL_FLAG_CSI == 0x10000u,
    "CAPTURE_CHANNEL_FLAG_CSI drift");
_Static_assert(VI_ATOMP_SURFACE_MAIN == 0u,
    "VI_ATOMP_SURFACE_MAIN drift — pixel plane on surface 0");
_Static_assert(VI_ATOMP_SURFACE_EMBEDDED == 3u,
    "VI_ATOMP_SURFACE_EMBEDDED drift — sensor metadata on surface 3");

/* CAPTURE_REQUEST_REQ + CAPTURE_STATUS_IND wire-format pins
 * (PR4 of HW Task 4). Both message bodies are 8 B (just buffer_index
 * + pad). Per L4T `l4t-camrtc-capture-messages.h:905` and 918. */
_Static_assert(sizeof(struct camrtc_capture_request_req) == 8,
    "camrtc_capture_request_req must be exactly 8 bytes (RCE wire format)");
_Static_assert(offsetof(struct camrtc_capture_request_req, buffer_index) == 0,
    "capture_request_req.buffer_index must be at offset 0");
_Static_assert(sizeof(struct camrtc_capture_status_ind) == 8,
    "camrtc_capture_status_ind must be exactly 8 bytes (RCE wire format)");
_Static_assert(offsetof(struct camrtc_capture_status_ind, buffer_index) == 0,
    "capture_status_ind.buffer_index must be at offset 0");
_Static_assert(CAPTURE_REQUEST_REQ == 0x01u,
    "CAPTURE_REQUEST_REQ opcode drift (L4T msg id)");
_Static_assert(CAPTURE_STATUS_IND == 0x02u,
    "CAPTURE_STATUS_IND opcode drift (L4T msg id)");
_Static_assert(CAPTURE_FLAG_STATUS_REPORT_ENABLE == 0x1u,
    "CAPTURE_FLAG_STATUS_REPORT_ENABLE drift (per-descriptor flag)");
_Static_assert(CAPTURE_FLAG_ERROR_REPORT_ENABLE == 0x2u,
    "CAPTURE_FLAG_ERROR_REPORT_ENABLE drift (per-descriptor flag)");

/* `capture_descriptor` leading-fields prefix. The full struct is
 * ~448 B (with vi_channel_config + atomp surfaces + capture_status);
 * SLM-OS only ports the 12-byte prefix RCE reads first. The
 * offsets below match `l4t-camrtc-capture.h:1294` and a future
 * struct reorder upstream will fail this assert before it
 * silently writes the wrong fields in `csidiag`. */
_Static_assert(sizeof(struct camrtc_capture_descriptor_header) == 12,
    "camrtc_capture_descriptor_header must be exactly 12 bytes "
    "(sequence:4 + capture_flags:4 + frame_start:2 + frame_completion:2)");
_Static_assert(offsetof(struct camrtc_capture_descriptor_header, sequence) == 0,
    "capture_descriptor.sequence must be at offset 0");
_Static_assert(offsetof(struct camrtc_capture_descriptor_header, capture_flags) == 4,
    "capture_descriptor.capture_flags must be at offset 4");
_Static_assert(offsetof(struct camrtc_capture_descriptor_header, frame_start_timeout) == 8,
    "capture_descriptor.frame_start_timeout must be at offset 8");
_Static_assert(offsetof(struct camrtc_capture_descriptor_header, frame_completion_timeout) == 10,
    "capture_descriptor.frame_completion_timeout must be at offset 10");

/* `struct camrtc_vi_channel_config` — full 160-byte VI register-
 * programming substruct. Pinned per `l4t-camrtc-capture.h:538`.
 * The assertions cover top-level field offsets plus every
 * substruct's internal layout so a future upstream reorder can't
 * silently shift one field into the wrong VI register slot. */
_Static_assert(VI_NUM_ATOMP_SURFACES == 4u,
    "VI_NUM_ATOMP_SURFACES drift — atomp surface array length (T194/T234)");
_Static_assert(sizeof(struct camrtc_vi_channel_config) == 160,
    "camrtc_vi_channel_config must be exactly 160 bytes (RCE wire format)");
_Static_assert(_Alignof(struct camrtc_vi_channel_config) == 8,
    "camrtc_vi_channel_config alignment must be 8 (CAPTURE_IVC_ALIGN)");

/* Substruct sizes — pin each anonymous nested block. The
 * `sizeof(((T *)0)->m)` idiom works at compile time on
 * anonymous-typed members so we don't need named struct tags. */
_Static_assert(sizeof(((struct camrtc_vi_channel_config *)0)->match) == 16,
    "vi_channel_config.match must be exactly 16 bytes");
_Static_assert(sizeof(((struct camrtc_vi_channel_config *)0)->frame) == 20,
    "vi_channel_config.frame must be exactly 20 bytes");
_Static_assert(sizeof(((struct camrtc_vi_channel_config *)0)->pixfmt) == 28,
    "vi_channel_config.pixfmt must be exactly 28 bytes (4 B header + 24 B pdaf)");
_Static_assert(sizeof(((struct camrtc_vi_channel_config *)0)->pixfmt.pdaf) == 24,
    "vi_channel_config.pixfmt.pdaf must be exactly 24 bytes");
_Static_assert(sizeof(((struct camrtc_vi_channel_config *)0)->dpcm) == 24,
    "vi_channel_config.dpcm must be exactly 24 bytes");
_Static_assert(sizeof(((struct camrtc_vi_channel_config *)0)->atomp) == 52,
    "vi_channel_config.atomp must be exactly 52 bytes (4 surfaces + 4 strides + chunk_stride)");
_Static_assert(sizeof(((struct camrtc_vi_channel_config *)0)->atomp.surface[0]) == 8,
    "vi_channel_config.atomp.surface[i] must be exactly 8 bytes (offset:4 + offset_hi:4)");
_Static_assert(sizeof(((struct camrtc_vi_channel_config *)0)->pad__) == 4,
    "vi_channel_config.pad__[2] must be exactly 4 bytes");

/* Top-level field offsets. */
_Static_assert(offsetof(struct camrtc_vi_channel_config, match) == 4,
    "vi_channel_config.match must be at offset 4 (after 4 B bitfield container)");
_Static_assert(offsetof(struct camrtc_vi_channel_config, dol_header_sel) == 20,
    "vi_channel_config.dol_header_sel must be at offset 20");
_Static_assert(offsetof(struct camrtc_vi_channel_config, dt_override) == 21,
    "vi_channel_config.dt_override must be at offset 21");
_Static_assert(offsetof(struct camrtc_vi_channel_config, dpcm_mode) == 22,
    "vi_channel_config.dpcm_mode must be at offset 22");
_Static_assert(offsetof(struct camrtc_vi_channel_config, pad_dol_dt_dpcm__) == 23,
    "vi_channel_config.pad_dol_dt_dpcm__ must be at offset 23");
_Static_assert(offsetof(struct camrtc_vi_channel_config, frame) == 24,
    "vi_channel_config.frame must be at offset 24");
_Static_assert(offsetof(struct camrtc_vi_channel_config, flush) == 44,
    "vi_channel_config.flush must be at offset 44");
_Static_assert(offsetof(struct camrtc_vi_channel_config, flush_first) == 46,
    "vi_channel_config.flush_first must be at offset 46");
_Static_assert(offsetof(struct camrtc_vi_channel_config, line_timer) == 48,
    "vi_channel_config.line_timer must be at offset 48");
_Static_assert(offsetof(struct camrtc_vi_channel_config, line_timer_first) == 50,
    "vi_channel_config.line_timer_first must be at offset 50");
_Static_assert(offsetof(struct camrtc_vi_channel_config, pixfmt) == 52,
    "vi_channel_config.pixfmt must be at offset 52");
_Static_assert(offsetof(struct camrtc_vi_channel_config, dpcm) == 80,
    "vi_channel_config.dpcm must be at offset 80");
_Static_assert(offsetof(struct camrtc_vi_channel_config, atomp) == 104,
    "vi_channel_config.atomp must be at offset 104");
_Static_assert(offsetof(struct camrtc_vi_channel_config, pad__) == 156,
    "vi_channel_config.pad__ must be at offset 156");

/* match substruct (16 bytes @ offset 4). */
_Static_assert(offsetof(struct camrtc_vi_channel_config, match.datatype) == 4,
    "vi_channel_config.match.datatype @ 4");
_Static_assert(offsetof(struct camrtc_vi_channel_config, match.datatype_mask) == 5,
    "vi_channel_config.match.datatype_mask @ 5");
_Static_assert(offsetof(struct camrtc_vi_channel_config, match.stream) == 6,
    "vi_channel_config.match.stream @ 6");
_Static_assert(offsetof(struct camrtc_vi_channel_config, match.stream_mask) == 7,
    "vi_channel_config.match.stream_mask @ 7");
_Static_assert(offsetof(struct camrtc_vi_channel_config, match.vc) == 8,
    "vi_channel_config.match.vc @ 8");
_Static_assert(offsetof(struct camrtc_vi_channel_config, match.vc_mask) == 10,
    "vi_channel_config.match.vc_mask @ 10");
_Static_assert(offsetof(struct camrtc_vi_channel_config, match.frameid) == 12,
    "vi_channel_config.match.frameid @ 12");
_Static_assert(offsetof(struct camrtc_vi_channel_config, match.frameid_mask) == 14,
    "vi_channel_config.match.frameid_mask @ 14");
_Static_assert(offsetof(struct camrtc_vi_channel_config, match.dol) == 16,
    "vi_channel_config.match.dol @ 16");
_Static_assert(offsetof(struct camrtc_vi_channel_config, match.dol_mask) == 18,
    "vi_channel_config.match.dol_mask @ 18");

/* frame substruct (20 bytes @ offset 24). */
_Static_assert(offsetof(struct camrtc_vi_channel_config, frame.frame_x) == 24,
    "vi_channel_config.frame.frame_x @ 24");
_Static_assert(offsetof(struct camrtc_vi_channel_config, frame.frame_y) == 26,
    "vi_channel_config.frame.frame_y @ 26");
_Static_assert(offsetof(struct camrtc_vi_channel_config, frame.embed_x) == 28,
    "vi_channel_config.frame.embed_x @ 28");
_Static_assert(offsetof(struct camrtc_vi_channel_config, frame.embed_y) == 32,
    "vi_channel_config.frame.embed_y @ 32");
_Static_assert(offsetof(struct camrtc_vi_channel_config, frame.skip.x) == 36,
    "vi_channel_config.frame.skip.x @ 36");
_Static_assert(offsetof(struct camrtc_vi_channel_config, frame.skip.y) == 38,
    "vi_channel_config.frame.skip.y @ 38");
_Static_assert(offsetof(struct camrtc_vi_channel_config, frame.crop.x) == 40,
    "vi_channel_config.frame.crop.x @ 40");
_Static_assert(offsetof(struct camrtc_vi_channel_config, frame.crop.y) == 42,
    "vi_channel_config.frame.crop.y @ 42");

/* pixfmt substruct (28 bytes @ offset 52) — 4 B header + 24 B pdaf. */
_Static_assert(offsetof(struct camrtc_vi_channel_config, pixfmt.format) == 52,
    "vi_channel_config.pixfmt.format @ 52");
_Static_assert(offsetof(struct camrtc_vi_channel_config, pixfmt.pad0_en) == 54,
    "vi_channel_config.pixfmt.pad0_en @ 54");
_Static_assert(offsetof(struct camrtc_vi_channel_config, pixfmt.pad__) == 55,
    "vi_channel_config.pixfmt.pad__ @ 55");
_Static_assert(offsetof(struct camrtc_vi_channel_config, pixfmt.pdaf.crop_left) == 56,
    "vi_channel_config.pixfmt.pdaf.crop_left @ 56");
_Static_assert(offsetof(struct camrtc_vi_channel_config, pixfmt.pdaf.crop_right) == 58,
    "vi_channel_config.pixfmt.pdaf.crop_right @ 58");
_Static_assert(offsetof(struct camrtc_vi_channel_config, pixfmt.pdaf.crop_top) == 60,
    "vi_channel_config.pixfmt.pdaf.crop_top @ 60");
_Static_assert(offsetof(struct camrtc_vi_channel_config, pixfmt.pdaf.crop_bottom) == 62,
    "vi_channel_config.pixfmt.pdaf.crop_bottom @ 62");
_Static_assert(offsetof(struct camrtc_vi_channel_config, pixfmt.pdaf.replace_crop_left) == 64,
    "vi_channel_config.pixfmt.pdaf.replace_crop_left @ 64");
_Static_assert(offsetof(struct camrtc_vi_channel_config, pixfmt.pdaf.replace_crop_right) == 66,
    "vi_channel_config.pixfmt.pdaf.replace_crop_right @ 66");
_Static_assert(offsetof(struct camrtc_vi_channel_config, pixfmt.pdaf.replace_crop_top) == 68,
    "vi_channel_config.pixfmt.pdaf.replace_crop_top @ 68");
_Static_assert(offsetof(struct camrtc_vi_channel_config, pixfmt.pdaf.replace_crop_bottom) == 70,
    "vi_channel_config.pixfmt.pdaf.replace_crop_bottom @ 70");
_Static_assert(offsetof(struct camrtc_vi_channel_config, pixfmt.pdaf.last_pixel_x) == 72,
    "vi_channel_config.pixfmt.pdaf.last_pixel_x @ 72");
_Static_assert(offsetof(struct camrtc_vi_channel_config, pixfmt.pdaf.last_pixel_y) == 74,
    "vi_channel_config.pixfmt.pdaf.last_pixel_y @ 74");
_Static_assert(offsetof(struct camrtc_vi_channel_config, pixfmt.pdaf.replace_value) == 76,
    "vi_channel_config.pixfmt.pdaf.replace_value @ 76");
_Static_assert(offsetof(struct camrtc_vi_channel_config, pixfmt.pdaf.format) == 78,
    "vi_channel_config.pixfmt.pdaf.format @ 78");
_Static_assert(offsetof(struct camrtc_vi_channel_config, pixfmt.pdaf.pad_pdaf__) == 79,
    "vi_channel_config.pixfmt.pdaf.pad_pdaf__ @ 79");

/* dpcm substruct (24 bytes @ offset 80). */
_Static_assert(offsetof(struct camrtc_vi_channel_config, dpcm.strip_width) == 80,
    "vi_channel_config.dpcm.strip_width @ 80");
_Static_assert(offsetof(struct camrtc_vi_channel_config, dpcm.strip_overfetch) == 82,
    "vi_channel_config.dpcm.strip_overfetch @ 82");
_Static_assert(offsetof(struct camrtc_vi_channel_config, dpcm.chunk_first) == 84,
    "vi_channel_config.dpcm.chunk_first @ 84");
_Static_assert(offsetof(struct camrtc_vi_channel_config, dpcm.chunk_body) == 86,
    "vi_channel_config.dpcm.chunk_body @ 86");
_Static_assert(offsetof(struct camrtc_vi_channel_config, dpcm.chunk_body_count) == 88,
    "vi_channel_config.dpcm.chunk_body_count @ 88");
_Static_assert(offsetof(struct camrtc_vi_channel_config, dpcm.chunk_penultimate) == 90,
    "vi_channel_config.dpcm.chunk_penultimate @ 90");
_Static_assert(offsetof(struct camrtc_vi_channel_config, dpcm.chunk_last) == 92,
    "vi_channel_config.dpcm.chunk_last @ 92");
_Static_assert(offsetof(struct camrtc_vi_channel_config, dpcm.pad__) == 94,
    "vi_channel_config.dpcm.pad__ @ 94");
_Static_assert(offsetof(struct camrtc_vi_channel_config, dpcm.clamp_high) == 96,
    "vi_channel_config.dpcm.clamp_high @ 96");
_Static_assert(offsetof(struct camrtc_vi_channel_config, dpcm.clamp_low) == 100,
    "vi_channel_config.dpcm.clamp_low @ 100");

/* atomp substruct (52 bytes @ offset 104) — 4×8 surfaces + 4×4 strides + 4 chunk_stride. */
_Static_assert(offsetof(struct camrtc_vi_channel_config, atomp.surface[0].offset) == 104,
    "vi_channel_config.atomp.surface[0].offset @ 104");
_Static_assert(offsetof(struct camrtc_vi_channel_config, atomp.surface[0].offset_hi) == 108,
    "vi_channel_config.atomp.surface[0].offset_hi @ 108");
_Static_assert(offsetof(struct camrtc_vi_channel_config, atomp.surface[3].offset_hi) == 132,
    "vi_channel_config.atomp.surface[3].offset_hi @ 132 (last surface slot)");
_Static_assert(offsetof(struct camrtc_vi_channel_config, atomp.surface_stride[0]) == 136,
    "vi_channel_config.atomp.surface_stride[0] @ 136");
_Static_assert(offsetof(struct camrtc_vi_channel_config, atomp.surface_stride[3]) == 148,
    "vi_channel_config.atomp.surface_stride[3] @ 148");
_Static_assert(offsetof(struct camrtc_vi_channel_config, atomp.dpcm_chunk_stride) == 152,
    "vi_channel_config.atomp.dpcm_chunk_stride @ 152");

/* `struct camrtc_nvcsi_error_status` — 16 bytes embedded in
 * capture_status. Pin sizeof + every field offset. */
_Static_assert(sizeof(struct camrtc_nvcsi_error_status) == 16,
    "camrtc_nvcsi_error_status must be exactly 16 bytes (RCE wire format)");
_Static_assert(offsetof(struct camrtc_nvcsi_error_status, nvcsi_stream_bits) == 0,
    "nvcsi_error_status.nvcsi_stream_bits @ 0");
_Static_assert(offsetof(struct camrtc_nvcsi_error_status, nvcsi_virtual_channel_bits) == 4,
    "nvcsi_error_status.nvcsi_virtual_channel_bits @ 4");
_Static_assert(offsetof(struct camrtc_nvcsi_error_status, cil_a_error_bits) == 8,
    "nvcsi_error_status.cil_a_error_bits @ 8");
_Static_assert(offsetof(struct camrtc_nvcsi_error_status, cil_b_error_bits) == 12,
    "nvcsi_error_status.cil_b_error_bits @ 12");

/* `struct camrtc_memoryinfo_surface` — 16 bytes per L4T
 * `l4t-camrtc-capture.h:1266`. Per-surface IOVA + size pair
 * carried in the memoryinfo ring (slot stride 128 B = 4 surfaces
 * × 16 B + engine_status (16 B) + reserved (48 B)). RCE reads
 * `base_address` here for the actual atom-packer destination —
 * NOT from `vi_channel_config.atomp.surface[i].offset` which is
 * unused by VI5. */
_Static_assert(sizeof(struct camrtc_memoryinfo_surface) == 16,
    "camrtc_memoryinfo_surface must be exactly 16 bytes (RCE wire format)");
_Static_assert(offsetof(struct camrtc_memoryinfo_surface, base_address) == 0,
    "memoryinfo_surface.base_address @ 0");
_Static_assert(offsetof(struct camrtc_memoryinfo_surface, size) == 8,
    "memoryinfo_surface.size @ 8");

/* `struct camrtc_capture_descriptor_memoryinfo` — 128 bytes per
 * L4T `l4t-camrtc-capture.h:1281`. Slot stride in the memoryinfo
 * ring; lock-step with the request_ring slot. Must equal
 * `CAMRTC_VI_REQ_MEMINFO_SIZE` (128) — the meminfo carveout
 * geometry computed in camrtc.c. */
_Static_assert(sizeof(struct camrtc_capture_descriptor_memoryinfo) == 128,
    "camrtc_capture_descriptor_memoryinfo must be exactly 128 bytes");
_Static_assert(offsetof(struct camrtc_capture_descriptor_memoryinfo, surface[0]) == 0,
    "memoryinfo.surface[0] @ 0");
_Static_assert(offsetof(struct camrtc_capture_descriptor_memoryinfo, surface[3]) == 48,
    "memoryinfo.surface[3] @ 48 (last surface slot)");
_Static_assert(offsetof(struct camrtc_capture_descriptor_memoryinfo,
                        engine_status_surface_base_address) == 64,
    "memoryinfo.engine_status_surface_base_address @ 64");
_Static_assert(offsetof(struct camrtc_capture_descriptor_memoryinfo,
                        engine_status_surface_size) == 72,
    "memoryinfo.engine_status_surface_size @ 72");
_Static_assert(offsetof(struct camrtc_capture_descriptor_memoryinfo,
                        reserved32) == 80,
    "memoryinfo.reserved32 @ 80 (12 × u32 = 48 B tail)");
/* Cross-check: meminfo struct size must equal the carveout's
 * per-slot stride. If a future PR grows meminfo or shrinks the
 * slot, this assert breaks the build. */
#if defined(PLATFORM_JETSON_ORIN_NANO)
_Static_assert(sizeof(struct camrtc_capture_descriptor_memoryinfo) == 128,
    "camrtc_capture_descriptor_memoryinfo size must equal CAMRTC_VI_REQ_MEMINFO_SIZE");
#endif

/* `struct camrtc_capture_status` — 56 bytes per L4T
 * `l4t-camrtc-capture.h:815`. RCE writes this into the descriptor
 * after every capture; csidiag reads it to decode the per-frame
 * outcome. Pin sizeof + every field offset. */
_Static_assert(sizeof(struct camrtc_capture_status) == 56,
    "camrtc_capture_status must be exactly 56 bytes (RCE wire format)");
_Static_assert(_Alignof(struct camrtc_capture_status) == 8,
    "camrtc_capture_status alignment must be 8 (CAPTURE_IVC_ALIGN)");
_Static_assert(offsetof(struct camrtc_capture_status, src_stream) == 0,
    "capture_status.src_stream @ 0");
_Static_assert(offsetof(struct camrtc_capture_status, virtual_channel) == 1,
    "capture_status.virtual_channel @ 1");
_Static_assert(offsetof(struct camrtc_capture_status, frame_id) == 2,
    "capture_status.frame_id @ 2");
_Static_assert(offsetof(struct camrtc_capture_status, status) == 4,
    "capture_status.status @ 4");
_Static_assert(offsetof(struct camrtc_capture_status, sof_timestamp) == 8,
    "capture_status.sof_timestamp @ 8");
_Static_assert(offsetof(struct camrtc_capture_status, eof_timestamp) == 16,
    "capture_status.eof_timestamp @ 16");
_Static_assert(offsetof(struct camrtc_capture_status, err_data) == 24,
    "capture_status.err_data @ 24");
_Static_assert(offsetof(struct camrtc_capture_status, flags) == 28,
    "capture_status.flags @ 28");
_Static_assert(offsetof(struct camrtc_capture_status, notify_bits) == 32,
    "capture_status.notify_bits @ 32");
_Static_assert(offsetof(struct camrtc_capture_status, nvcsi_err_status) == 40,
    "capture_status.nvcsi_err_status @ 40");

/* CAPTURE_STATUS_* code drift pins — RCE-side enum values that
 * csidiag's status decoder branches on. Numeric values verified
 * against L4T `l4t-camrtc-capture.h:833-932` and observed in
 * jetson-nano-1 hardware iteration (FALCON_ERROR=14 +
 * FRAME_START_TIMEOUT notify bit on a sensor that needs full
 * register-bank init). */
_Static_assert(CAPTURE_STATUS_UNKNOWN == 0u,
    "CAPTURE_STATUS_UNKNOWN drift");
_Static_assert(CAPTURE_STATUS_SUCCESS == 1u,
    "CAPTURE_STATUS_SUCCESS drift (RCE returns 1 on capture OK)");
_Static_assert(CAPTURE_STATUS_ATOMP_FRAME_TOSSED == 10u,
    "ATOMP_FRAME_TOSSED drift (memory back-pressure path)");
_Static_assert(CAPTURE_STATUS_FALCON_ERROR == 14u,
    "FALCON_ERROR drift (VI Falcon scheduler error — common first-light blocker)");
_Static_assert(CAPTURE_STATUS_CHANSEL_NOMATCH == 15u,
    "CHANSEL_NOMATCH drift (no VI channel selector matched the incoming frame)");
_Static_assert(CAPTURE_STATUS_NOTIFY_BIT_FRAME_START_TIMEOUT == (1ULL << 25),
    "FRAME_START_TIMEOUT notify bit drift");
_Static_assert(CAPTURE_STATUS_NOTIFY_BIT_FRAME_COMPLETION_TIMEOUT == (1ULL << 26),
    "FRAME_COMPLETION_TIMEOUT notify bit drift");

/* Descriptor offsets used by csidiag — header is at offset 0,
 * ch_cfg (vi_channel_config) at 64, status (capture_status) at
 * 272. Pin both so a future descriptor refactor can't silently
 * shift the byte windows csidiag overlays. */
_Static_assert(CAMRTC_DESC_CH_CFG_OFFSET == 64u,
    "CAMRTC_DESC_CH_CFG_OFFSET drift — vi_channel_config in descriptor");
_Static_assert(CAMRTC_DESC_STATUS_OFFSET == 272u,
    "CAMRTC_DESC_STATUS_OFFSET drift — capture_status in descriptor");
/* Sanity: status block must fit between its offset and the
 * descriptor's pad32__ tail (offset 328 by L4T layout). */
_Static_assert(CAMRTC_DESC_STATUS_OFFSET + sizeof(struct camrtc_capture_status)
               == 328u,
    "capture_status must end at offset 328 (start of pad32__ tail)");

/* =============================================================================
 * Tegra234 camera-subsystem MMIO bases — Phase 0 verified
 *
 * Compile-time pins for the constants in kernel/include/platform.h that
 * gate the camera path. Each was probed live on jetson-nano-1 during
 * the #396 Phase 0 recon (2026-04-25); changing any of these without
 * a fresh recon would silently break the future driver. Constants are
 * Jetson-only in platform.h, so the assertions are gated to match.
 *
 * The vmm.c camera-MMIO mapping block iterates this same set; if a
 * future patch reorders or renames the constants, the build breaks
 * here before the wrong block is mapped on hardware.
 * ========================================================================== */
#if defined(PLATFORM_JETSON_ORIN_NANO)
_Static_assert(TEGRA234_NVCSI_BASE   == 0x15A00000UL,
    "TEGRA234_NVCSI_BASE drift (Phase 0 verified address; CSI-2 receiver)");
_Static_assert(TEGRA234_RCE_HSP_BASE == 0x0B950000UL,
    "TEGRA234_RCE_HSP_BASE drift (Camera-RTCPU HSP — distinct from BPMP HSP at 0x03C00000)");
_Static_assert(TEGRA234_RCE_PM_BASE  == 0x0B9F0000UL,
    "TEGRA234_RCE_PM_BASE drift (R5_CTRL + PWR_STATUS state probes)");
_Static_assert(TEGRA234_RCE_BASE     == 0x0BC00000UL,
    "TEGRA234_RCE_BASE drift (RCE main MMIO — Falcon EVP, AST)");
_Static_assert(TEGRA234_CAM_I2C_BASE == 0x03180000UL,
    "TEGRA234_CAM_I2C_BASE drift (I2C3 (DT alias i2c2) = cam_i2c — both J17 and J20 share via i2c-mux-gpio)");

/* GPIO controller bases (data-window addresses, not the security
 * window — the security window is TF-A-owned and reads return
 * 0xFFFFFFFF from the CBB firewall). Discovered during Hardware
 * Task 2: the MAIN security window at 0x02200000 is unmapped at
 * EL2; the data window at 0x02210000 is what the per-pin offsets
 * below are added to. */
_Static_assert(TEGRA234_GPIO_MAIN_BASE == 0x02210000UL,
    "TEGRA234_GPIO_MAIN_BASE drift (data window — security window 0x02200000 returns 0xFFFFFFFF)");
_Static_assert(TEGRA234_GPIO_AON_BASE  == 0x0C2F1000UL,
    "TEGRA234_GPIO_AON_BASE drift (data window — security window 0x0C2F0000 returns 0xFFFFFFFF)");

/* Pinmux base addresses + per-pad offsets. Tegra234 reshuffled the
 * pad offsets vs. Tegra194 — PH.06 moved from 0x4020 (T194) to 0x4008
 * (T234) and PH.03 from 0x4038 to 0x4020. Reading the wrong offset
 * leaves the pad routed to its default SFIO peripheral and the
 * GPIO-controller writes are silently ignored (the IMX219 reset line
 * stays LOW even though OUTPUT_VALUE reads back as 1). Reference:
 * `~/slmos-ref/linux/linux-pinctrl-tegra234.c` `tegra234_pingroups[]`. */
_Static_assert(TEGRA234_PINMUX_MAIN_BASE   == 0x02430000UL,
    "TEGRA234_PINMUX_MAIN_BASE drift");
_Static_assert(TEGRA234_PINMUX_AON_BASE    == 0x0C300000UL,
    "TEGRA234_PINMUX_AON_BASE drift");
_Static_assert(TEGRA234_PINMUX_CAM_RESET_OFF == 0x4008u,
    "TEGRA234_PINMUX_CAM_RESET_OFF drift (T234 PH.06 moved from T194's 0x4020)");
_Static_assert(TEGRA234_PINMUX_CAM_PWR_OFF == 0x4020u,
    "TEGRA234_PINMUX_CAM_PWR_OFF drift (T234 PH.03 moved from T194's 0x4038)");
_Static_assert(TEGRA234_PINMUX_CAM_MUX_OFF == 0x2038u,
    "TEGRA234_PINMUX_CAM_MUX_OFF drift (T234 PCC.03; same as T194)");

/* IMX219 carrier strapping: i2c-mux-gpio channel-0 selects connector A
 * (the J17 socket on the Orin Nano dev kit, where the IMX219 ribbon
 * plugs in by default). The L4T overlay
 * `tegra234-p3767-camera-p3768-imx219-A.dtbo` enables `imx219_a@10`
 * under `i2c@0` of the mux. Channel-0 corresponds to PCC.3 GPIO LOW
 * because i2c-mux-gpio drives the selector to `chan->chan_id`. */
_Static_assert(IMX219_I2C_ADDR == 0x10u,
    "IMX219_I2C_ADDR drift (carrier straps SADDR LOW → 7-bit address 0x10)");
_Static_assert(IMX219_REG_CHIP_ID_HI == 0x0000u,
    "IMX219_REG_CHIP_ID_HI drift (per Sony IMX219 datasheet)");
_Static_assert(IMX219_REG_CHIP_ID_LO == 0x0001u,
    "IMX219_REG_CHIP_ID_LO drift (per Sony IMX219 datasheet)");
_Static_assert(IMX219_CHIP_ID == 0x0219u,
    "IMX219_CHIP_ID drift (per Sony IMX219 datasheet)");
#endif
