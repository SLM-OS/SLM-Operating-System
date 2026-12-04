/*
 * test_ga10b_bringup.c — regression tests for the GA10B nvgpu-style
 * bringup (kernel/gpu/nvidia/ga10b_bringup.c).
 *
 * Four surfaces exercised without real hardware:
 *
 *   1. Firmware accessor — `ga10b_firmware_get` returns 0/size for
 *      every enum kind when the firmware is "embedded" (we stand in
 *      small synthetic blobs via matching `ga10b_fw_*_start/_end`
 *      symbols) and -1 for out-of-range kinds.
 *
 *   2. Prepare guards — prepare() bails cleanly when gsp_platform is
 *      NULL, and when the firmware blob size is zero. Neither should
 *      crash or leave b in a partially-initialized state.
 *
 *   3. Phase-ordering state machine — phases 2–7 each refuse to run
 *      from the wrong state and set last_error_phase. Exercises the
 *      top-level ga10b_bringup_run too: in the host test we don't
 *      have Falcon hardware so we expect Phase 1 (ACR) to fail; the
 *      test verifies the state-machine behavior around that failure
 *      (state = FAILED, last_error_phase = 1, subsequent phase calls
 *      reject cleanly).
 *
 *   4. ACR sequence plumbing (mock-vtable) — walks the ACR loader
 *      through a happy-path mock. Asserts the driver issues the
 *      nvgpu-native sequence: engine reset assert→delay→deassert,
 *      IMEM PIO upload of the full ACR text at offset 0, DMEM PIO
 *      of data at offset 0 and manifest at (dmem_size - manifest),
 *      BCR_CTRL = 0x11, BOOT_VECTOR_{LO,HI} = 0, CPUCTL.STARTCPU,
 *      then halts when the mock flips MBOX0 = ACR_BOOT_OK + CPUCTL
 *      to HALTED.
 *
 * Wired into `make test-ga10b-bringup` for CI.
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../kernel/gpu/nvidia/falcon.h"
#include "../../kernel/gpu/nvidia/ga10b_bringup.h"
#include "../../kernel/gpu/nvidia/ga10b_channel_handoff.h"
#include "../../kernel/gpu/nvidia/ga10b_gmmu.h"
#include "../../kernel/gpu/nvidia/ga10b_gmmu_decode.h"
#include "../../kernel/gpu/nvidia/ga10b_handoff_reserve.h"
#include "../../kernel/gpu/nvidia/ga10b_qmd.h"
#include "../../kernel/gpu/nvidia/gsp.h"
#include "../../kernel/include/ga10b_qmd_selftest_reference.h"
#include "../../scripts/gpu-qmd-bits.h"

/* nvidia_vbios_platform_load is referenced by the shared gsp bringup
 * link set, but not by ga10b_bringup.c. Provide a stub so the test
 * binary links even if it pulls in sibling TUs. */
int nvidia_vbios_platform_load(const uint8_t **out_data, size_t *out_size)
{
    (void)out_data; (void)out_size;
    return -1;
}

/* uart_puts / uart_printf are called by ga10b_bringup.c for diagnostic
 * output. In SLM-OS these route to the UART; for the host test we
 * forward to stderr so test logs include what the driver logged.
 * (`host-tools/gsp-harness/uart.h` would give us this for free if
 * ga10b_bringup.c included `uart.h` relative — it includes the kernel
 * path explicitly, so we provide real functions here instead.) */
#include <stdarg.h>
void uart_puts(const char *s) { fputs(s, stderr); }
void uart_printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

/* ga10b_phys_in_dram lives in ga10b_gmmu.c, which isn't part of this
 * harness's link set. Test buffers are heap-allocated so a real
 * Jetson DRAM-range check (0x80000000..0x280000000, minus OP-TEE)
 * would reject every test phys. Stub it to always-true: callers
 * downstream are dump helpers that just memcpy/print the buffer,
 * and the harness controls every phys it passes them. */
bool ga10b_phys_in_dram(uint64_t phys, size_t bytes)
{
    (void)phys; (void)bytes;
    return true;
}

/* pmm_user_reserve_add / ga10b_gmmu_walk are called by
 * ga10b_handoff_reserve.c (#1029 reserve-all-kinds tests). Record
 * every reserve so tests can assert exactly which pages were pinned;
 * the walk stub is only reached for per-op shaders without a
 * published shader_phys, which the fixtures never plant. */
#define TEST_MAX_RESERVES 256
static struct { uint64_t phys, size; } g_reserves[TEST_MAX_RESERVES];
static size_t g_n_reserves;

int pmm_user_reserve_add(uint64_t phys, uint64_t size)
{
    if (size == 0 || g_n_reserves >= TEST_MAX_RESERVES) return -1;
    g_reserves[g_n_reserves].phys = phys;
    g_reserves[g_n_reserves].size = size;
    g_n_reserves++;
    return 0;
}

static unsigned g_gmmu_walk_calls;
int ga10b_gmmu_walk(uint64_t inst_block_phys, uint64_t gpu_va,
                    struct ga10b_gmmu_walk_result *result)
{
    (void)inst_block_phys; (void)gpu_va;
    g_gmmu_walk_calls++;
    memset(result, 0, sizeof(*result));
    result->status = GA10B_GMMU_WALK_BAD_INST;
    return -1;
}

/* Fake physical memory for the channel-VM reserve walk (#1029). A
 * test maps [g_fake_phys_base, +g_fake_phys_size) onto a host buffer;
 * every other phys reads 0, which decodes as invalid at every GMMU
 * level — so fixtures that plant handoffs with made-up inst-block
 * addresses simply get no VM reservation. */
static uint8_t *g_fake_phys_mem;
static uint64_t g_fake_phys_base, g_fake_phys_size;

uint64_t ga10b_test_phys_read64(uint64_t phys)
{
    if (g_fake_phys_mem == NULL || phys < g_fake_phys_base ||
        phys + 8 > g_fake_phys_base + g_fake_phys_size) {
        return 0;
    }
    uint64_t v;
    memcpy(&v, g_fake_phys_mem + (phys - g_fake_phys_base), sizeof(v));
    return v;
}

/* Symbols ga10b_bringup.c references that live in TUs outside this
 * harness's link set (kernel timer driver, ga10b_gmmu.c). The timer
 * pair is a real monotonic clock so timer_busy_wait_us-based polls
 * terminate; the GMMU entry points are dump/recovery helpers the
 * tests never drive, stubbed as no-op / failure. */
#include <time.h>
uint64_t timer_get_frequency(void) { return 1000000000ULL; }
uint64_t timer_get_count(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}
int ga10b_gmmu_force_ctx_reload(const struct ga10b_channel_handoff *h)
{
    (void)h;
    return -1;
}
void ga10b_gmmu_dump_chram_runlist(const struct ga10b_channel_handoff *h)
{
    (void)h;
}

static int failures;

#define REQUIRE(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        failures++; \
    } \
} while (0)

#define REQUIRE_EQ(a, b) do { \
    unsigned long _a = (unsigned long)(a); \
    unsigned long _b = (unsigned long)(b); \
    if (_a != _b) { \
        fprintf(stderr, "FAIL %s:%d: %s (=%lu) != %s (=%lu)\n", \
                __FILE__, __LINE__, #a, _a, #b, _b); \
        failures++; \
    } \
} while (0)

/* ----------------------------------------------------------------------
 * Synthetic firmware blobs
 *
 * ga10b_bringup.c expects pairs of labels `X_start` and `X_end` such
 * that `(X_end - X_start)` yields the blob size. The real build
 * achieves this via `.incbin` between two `.global` labels in
 * `nvidia_ga10b_firmware.S`. Tests replicate that shape with a file-
 * scope inline-asm block that reserves N bytes of .rodata between
 * two globals — the same mechanism, just using `.space`.
 *
 * We only need small blobs (the logic doesn't care about real sizes),
 * but the ACR phase test compares bytes post-upload, so the first few
 * blobs get full `.space` pre-initialized with 0x00.
 * ---------------------------------------------------------------------- */

#define TEST_BLOB_SIZE_ACR_TEXT        1024
#define TEST_BLOB_SIZE_ACR_DATA         512
#define TEST_BLOB_SIZE_ACR_MANIFEST    2048
#define TEST_BLOB_SIZE_FECS             272
#define TEST_BLOB_SIZE_FECS_SIG        2248
#define TEST_BLOB_SIZE_GPCCS            272
#define TEST_BLOB_SIZE_GPCCS_SIG       2248
#define TEST_BLOB_SIZE_PMU_IMAGE       4096
#define TEST_BLOB_SIZE_PMU_DESC          76
#define TEST_BLOB_SIZE_PMU_SIG         2248
#define TEST_BLOB_SIZE_NET_A            256
#define TEST_BLOB_SIZE_NET_B            256
#define TEST_BLOB_SIZE_NET_C            256
#define TEST_BLOB_SIZE_NET_D            256
#define TEST_BLOB_SIZE_SAFETY_TEXT      256
#define TEST_BLOB_SIZE_SAFETY_DATA      256
#define TEST_BLOB_SIZE_SAFETY_MANIFEST  256

/* Declare `_start[]` and `_end[]` in one asm stanza per blob so the
 * assembler emits them contiguously in .data. Use `.data` instead
 * of `.rodata` so the test can memcpy patterns into each blob at
 * runtime — .rodata would be mapped read-only. `.previous` restores
 * the section GCC was using (.text) so compile-generated debug info
 * labels land where they're expected. */
#define DECLARE_BLOB(sym, size)                                             \
    __asm__(                                                                 \
        ".pushsection .data\n"                                               \
        ".globl " #sym "_start\n"                                            \
        ".balign 4\n"                                                        \
        #sym "_start:\n"                                                     \
        ".space " #size ", 0\n"                                              \
        ".globl " #sym "_end\n"                                              \
        #sym "_end:\n"                                                       \
        ".popsection\n"                                                      \
    );                                                                       \
    extern uint8_t sym##_start[];                                            \
    extern uint8_t sym##_end[]

DECLARE_BLOB(ga10b_fw_acr_text,        1024);
DECLARE_BLOB(ga10b_fw_acr_data,        512);
DECLARE_BLOB(ga10b_fw_acr_manifest,    2048);
DECLARE_BLOB(ga10b_fw_fecs,            272);
DECLARE_BLOB(ga10b_fw_fecs_sig,        2248);
DECLARE_BLOB(ga10b_fw_gpccs,           272);
DECLARE_BLOB(ga10b_fw_gpccs_sig,       2248);
DECLARE_BLOB(ga10b_fw_pmu_image,       4096);
DECLARE_BLOB(ga10b_fw_pmu_desc,        76);
DECLARE_BLOB(ga10b_fw_pmu_sig,         2248);
DECLARE_BLOB(ga10b_fw_net_a,           256);
DECLARE_BLOB(ga10b_fw_net_b,           256);
DECLARE_BLOB(ga10b_fw_net_c,           256);
DECLARE_BLOB(ga10b_fw_net_d,           256);
DECLARE_BLOB(ga10b_fw_safety_text,     256);
DECLARE_BLOB(ga10b_fw_safety_data,     256);
DECLARE_BLOB(ga10b_fw_safety_manifest, 256);

/* Expected blob sizes for the accessor test. Must match the
 * DECLARE_BLOB counts above. */
static const size_t EXPECTED_SIZES[GA10B_FW_KIND_COUNT] = {
    [GA10B_FW_ACR_TEXT]        = TEST_BLOB_SIZE_ACR_TEXT,
    [GA10B_FW_ACR_DATA]        = TEST_BLOB_SIZE_ACR_DATA,
    [GA10B_FW_ACR_MANIFEST]    = TEST_BLOB_SIZE_ACR_MANIFEST,
    [GA10B_FW_FECS]            = TEST_BLOB_SIZE_FECS,
    [GA10B_FW_FECS_SIG]        = TEST_BLOB_SIZE_FECS_SIG,
    [GA10B_FW_GPCCS]           = TEST_BLOB_SIZE_GPCCS,
    [GA10B_FW_GPCCS_SIG]       = TEST_BLOB_SIZE_GPCCS_SIG,
    [GA10B_FW_PMU_IMAGE]       = TEST_BLOB_SIZE_PMU_IMAGE,
    [GA10B_FW_PMU_DESC]        = TEST_BLOB_SIZE_PMU_DESC,
    [GA10B_FW_PMU_SIG]         = TEST_BLOB_SIZE_PMU_SIG,
    [GA10B_FW_NET_A]           = TEST_BLOB_SIZE_NET_A,
    [GA10B_FW_NET_B]           = TEST_BLOB_SIZE_NET_B,
    [GA10B_FW_NET_C]           = TEST_BLOB_SIZE_NET_C,
    [GA10B_FW_NET_D]           = TEST_BLOB_SIZE_NET_D,
    [GA10B_FW_SAFETY_TEXT]     = TEST_BLOB_SIZE_SAFETY_TEXT,
    [GA10B_FW_SAFETY_DATA]     = TEST_BLOB_SIZE_SAFETY_DATA,
    [GA10B_FW_SAFETY_MANIFEST] = TEST_BLOB_SIZE_SAFETY_MANIFEST,
};

/* Host buffers used to verify byte-exact transport of the upload. */
static uint8_t g_acr_text_bytes[TEST_BLOB_SIZE_ACR_TEXT];
static uint8_t g_acr_data_bytes[TEST_BLOB_SIZE_ACR_DATA];
static uint8_t g_acr_manifest_bytes[TEST_BLOB_SIZE_ACR_MANIFEST];

/* ----------------------------------------------------------------------
 * Mock BAR0 + gsp_platform
 * ---------------------------------------------------------------------- */

#define MOCK_BAR0_SIZE (16u * 1024u * 1024u)
static uint32_t g_bar0[MOCK_BAR0_SIZE / 4];

/* Shadow GSP Falcon state — the mock treats these offsets specially. */
static struct {
    bool     reset_asserted;
    uint32_t reset_asserts;
    uint32_t reset_deasserts;
    uint32_t hwcfg2;            /* returned on read */
    uint32_t cpuctl;
    uint32_t startcpu_writes;
    uint32_t mbox0, mbox1;
    uint32_t br_retcode;
    uint32_t bcr_ctrl;
    /* Auto-increment PIO capture. */
    uint32_t imemc, imem_offs, imem_writes;
    uint32_t dmemc, dmem_offs, dmem_writes;
    /* Record the exact bytes uploaded so we can verify. */
    uint8_t  imem_buf[128 * 1024];
    uint8_t  dmem_buf[128 * 1024];
    /* Test-controlled behavior. */
    bool     startcpu_halts;    /* flip to true to simulate ACR BOOT_OK */
    uint32_t ack_mbox0_on_halt; /* value MBOX0 takes when CPU halts */
    uint32_t ack_retcode_on_halt;
} g_gsp;

/* GSP BAR0 base — absolute offset 0x110000. We pretend BAR0 starts at 0. */
#define GSP_BASE        0x00110000u
#define GSP_RISCV_BASE  (GSP_BASE + 0x1000u)

/* Register offsets (absolute). */
#define R_FLCN_MBOX0        (GSP_BASE + 0x040u)
#define R_FLCN_MBOX1        (GSP_BASE + 0x044u)
#define R_FLCN_CPUCTL       (GSP_BASE + 0x100u)
#define R_FLCN_HWCFG        (GSP_BASE + 0x108u)
#define R_FLCN_HWCFG2       (GSP_BASE + 0x0F4u)
#define R_FLCN_DMACTL       (GSP_BASE + 0x10cu)
#define R_FLCN_ENGINE       (GSP_BASE + 0x3c0u)
#define R_FLCN_IMEMC0       (GSP_BASE + 0x180u)
#define R_FLCN_IMEMT0       (GSP_BASE + 0x188u)
#define R_FLCN_IMEMD0       (GSP_BASE + 0x184u)
#define R_FLCN_DMEMC0       (GSP_BASE + 0x1c0u)
#define R_FLCN_DMEMD0       (GSP_BASE + 0x1c4u)

#define R_RISCV_BOOTVEC_LO  (GSP_RISCV_BASE + 0x380u)
#define R_RISCV_BOOTVEC_HI  (GSP_RISCV_BASE + 0x384u)
#define R_RISCV_CPUCTL      (GSP_RISCV_BASE + 0x388u)
#define R_RISCV_BR_RETCODE  (GSP_RISCV_BASE + 0x65cu)
#define R_RISCV_BCR_CTRL    (GSP_RISCV_BASE + 0x668u)

/* GR Falcon registers (absolute). These match the constants in
 * kernel/gpu/nvidia/ga10b_bringup.c; if those change, update here. */
#define R_FECS_CPUCTL           0x00409100u
#define R_FECS_CTXSW_MBOX(i)    (0x00409800u + (i) * 4u)
#define R_FECS_METHOD_DATA      0x00409500u
#define R_FECS_METHOD_PUSH      0x00409504u
#define R_GPCCS_CPUCTL          0x0041a100u
#define R_GPC0_GPCCS_MBOX(i)    (0x00502800u + (i) * 4u)
#define GR_STARTCPU             (1u << 1)

/* Shadow state for FECS/GPCCS plumbing tests. */
static struct {
    uint32_t fecs_cpuctl_writes;
    uint32_t gpccs_cpuctl_writes;
    uint32_t fecs_mbox0;
    uint32_t gpccs_mbox0;
    /* Test-controlled: what value mailbox[0] takes after STARTCPU. */
    uint32_t fecs_mbox0_after_start;
    uint32_t gpccs_mbox0_after_start;
    bool     fecs_auto_pass;
    bool     gpccs_auto_pass;
    /* FECS method gateway shadow state. */
    uint32_t method_data_writes;
    uint32_t method_push_writes;
    uint32_t last_method_data;
    uint32_t last_method_addr;
    /* Test-controlled: what mailbox[0] gets set to on method push. */
    uint32_t method_result;
    bool     method_auto_respond;
} g_gr;

/* Fake HWCFG value: IMEM=64KB (256 blocks × 256B), DMEM=64KB. */
#define FAKE_HWCFG          (256u | (256u << 9))
#define FAKE_IMEM           (64u * 1024u)
#define FAKE_DMEM           (64u * 1024u)

/* Fake HWCFG2: RISCV_ENABLE bit set, MEM_SCRUBBING cleared. */
#define FAKE_HWCFG2_IDLE    ((1u << 10))

static uint32_t mock_read32(uint32_t off)
{
    if (off == R_FLCN_HWCFG)    return FAKE_HWCFG;
    if (off == R_FLCN_HWCFG2)   return g_gsp.hwcfg2;
    if (off == R_FLCN_CPUCTL)   return g_gsp.cpuctl;
    if (off == R_FLCN_MBOX0)    return g_gsp.mbox0;
    if (off == R_FLCN_MBOX1)    return g_gsp.mbox1;
    if (off == R_FECS_CTXSW_MBOX(0))     return g_gr.fecs_mbox0;
    if (off == R_GPC0_GPCCS_MBOX(0))     return g_gr.gpccs_mbox0;
    if (off == R_RISCV_CPUCTL) {
        /* If the test wants the CPU to auto-halt, flip HALTED on
         * first poll after STARTCPU. */
        if (g_gsp.startcpu_halts && g_gsp.startcpu_writes > 0 &&
            (g_gsp.cpuctl & (1u << 4)) == 0) {
            g_gsp.cpuctl |= (1u << 4);  /* HALTED */
            g_gsp.cpuctl &= ~(1u << 7); /* clear ACTIVE */
            g_gsp.mbox0 = g_gsp.ack_mbox0_on_halt;
            g_gsp.br_retcode = g_gsp.ack_retcode_on_halt;
        }
        return g_gsp.cpuctl;
    }
    if (off == R_RISCV_BR_RETCODE) return g_gsp.br_retcode;
    if (off == R_RISCV_BCR_CTRL)   return g_gsp.bcr_ctrl;
    if (off < MOCK_BAR0_SIZE) return g_bar0[off / 4];
    return 0xFFFFFFFFu;
}

static void mock_write32(uint32_t off, uint32_t val)
{
    if (off == R_FLCN_ENGINE) {
        if ((val & 1u) != 0) {
            g_gsp.reset_asserted = true;
            g_gsp.reset_asserts++;
            /* When asserted, HWCFG2 becomes scrubbing. */
            g_gsp.hwcfg2 = FAKE_HWCFG2_IDLE | (1u << 12);  /* SCRUBBING */
        } else {
            g_gsp.reset_asserted = false;
            g_gsp.reset_deasserts++;
            /* When deasserted, scrubbing clears quickly. */
            g_gsp.hwcfg2 = FAKE_HWCFG2_IDLE;
        }
        return;
    }
    if (off == R_FLCN_IMEMC0) {
        g_gsp.imemc = val;
        /* Low 24 bits are offset (bytes). */
        g_gsp.imem_offs = val & 0x00FFFFFFu;
        return;
    }
    if (off == R_FLCN_IMEMT0) {
        /* tag — ignored in this mock */
        return;
    }
    if (off == R_FLCN_IMEMD0) {
        if (g_gsp.imem_offs + 4 <= sizeof(g_gsp.imem_buf)) {
            g_gsp.imem_buf[g_gsp.imem_offs + 0] = val & 0xff;
            g_gsp.imem_buf[g_gsp.imem_offs + 1] = (val >> 8) & 0xff;
            g_gsp.imem_buf[g_gsp.imem_offs + 2] = (val >> 16) & 0xff;
            g_gsp.imem_buf[g_gsp.imem_offs + 3] = (val >> 24) & 0xff;
        }
        g_gsp.imem_offs += 4;
        g_gsp.imem_writes++;
        return;
    }
    if (off == R_FLCN_DMEMC0) {
        g_gsp.dmemc = val;
        g_gsp.dmem_offs = val & 0x00FFFFFFu;
        return;
    }
    if (off == R_FLCN_DMEMD0) {
        if (g_gsp.dmem_offs + 4 <= sizeof(g_gsp.dmem_buf)) {
            g_gsp.dmem_buf[g_gsp.dmem_offs + 0] = val & 0xff;
            g_gsp.dmem_buf[g_gsp.dmem_offs + 1] = (val >> 8) & 0xff;
            g_gsp.dmem_buf[g_gsp.dmem_offs + 2] = (val >> 16) & 0xff;
            g_gsp.dmem_buf[g_gsp.dmem_offs + 3] = (val >> 24) & 0xff;
        }
        g_gsp.dmem_offs += 4;
        g_gsp.dmem_writes++;
        return;
    }
    if (off == R_FLCN_MBOX0) g_gsp.mbox0 = val;
    if (off == R_FLCN_MBOX1) g_gsp.mbox1 = val;
    if (off == R_FLCN_DMACTL) { /* ignored */ }
    if (off == R_RISCV_BCR_CTRL) { g_gsp.bcr_ctrl = val; }
    if (off == R_RISCV_CPUCTL) {
        if ((val & 1u) != 0) {  /* STARTCPU */
            g_gsp.startcpu_writes++;
            g_gsp.cpuctl |= (1u << 7);  /* ACTIVE */
        }
        return;
    }
    if (off == R_FECS_CTXSW_MBOX(0)) {
        g_gr.fecs_mbox0 = val;
        return;
    }
    if (off == R_GPC0_GPCCS_MBOX(0)) {
        g_gr.gpccs_mbox0 = val;
        return;
    }
    if (off == R_FECS_CPUCTL) {
        if ((val & GR_STARTCPU) != 0) {
            g_gr.fecs_cpuctl_writes++;
            if (g_gr.fecs_auto_pass) {
                g_gr.fecs_mbox0 = g_gr.fecs_mbox0_after_start;
            }
        }
        return;
    }
    if (off == R_GPCCS_CPUCTL) {
        if ((val & GR_STARTCPU) != 0) {
            g_gr.gpccs_cpuctl_writes++;
            if (g_gr.gpccs_auto_pass) {
                g_gr.gpccs_mbox0 = g_gr.gpccs_mbox0_after_start;
            }
        }
        return;
    }
    if (off == R_FECS_METHOD_DATA) {
        g_gr.last_method_data = val;
        g_gr.method_data_writes++;
        return;
    }
    if (off == R_FECS_METHOD_PUSH) {
        g_gr.last_method_addr = val;
        g_gr.method_push_writes++;
        /* Simulate FECS processing the method: write result to mbox[0]. */
        if (g_gr.method_auto_respond) {
            g_gr.fecs_mbox0 = g_gr.method_result;
        }
        return;
    }
    if (off < MOCK_BAR0_SIZE) g_bar0[off / 4] = val;
}

static void mock_mb(void) { __asm__ volatile("" ::: "memory"); }

/* No-ops for the surfaces the bringup code doesn't exercise here. */
static void mock_bar1_read(uint32_t o, void *d, size_t n)        { (void)o;(void)d;(void)n; }
static void mock_bar1_write(uint32_t o, const void *s, size_t n) { (void)o;(void)s;(void)n; }
static void *mock_dma_alloc(size_t s, size_t a, uint64_t *p)     { (void)s;(void)a; if (p) *p = 0; return NULL; }
static void mock_dma_free(void *p, size_t s)                     { (void)p;(void)s; }
static void mock_cache_clean(const void *a, size_t s)            { (void)a;(void)s; }
static void mock_cache_invalidate(void *a, size_t s)             { (void)a;(void)s; }
static void mock_fw_get(enum gsp_firmware_kind k, struct gsp_firmware_blob *o) { (void)k; o->data=NULL; o->size=0; o->version=NULL; }
static int  mock_vbios(const void **d, size_t *s)                { *d=NULL; *s=0; return 0; }

static const struct gsp_platform_ops mock_ops = {
    .read32           = mock_read32,
    .write32          = mock_write32,
    .bar1_read        = mock_bar1_read,
    .bar1_write       = mock_bar1_write,
    .dma_alloc        = mock_dma_alloc,
    .dma_free         = mock_dma_free,
    .cache_clean      = mock_cache_clean,
    .cache_invalidate = mock_cache_invalidate,
    .mb               = mock_mb,
    .firmware_get     = mock_fw_get,
    .vbios_get_fwsec  = mock_vbios,
};

/* The shared code's platform pointer. */
extern const struct gsp_platform_ops *gsp_platform;

static void mock_reset(void)
{
    memset(&g_gsp, 0, sizeof(g_gsp));
    memset(&g_gr,  0, sizeof(g_gr));
    memset(g_bar0, 0, sizeof(g_bar0));
    g_gsp.hwcfg2 = FAKE_HWCFG2_IDLE;
    g_gsp.ack_mbox0_on_halt = 0xFFu;           /* ACR_BOOT_OK */
    g_gsp.ack_retcode_on_halt = 0x3u;          /* PASS */
    g_gsp.startcpu_halts = true;
    /* Default: FECS/GPCCS auto-PASS on first STARTCPU so the happy
     * path walks straight through. Tests that need FAIL behaviour
     * override these knobs before invoking the phase. */
    g_gr.fecs_auto_pass = true;
    g_gr.gpccs_auto_pass = true;
    g_gr.fecs_mbox0_after_start  = 0x1u;       /* PASS */
    g_gr.gpccs_mbox0_after_start = 0x1u;       /* PASS */
    g_gr.method_auto_respond = true;
    g_gr.method_result = 0x7d500u;  /* 513280 — realistic context image size */
    gsp_platform = &mock_ops;
}

/* Fill each firmware blob with a distinctive pattern so IMEM/DMEM
 * readback is meaningful. Writes into the linker-placed symbols
 * directly, and keeps host-side copies for verification. */
static void firmware_fill_patterns(void)
{
    for (size_t i = 0; i < sizeof(g_acr_text_bytes); i++)
        g_acr_text_bytes[i] = (uint8_t)(i & 0xff);
    for (size_t i = 0; i < sizeof(g_acr_data_bytes); i++)
        g_acr_data_bytes[i] = (uint8_t)((i + 0x11) & 0xff);
    for (size_t i = 0; i < sizeof(g_acr_manifest_bytes); i++)
        g_acr_manifest_bytes[i] = (uint8_t)((i + 0x22) & 0xff);

    memcpy(ga10b_fw_acr_text_start,     g_acr_text_bytes,     sizeof(g_acr_text_bytes));
    memcpy(ga10b_fw_acr_data_start,     g_acr_data_bytes,     sizeof(g_acr_data_bytes));
    memcpy(ga10b_fw_acr_manifest_start, g_acr_manifest_bytes, sizeof(g_acr_manifest_bytes));
}

/* ======================================================================
 * Test 1: firmware accessor
 * ====================================================================== */

static void test_firmware_accessor_sizes(void)
{
    printf("== test_firmware_accessor_sizes ==\n");
    firmware_fill_patterns();

    for (int k = 0; k < GA10B_FW_KIND_COUNT; k++) {
        struct ga10b_firmware_blob blob;
        int rc = ga10b_firmware_get((enum ga10b_firmware_kind)k, &blob);
        REQUIRE_EQ(rc, 0);
        REQUIRE(blob.data != NULL);
        REQUIRE_EQ(blob.size, EXPECTED_SIZES[k]);
    }

    /* First bytes of ACR text match the pattern (i & 0xff). */
    struct ga10b_firmware_blob text;
    REQUIRE_EQ(ga10b_firmware_get(GA10B_FW_ACR_TEXT, &text), 0);
    REQUIRE_EQ(text.data[0], 0x00);
    REQUIRE_EQ(text.data[1], 0x01);
    REQUIRE_EQ(text.data[7], 0x07);
    REQUIRE_EQ(text.data[0xff], 0xff);
}

static void test_firmware_accessor_rejects_out_of_range(void)
{
    printf("== test_firmware_accessor_rejects_out_of_range ==\n");
    struct ga10b_firmware_blob blob = { (const uint8_t *)0xdeadbeef, 0x1234 };
    int rc = ga10b_firmware_get((enum ga10b_firmware_kind)GA10B_FW_KIND_COUNT, &blob);
    REQUIRE_EQ(rc, -1);
    /* On failure the accessor must zero the outputs — callers rely
     * on this so they can detect "no firmware" without checking rc. */
    REQUIRE(blob.data == NULL);
    REQUIRE_EQ(blob.size, 0);
}

static void test_firmware_accessor_null_out(void)
{
    printf("== test_firmware_accessor_null_out ==\n");
    REQUIRE_EQ(ga10b_firmware_get(GA10B_FW_ACR_TEXT, NULL), -1);
}

/* ======================================================================
 * Test 2: prepare guards
 * ====================================================================== */

static void test_prepare_rejects_null_platform(void)
{
    printf("== test_prepare_rejects_null_platform ==\n");
    struct ga10b_bringup b;
    gsp_platform = NULL;
    int rc = ga10b_bringup_prepare(&b);
    REQUIRE_EQ(rc, -1);
}

static void test_prepare_rejects_null_bringup(void)
{
    printf("== test_prepare_rejects_null_bringup ==\n");
    mock_reset();
    int rc = ga10b_bringup_prepare(NULL);
    REQUIRE_EQ(rc, -1);
}

static void test_prepare_populates_state(void)
{
    printf("== test_prepare_populates_state ==\n");
    mock_reset();
    firmware_fill_patterns();
    struct ga10b_bringup b;
    memset(&b, 0xaa, sizeof(b));  /* dirty caller buffer */
    int rc = ga10b_bringup_prepare(&b);
    REQUIRE_EQ(rc, 0);
    /* prepare() should zero b and then probe the GSP Falcon. After
     * a successful run the state is INIT and imem_size/dmem_size
     * come from HWCFG. */
    REQUIRE_EQ(b.state, GA10B_BRINGUP_INIT);
    REQUIRE_EQ(b.last_error_phase, -1);
    REQUIRE_EQ(b.gsp_flcn.imem_size, FAKE_IMEM);
    REQUIRE_EQ(b.gsp_flcn.dmem_size, FAKE_DMEM);
    REQUIRE(b.gsp_flcn.has_riscv);
}

/* ======================================================================
 * Test 3: phase-ordering state machine
 * ====================================================================== */

static void test_phases_reject_wrong_state(void)
{
    printf("== test_phases_reject_wrong_state ==\n");
    mock_reset();
    firmware_fill_patterns();
    struct ga10b_bringup b;
    REQUIRE_EQ(ga10b_bringup_prepare(&b), 0);

    /* From INIT, everything except ACR must refuse. */
    REQUIRE_EQ(ga10b_bringup_fecs(&b),  -1);
    REQUIRE_EQ(ga10b_bringup_gpccs(&b), -1);
    REQUIRE_EQ(ga10b_bringup_pmu(&b),   -1);
    REQUIRE_EQ(ga10b_bringup_address_space(&b), -1);
    REQUIRE_EQ(ga10b_bringup_channel(&b), -1);
    REQUIRE_EQ(ga10b_bringup_smoke_test(&b), -1);
    /* smoke_test_compute + launch_kernel also reject the pre-channel
     * state — both need CHANNEL_OPEN or METHOD_ACCEPTED before
     * a pushbuffer submit is meaningful. */
    REQUIRE_EQ(ga10b_bringup_smoke_test_compute(&b), -1);
    REQUIRE_EQ(ga10b_bringup_launch_kernel(&b),      -1);

    /* State should not have changed. */
    REQUIRE_EQ(b.state, GA10B_BRINGUP_INIT);
}

static void test_phases_reject_null_bringup(void)
{
    printf("== test_phases_reject_null_bringup ==\n");
    REQUIRE_EQ(ga10b_bringup_acr(NULL),                 -1);
    REQUIRE_EQ(ga10b_bringup_fecs(NULL),                -1);
    REQUIRE_EQ(ga10b_bringup_gpccs(NULL),               -1);
    REQUIRE_EQ(ga10b_bringup_pmu(NULL),                 -1);
    REQUIRE_EQ(ga10b_bringup_address_space(NULL),       -1);
    REQUIRE_EQ(ga10b_bringup_channel(NULL),             -1);
    REQUIRE_EQ(ga10b_bringup_smoke_test(NULL),          -1);
    REQUIRE_EQ(ga10b_bringup_smoke_test_compute(NULL),  -1);
    REQUIRE_EQ(ga10b_bringup_launch_kernel(NULL),       -1);
}

/* ======================================================================
 * Test 4: ACR sequence plumbing (happy path against mock)
 * ====================================================================== */

static void test_acr_sequence_happy_path(void)
{
    printf("== test_acr_sequence_happy_path ==\n");
    mock_reset();
    firmware_fill_patterns();
    struct ga10b_bringup b;
    REQUIRE_EQ(ga10b_bringup_prepare(&b), 0);
    REQUIRE_EQ(ga10b_bringup_acr(&b), 0);

    /* Engine reset pattern: assert exactly once, deassert exactly once. */
    REQUIRE_EQ(g_gsp.reset_asserts,   1);
    REQUIRE_EQ(g_gsp.reset_deasserts, 1);

    /* IMEM upload: full ACR text bytes (1024 bytes = 256 u32 words). */
    REQUIRE_EQ(g_gsp.imem_writes, sizeof(g_acr_text_bytes) / 4);

    /* DMEM: data (512 B = 128 u32) + manifest (2048 B = 512 u32) writes. */
    REQUIRE_EQ(g_gsp.dmem_writes,
               (sizeof(g_acr_data_bytes) + sizeof(g_acr_manifest_bytes)) / 4);

    /* BCR_CTRL must be 0x11 (CORE_RISCV | VALID), BOOTVEC must be 0. */
    REQUIRE_EQ(g_gsp.bcr_ctrl, 0x11);
    /* STARTCPU exactly once. */
    REQUIRE_EQ(g_gsp.startcpu_writes, 1);

    /* Post-halt state. */
    REQUIRE_EQ(b.state, GA10B_BRINGUP_ACR_RUNNING);
    REQUIRE_EQ(b.last_error_phase, -1);

    /* Verify the bytes the mock received match the source firmware
     * (i.e. PIO upload transported bytes correctly). */
    REQUIRE(memcmp(g_gsp.imem_buf, g_acr_text_bytes,
                   sizeof(g_acr_text_bytes)) == 0);
    REQUIRE(memcmp(g_gsp.dmem_buf, g_acr_data_bytes,
                   sizeof(g_acr_data_bytes)) == 0);
    REQUIRE(memcmp(&g_gsp.dmem_buf[FAKE_DMEM - sizeof(g_acr_manifest_bytes)],
                   g_acr_manifest_bytes,
                   sizeof(g_acr_manifest_bytes)) == 0);
}

static void test_acr_returns_error_on_brom_fail(void)
{
    printf("== test_acr_returns_error_on_brom_fail ==\n");
    mock_reset();
    firmware_fill_patterns();
    g_gsp.ack_mbox0_on_halt = 0;             /* not ACR_BOOT_OK */
    g_gsp.ack_retcode_on_halt = 0x2;         /* FAIL */

    struct ga10b_bringup b;
    REQUIRE_EQ(ga10b_bringup_prepare(&b), 0);
    REQUIRE_EQ(ga10b_bringup_acr(&b), -1);
    REQUIRE_EQ(b.last_error_phase, 1);
    REQUIRE(b.state != GA10B_BRINGUP_ACR_RUNNING);
}

/* ======================================================================
 * Test 5: FECS / GPCCS / PMU phases (plumbing against mock)
 *
 * FECS and GPCCS boot post-ACR by issuing STARTCPU on their CPUCTL
 * and polling ctxsw_mailbox[0] for PASS (=1). The mock auto-writes
 * the configured mailbox value when STARTCPU fires, so the happy
 * path completes in one poll iteration. Failure variants flip the
 * mock's ack value to exercise the error paths.
 *
 * PMU phase is a no-op on GA10B default (support_ls_pmu=false) —
 * just verify it advances state without touching any MMIO.
 * ====================================================================== */

/* Drive a bringup to ACR_RUNNING so phase 2+ preconditions hold.
 * Isolated helper because multiple tests need the same setup. */
static void drive_to_acr_running(struct ga10b_bringup *b)
{
    mock_reset();
    firmware_fill_patterns();
    REQUIRE_EQ(ga10b_bringup_prepare(b), 0);
    REQUIRE_EQ(ga10b_bringup_acr(b), 0);
    REQUIRE_EQ(b->state, GA10B_BRINGUP_ACR_RUNNING);
}

static void test_fecs_happy_path(void)
{
    printf("== test_fecs_happy_path ==\n");
    struct ga10b_bringup b;
    drive_to_acr_running(&b);

    REQUIRE_EQ(ga10b_bringup_fecs(&b), 0);
    REQUIRE_EQ(b.state, GA10B_BRINGUP_FECS_UP);
    REQUIRE_EQ(b.last_error_phase, -1);
    /* Driver must have kicked STARTCPU exactly once. */
    REQUIRE_EQ(g_gr.fecs_cpuctl_writes, 1);
    /* Mailbox[0] must land on PASS (=1). */
    REQUIRE_EQ(g_gr.fecs_mbox0, 0x1u);
}

static void test_fecs_fails_on_fail_sentinel(void)
{
    printf("== test_fecs_fails_on_fail_sentinel ==\n");
    struct ga10b_bringup b;
    drive_to_acr_running(&b);

    /* Override the mock: first STARTCPU causes FAIL (=2) instead of PASS. */
    g_gr.fecs_mbox0_after_start = 0x2u;
    REQUIRE_EQ(ga10b_bringup_fecs(&b), -1);
    REQUIRE_EQ(b.last_error_phase, 2);
    REQUIRE(b.state != GA10B_BRINGUP_FECS_UP);
}

static void test_fecs_fails_on_checksum_sentinel(void)
{
    printf("== test_fecs_fails_on_checksum_sentinel ==\n");
    struct ga10b_bringup b;
    drive_to_acr_running(&b);

    /* Checksum-mismatch sentinel 0x21 — secure verification failed. */
    g_gr.fecs_mbox0_after_start = 0x21u;
    REQUIRE_EQ(ga10b_bringup_fecs(&b), -1);
    REQUIRE_EQ(b.last_error_phase, 2);
}

static void test_gpccs_happy_path(void)
{
    printf("== test_gpccs_happy_path ==\n");
    struct ga10b_bringup b;
    drive_to_acr_running(&b);

    REQUIRE_EQ(ga10b_bringup_fecs(&b), 0);
    REQUIRE_EQ(ga10b_bringup_gpccs(&b), 0);
    REQUIRE_EQ(b.state, GA10B_BRINGUP_GPCCS_UP);
    REQUIRE_EQ(g_gr.gpccs_cpuctl_writes, 1);
    REQUIRE_EQ(g_gr.gpccs_mbox0, 0x1u);
}

static void test_gpccs_rejects_wrong_state(void)
{
    printf("== test_gpccs_rejects_wrong_state ==\n");
    struct ga10b_bringup b;
    drive_to_acr_running(&b);
    /* Skip FECS — GPCCS must refuse to run from ACR_RUNNING. */
    REQUIRE_EQ(ga10b_bringup_gpccs(&b), -1);
    REQUIRE_EQ(g_gr.gpccs_cpuctl_writes, 0);
}

static void test_gpccs_fails_on_fail_sentinel(void)
{
    printf("== test_gpccs_fails_on_fail_sentinel ==\n");
    struct ga10b_bringup b;
    drive_to_acr_running(&b);
    REQUIRE_EQ(ga10b_bringup_fecs(&b), 0);

    g_gr.gpccs_mbox0_after_start = 0x2u;
    REQUIRE_EQ(ga10b_bringup_gpccs(&b), -1);
    REQUIRE_EQ(b.last_error_phase, 3);
    REQUIRE(b.state != GA10B_BRINGUP_GPCCS_UP);
}

static void test_pmu_is_noop(void)
{
    printf("== test_pmu_is_noop ==\n");
    struct ga10b_bringup b;
    drive_to_acr_running(&b);
    REQUIRE_EQ(ga10b_bringup_fecs(&b),  0);
    REQUIRE_EQ(ga10b_bringup_gpccs(&b), 0);

    /* PMU is a no-op on GA10B default; it should advance state and
     * touch no additional MMIO state. */
    uint32_t fecs_writes_before  = g_gr.fecs_cpuctl_writes;
    uint32_t gpccs_writes_before = g_gr.gpccs_cpuctl_writes;

    REQUIRE_EQ(ga10b_bringup_pmu(&b), 0);
    REQUIRE_EQ(b.state, GA10B_BRINGUP_PMU_UP);
    REQUIRE_EQ(b.last_error_phase, -1);

    /* No additional STARTCPU writes — PMU phase must be inert. */
    REQUIRE_EQ(g_gr.fecs_cpuctl_writes,  fecs_writes_before);
    REQUIRE_EQ(g_gr.gpccs_cpuctl_writes, gpccs_writes_before);
}

/* ======================================================================
 * Test 6: inherit (Path 3 — detect Linux's bootstrapped state)
 *
 * The inherit function reads HWCFG2 (bit 13), FECS mailbox[0], and
 * GPCCS mailbox[0]. If all show the "already booted" pattern, it
 * jumps the state machine directly to PMU_UP.
 * ====================================================================== */

static void test_inherit_happy_path(void)
{
    printf("== test_inherit_happy_path ==\n");
    mock_reset();

    /* Pre-set the mock BAR0 to simulate Linux's post-boot state:
     *   HWCFG2 bit 13 = 0 (unlocked)
     *   FECS mailbox[0] = 1 (PASS)
     *   GPCCS mailbox[0] = 1 (PASS) */
    g_gsp.hwcfg2 = FAKE_HWCFG2_IDLE;  /* bit 13 = 0 */
    g_gr.fecs_mbox0  = 0x1u;           /* PASS */
    g_gr.gpccs_mbox0 = 0x1u;           /* PASS */

    struct ga10b_bringup b;
    int rc = ga10b_bringup_inherit(&b);
    REQUIRE_EQ(rc, 0);
    REQUIRE_EQ(b.state, GA10B_BRINGUP_PMU_UP);
    REQUIRE_EQ(b.last_error_phase, -1);
}

static void test_inherit_rejects_priv_lockdown(void)
{
    printf("== test_inherit_rejects_priv_lockdown ==\n");
    mock_reset();

    /* Set bit 13 (priv-lockdown) in HWCFG2 */
    g_gsp.hwcfg2 = FAKE_HWCFG2_IDLE | (1u << 13);
    g_gr.fecs_mbox0  = 0x1u;
    g_gr.gpccs_mbox0 = 0x1u;

    struct ga10b_bringup b;
    int rc = ga10b_bringup_inherit(&b);
    REQUIRE_EQ(rc, -1);
}

static void test_inherit_rejects_fecs_not_ready(void)
{
    printf("== test_inherit_rejects_fecs_not_ready ==\n");
    mock_reset();

    g_gsp.hwcfg2 = FAKE_HWCFG2_IDLE;
    g_gr.fecs_mbox0  = 0x0u;  /* NOT ready */
    g_gr.gpccs_mbox0 = 0x1u;

    struct ga10b_bringup b;
    int rc = ga10b_bringup_inherit(&b);
    REQUIRE_EQ(rc, -1);
}

static void test_inherit_rejects_gpccs_not_ready(void)
{
    printf("== test_inherit_rejects_gpccs_not_ready ==\n");
    mock_reset();

    g_gsp.hwcfg2 = FAKE_HWCFG2_IDLE;
    g_gr.fecs_mbox0  = 0x1u;
    g_gr.gpccs_mbox0 = 0x2u;  /* FAIL sentinel */

    struct ga10b_bringup b;
    int rc = ga10b_bringup_inherit(&b);
    REQUIRE_EQ(rc, -1);
}

/* ======================================================================
 * Test 7: FECS method gateway (Phase 5 smoke test)
 *
 * Phase 5 submits DISCOVER_IMAGE_SIZE via the FECS method push
 * registers. The mock writes method_result to mailbox[0] when the
 * method addr register is written. Tests cover: happy path (method
 * returns a realistic context size), timeout (mock doesn't respond),
 * null-sentinel rejection (FECS echoed 0xDEADCA11 back), and
 * wrong-state rejection.
 * ====================================================================== */

/* Drive to PMU_UP via inherit so phase 5 precondition holds. */
static void drive_to_pmu_up_via_inherit(struct ga10b_bringup *b)
{
    mock_reset();
    /* Simulate Linux's post-boot state for inherit. */
    g_gsp.hwcfg2 = FAKE_HWCFG2_IDLE;  /* bit 13 = 0 */
    g_gr.fecs_mbox0  = 0x1u;
    g_gr.gpccs_mbox0 = 0x1u;
    REQUIRE_EQ(ga10b_bringup_inherit(b), 0);
    REQUIRE_EQ(b->state, GA10B_BRINGUP_PMU_UP);
}

static void test_fecs_method_gateway_happy_path(void)
{
    printf("== test_fecs_method_gateway_happy_path ==\n");
    struct ga10b_bringup b;
    drive_to_pmu_up_via_inherit(&b);

    /* method_auto_respond=true, method_result=0x7d500 from mock_reset */
    int rc = ga10b_bringup_address_space(&b);
    REQUIRE_EQ(rc, 0);
    REQUIRE_EQ(b.state, GA10B_BRINGUP_ENGINES_READY);
    REQUIRE_EQ(b.last_error_phase, -1);
    /* Verify the mock saw the method submission. */
    REQUIRE_EQ(g_gr.method_data_writes, 1);
    REQUIRE_EQ(g_gr.method_push_writes, 1);
    REQUIRE_EQ(g_gr.last_method_addr, 0x10u);  /* DISCOVER_IMAGE_SIZE */
    REQUIRE_EQ(g_gr.last_method_data, 0xDEADCA11u);
}

static void test_fecs_method_gateway_timeout(void)
{
    printf("== test_fecs_method_gateway_timeout ==\n");
    struct ga10b_bringup b;
    drive_to_pmu_up_via_inherit(&b);

    /* Disable auto-respond so mailbox stays 0 → timeout. */
    g_gr.method_auto_respond = false;
    int rc = ga10b_bringup_address_space(&b);
    REQUIRE_EQ(rc, -1);
    REQUIRE_EQ(b.last_error_phase, 5);
}

static void test_fecs_method_gateway_rejects_null_sentinel(void)
{
    printf("== test_fecs_method_gateway_rejects_null_sentinel ==\n");
    struct ga10b_bringup b;
    drive_to_pmu_up_via_inherit(&b);

    /* FECS echoes back the null sentinel instead of a real size. */
    g_gr.method_result = 0xDEADCA11u;
    int rc = ga10b_bringup_address_space(&b);
    REQUIRE_EQ(rc, -1);
    REQUIRE_EQ(b.last_error_phase, 5);
}

static void test_phase5_rejects_wrong_state(void)
{
    printf("== test_phase5_rejects_wrong_state ==\n");
    mock_reset();
    struct ga10b_bringup b;
    memset(&b, 0, sizeof(b));
    b.state = GA10B_BRINGUP_INIT;  /* wrong state — needs PMU_UP */
    int rc = ga10b_bringup_address_space(&b);
    REQUIRE_EQ(rc, -1);
}

/* Walk phases 1→4 in one go and verify the state machine advances
 * cleanly. Later phases (address_space, channel, smoke_test) still
 * return -1 since they're unimplemented — so we don't run them here. */
static void test_phases_1_through_4_chain(void)
{
    printf("== test_phases_1_through_4_chain ==\n");
    struct ga10b_bringup b;
    drive_to_acr_running(&b);

    REQUIRE_EQ(ga10b_bringup_fecs(&b),  0);
    REQUIRE_EQ(b.state, GA10B_BRINGUP_FECS_UP);

    REQUIRE_EQ(ga10b_bringup_gpccs(&b), 0);
    REQUIRE_EQ(b.state, GA10B_BRINGUP_GPCCS_UP);

    REQUIRE_EQ(ga10b_bringup_pmu(&b),   0);
    REQUIRE_EQ(b.state, GA10B_BRINGUP_PMU_UP);

    /* last_error_phase must remain -1 across all four phases. */
    REQUIRE_EQ(b.last_error_phase, -1);
}

/* ======================================================================
 * Test 8: channel handoff validation (pure-logic, no MMIO)
 *
 * Phase 6 parses a channel handoff block written by the Linux-side
 * helper. Validation is a pure function of the struct's contents —
 * magic, version, non-null addresses, power-of-2 GPFIFO entries.
 * These tests don't need any hardware or mock BAR0.
 * ====================================================================== */

/* Build a "valid" reference handoff struct that passes all checks.
 * Individual tests mutate one field to exercise each rejection. */
static void fill_valid_handoff(struct ga10b_channel_handoff *h)
{
    memset(h, 0, sizeof(*h));
    h->magic          = GA10B_CHANNEL_HANDOFF_MAGIC;
    h->version        = 2;
    h->channel_id     = 0;
    h->tsg_id         = 0;
    h->userd_phys     = 0x140000000ULL;
    h->userd_gp_put_offset = 35 * 4;
    h->userd_gp_get_offset = 34 * 4;
    h->gpfifo_phys    = 0x140001000ULL;
    h->gpfifo_gpu_va  = 0x1ffc000000ULL;
    h->gpfifo_entries = 1024;         /* power of 2 */
    h->gpfifo_entry_size = 8;
    h->pushbuf_phys   = 0x140010000ULL;
    h->pushbuf_gpu_va = 0x1ffc100000ULL;
    h->pushbuf_size   = 65536;
    h->semaphore_phys = 0x140020000ULL;
    h->semaphore_gpu_va = 0x1ffc200000ULL;
    h->inst_block_phys = 0x140030000ULL;
    h->initial_gp_put = 0;
    h->initial_gp_get = 0;
    h->work_submit_token = 0x1fc;     /* real GA10B token observed in bringup */
}

static void test_handoff_validate_happy_path(void)
{
    printf("== test_handoff_validate_happy_path ==\n");
    struct ga10b_channel_handoff h;
    fill_valid_handoff(&h);
    REQUIRE_EQ(ga10b_validate_handoff(&h), 0);
}

static void test_handoff_validate_null_rejected(void)
{
    printf("== test_handoff_validate_null_rejected ==\n");
    REQUIRE_EQ(ga10b_validate_handoff(NULL), -1);
}

static void test_handoff_validate_bad_magic(void)
{
    printf("== test_handoff_validate_bad_magic ==\n");
    struct ga10b_channel_handoff h;
    fill_valid_handoff(&h);
    h.magic = 0xDEADBEEF;
    REQUIRE_EQ(ga10b_validate_handoff(&h), -1);
    h.magic = 0;
    REQUIRE_EQ(ga10b_validate_handoff(&h), -1);
}

static void test_handoff_validate_bad_version(void)
{
    printf("== test_handoff_validate_bad_version ==\n");
    struct ga10b_channel_handoff h;
    fill_valid_handoff(&h);
    h.version = 0;
    REQUIRE_EQ(ga10b_validate_handoff(&h), -1);
    h.version = 1;                  /* v1 lacked work_submit_token */
    REQUIRE_EQ(ga10b_validate_handoff(&h), -1);
    /* v2 (channel-only), v3 (+ kernel-launch state), v4 (+
     * expected_payload), v5 (+ pipeline), v6 (+ input_buf), and v7
     * (+ qmd-pool) all pass — Phase 6/7 reads only v2 fields, Phase 8
     * checks the version at dispatch time before reading v3..v7
     * fields. v7 specifically must pass because the scan loop
     * (`ga10b_find_handoff_of_kind_in_range`) calls this validator
     * to filter magic-collision candidates; rejecting v7 here makes
     * the QMD-pool path unreachable from a real kexec — the bug
     * fixed 2026-05-07 alongside the v7 HMMA override propagation
     * (PR #694). */
    h.version = 2;
    REQUIRE_EQ(ga10b_validate_handoff(&h), 0);
    h.version = 3;
    REQUIRE_EQ(ga10b_validate_handoff(&h), 0);
    h.version = 4;
    REQUIRE_EQ(ga10b_validate_handoff(&h), 0);
    h.version = 5;
    REQUIRE_EQ(ga10b_validate_handoff(&h), 0);
    h.version = 6;
    REQUIRE_EQ(ga10b_validate_handoff(&h), 0);
    h.version = 7;
    REQUIRE_EQ(ga10b_validate_handoff(&h), 0);
    h.version = 8;
    REQUIRE_EQ(ga10b_validate_handoff(&h), 0);
    h.version = 9;                  /* added in #788/#823: weights-pool extents */
    REQUIRE_EQ(ga10b_validate_handoff(&h), 0);
    h.version = 10;                 /* future, not in validate allow-list yet */
    REQUIRE_EQ(ga10b_validate_handoff(&h), -1);
    h.version = 0xFFFFFFFF;
    REQUIRE_EQ(ga10b_validate_handoff(&h), -1);
}

static void test_handoff_validate_missing_doorbell_token(void)
{
    printf("== test_handoff_validate_missing_doorbell_token ==\n");
    struct ga10b_channel_handoff h;
    fill_valid_handoff(&h);
    h.work_submit_token = 0;
    REQUIRE_EQ(ga10b_validate_handoff(&h), -1);
}

/* Stale handoffs left in DRAM by prior helper runs that hit one of
 * the FECS-read failure modes (priv-locked, target=0, /dev/mem
 * errors) have a zero `inst_block_phys`. The scanner used to return
 * the first such match by phys address, masking newer fresh handoffs
 * with a usable inst block written at a higher phys. The validator
 * now rejects inst_block_phys=0 so the scanner skips past the stale
 * candidate.
 *
 * Observed on jetson-nano-2 (2026-05-16): stale handoff at
 * 0x1159fa000 (v6, magic GPUH, inst_block_phys=0) was found before
 * the fresh handoff at 0x13adcc000, causing `nvgpu oplib stage`
 * to fall all the way through to "no handoff and FECS_CURRENT_CTX
 * read failed" even though the helper had successfully published. */
static void test_handoff_validate_stale_zero_inst_block_rejected(void)
{
    printf("== test_handoff_validate_stale_zero_inst_block_rejected ==\n");
    struct ga10b_channel_handoff h;
    fill_valid_handoff(&h);
    h.inst_block_phys = 0;
    REQUIRE_EQ(ga10b_validate_handoff(&h), -1);
}

/* ======================================================================
 * Phase 7 SEMAPHORE_RELEASE pushbuffer builder
 *
 * Verifies ga10b_build_sema_release_pushbuffer() emits the exact dword
 * stream PBDMA expects. Guards against three specific regressions:
 *
 *   1. Method-address encoding. The hardware decodes bits [12:0] of
 *      the header as method_id, where method_id = byte_off / 4. A
 *      prior version of this code placed byte_off directly at bits
 *      [11:0] (`byte_off & 0xFFFu`), producing 0x2001005C for SEM_ADDR_LO
 *      instead of the correct 0x20010017. PBDMA advanced GP_GET anyway
 *      (it consumes the dword pair), but silently discarded the method
 *      because 0x5C placed at [11:0] decodes to a different method_id
 *      than intended. The sema never actually fired post-doorbell.
 *      Tests assert literal dword values (0x20010017 .. 0x2001001B)
 *      matching nvgpu's own gv11b sema cmdbuf.
 *
 *   2. Method family. GA10B's AMPERE_CHANNEL_GPFIFO_A (0xC56F) routes
 *      the new host-semaphore methods at byte offsets 0x5C-0x6C, NOT
 *      the legacy SEMAPHOREA/B/C/D at 0x10-0x1C. The test expects the
 *      new offsets; any revert to legacy would be caught here.
 *
 *   3. Subchannel assignment. AMPERE_COMPUTE_B (class 0xC7C0) must bind
 *      to subchannel 1, not 0; nvgpu's validate_class_veid_pbdma
 *      rejects the (COMPUTE_B, subch 0, veid>=1) tuple as
 *      CLASS_SUBCH_MISMATCH. Host-family methods at 0x5C-0x6C stay on
 *      subch 0 since they are PBDMA-decoded, not GR-decoded.
 * ====================================================================== */

/* Expected method-header builder for test-side clarity. Mirrors the
 * kernel's NVC56F_METHOD_HEADER_INC macro: INC opcode (001<<29), count
 * [28:16], subch [15:13], method_id = byte_off / 4 at [12:0]. The
 * byte_off-is-shifted encoding was validated live on jetson-nano-2
 * (2026-04-18) — nvgpu's own gv11b sema cmdbuf writes 0x20010017 for
 * SEM_ADDR_LO (byte 0x5C → method_id 0x17 at [12:0]), and changing
 * the helper to match fired the sema post-doorbell. A prior iteration
 * placed byte_off at [11:0] instead; PBDMA advanced GP_GET anyway but
 * silently discarded the method. Tests below also pin several headers
 * to their literal dword value as a second line of defense — if
 * this macro and the kernel macro ever drift together, the literal
 * asserts still catch it. */
#define EXPECT_INC_HDR(count, subch, byte_off)                         \
    ((1u << 29) | ((uint32_t)(count) << 16) |                          \
     ((uint32_t)(subch) << 13) | (((uint32_t)(byte_off) >> 2) & 0x1FFFu))

/* Direct encoding test — covers both EXPECT_INC_HDR (test side) and
 * NVC56F_METHOD_HEADER_INC (kernel side) against nvgpu's reference
 * bit patterns. The EXPECT_INC_HDR asserts exercise test-side
 * encoding at byte offsets across the full method space, including
 * values that would have been truncated by the prior `byte_off &
 * 0xFFFu` encoding. The pushbuffer-builder call at the bottom pins
 * the kernel macro's output to the same nvgpu literals, so a
 * co-regression where both macros drift together still fails this
 * standalone test (layout tests below also guard via literal-dword
 * checks, but this test is self-sufficient).
 *
 * The highest byte offset we exercise is 0x33E8 — near the top of
 * AMPERE_COMPUTE_B's method space (max method in clc7c0.h is
 * 0x33EC). The 11-bit NV906F ADDRESS spec would truncate any
 * method_id ≥ 0x800 (byte ≥ 0x2000) — AMPERE_COMPUTE_B has many
 * such methods, which is why the kernel macro uses a 13-bit mask. */
static void test_method_header_encoding(void)
{
    printf("== test_method_header_encoding ==\n");

    /* --- Test-side EXPECT_INC_HDR coverage --- */

    /* Host-family (subch 0, byte 0x5C-0x6C): nvgpu's exact literals
     * from ~/slmos-ref/nvidia/nvgpu-hal-sync-sema_cmdbuf_gv11b.c. */
    REQUIRE_EQ(EXPECT_INC_HDR(1, 0, 0x5Cu), 0x20010017u);  /* SEM_ADDR_LO */
    REQUIRE_EQ(EXPECT_INC_HDR(1, 0, 0x60u), 0x20010018u);  /* SEM_ADDR_HI */
    REQUIRE_EQ(EXPECT_INC_HDR(1, 0, 0x64u), 0x20010019u);  /* SEM_PAYLOAD_LO */
    REQUIRE_EQ(EXPECT_INC_HDR(1, 0, 0x68u), 0x2001001Au);  /* SEM_PAYLOAD_HI */
    REQUIRE_EQ(EXPECT_INC_HDR(1, 0, 0x6Cu), 0x2001001Bu);  /* SEM_EXECUTE */

    /* COMPUTE_B family (subch 1, byte 0x158-0x168): method_id range
     * 0x56-0x5A, + 0x2000 subchannel bit. */
    REQUIRE_EQ(EXPECT_INC_HDR(1, 1, 0x00u),  0x20012000u);  /* SET_OBJECT */
    REQUIRE_EQ(EXPECT_INC_HDR(1, 1, 0x158u), 0x20012056u);
    REQUIRE_EQ(EXPECT_INC_HDR(1, 1, 0x168u), 0x2001205Au);

    /* High-offset guard (byte 0x1424 = INVALIDATE_SAMPLER_CACHE_NO_WFI
     * on AMPERE_COMPUTE_B, used by NVK in nvk_cmd_buffer_begin_compute).
     * method_id = 0x1424 / 4 = 0x509. This test would fail under the
     * prior `byte_off & 0xFFFu` encoding — 0x1424 would truncate to
     * 0x424, yielding the wrong dword. Subch 1, count 1:
     *   (1<<29) | (1<<16) | (1<<13) | 0x509 = 0x20012509. */
    REQUIRE_EQ(EXPECT_INC_HDR(1, 1, 0x1424u), 0x20012509u);

    /* Highest COMPUTE_B method offset in clc7c0.h (0x33EC, method_id
     * 0xCFB = 12-bit). Would truncate under the hypothetical 11-bit
     * mask (0x7FFu) that matches the original NV906F spec. Pins the
     * 13-bit mask in place as a load-bearing choice, not an accident. */
    REQUIRE_EQ(EXPECT_INC_HDR(1, 1, 0x33ECu), 0x20012CFBu);

    /* Count > 1 — header count field at [28:16], not affected by the
     * address-bit fix but worth pinning against accidental overlap. */
    REQUIRE_EQ(EXPECT_INC_HDR(4, 0, 0x5Cu), 0x20040017u);
    REQUIRE_EQ(EXPECT_INC_HDR(7, 2, 0x100u), 0x20074040u);  /* subch 2 = 0x4000 */

    /* --- Kernel-side macro coverage via the builder --- */

    /* Calling ga10b_build_sema_release_pushbuffer exercises
     * NVC56F_METHOD_HEADER_INC directly. Asserting the first header
     * against nvgpu's literal `0x20010017` catches any drift in the
     * kernel macro independently of EXPECT_INC_HDR — if both macros
     * regressed to `byte_off & 0xFFFu`, EXPECT_INC_HDR tests above
     * would pass but this one would fail. */
    uint32_t kpb[GA10B_SEMA_RELEASE_PB_DWORDS];
    ga10b_build_sema_release_pushbuffer(kpb, 0x1000ULL, 0x11u);
    REQUIRE_EQ(kpb[0], 0x20010017u);
}

static void test_sema_release_pb_layout(void)
{
    printf("== test_sema_release_pb_layout ==\n");
    uint32_t pb[GA10B_SEMA_RELEASE_PB_DWORDS];
    memset(pb, 0xAB, sizeof(pb));   /* poison non-written dwords */

    /* Real GA10B semaphore VA from a bringup on jetson-nano-2 — high
     * bits = 0x1f, low 32 = 0xfc010000. Tests both halves of the VA
     * split and the upper-byte mask. */
    uint64_t sem_va  = 0x1ffc010000ULL;
    uint32_t payload = 0x0000CAFEu;

    uint32_t dwords = ga10b_build_sema_release_pushbuffer(pb, sem_va, payload);
    REQUIRE_EQ(dwords, GA10B_SEMA_RELEASE_PB_DWORDS);

    /* Headers use INC (SEC_OP=1), count=1, subch=0, method_id at
     * bits [12:0]. Expressing expected values via EXPECT_INC_HDR
     * ensures this test catches a bit-position regression even if
     * someone swaps the underlying NVC56F_METHOD_HEADER_INC macro
     * for an algebraically-different but wrongly-placed version.
     * The literal-dword guards below (0x20010017 etc.) are a second
     * line of defense — they match nvgpu's own gv11b sema cmdbuf
     * byte-for-byte, so a co-regression of both macros is still
     * detected. */
    REQUIRE_EQ(pb[0], EXPECT_INC_HDR(1, 0, 0x5Cu));  /* SEM_ADDR_LO */
    REQUIRE_EQ(pb[0], 0x20010017u);                  /* literal guard */
    REQUIRE_EQ(pb[1], 0xFC010000u);                  /* VA[31:0] */
    REQUIRE_EQ(pb[2], EXPECT_INC_HDR(1, 0, 0x60u));  /* SEM_ADDR_HI */
    REQUIRE_EQ(pb[2], 0x20010018u);                  /* literal guard */
    REQUIRE_EQ(pb[3], 0x0000001Fu);                  /* VA[39:32] masked to 8 */
    REQUIRE_EQ(pb[4], EXPECT_INC_HDR(1, 0, 0x64u));  /* SEM_PAYLOAD_LO */
    REQUIRE_EQ(pb[4], 0x20010019u);                  /* literal guard */
    REQUIRE_EQ(pb[5], 0x0000CAFEu);
    REQUIRE_EQ(pb[6], EXPECT_INC_HDR(1, 0, 0x68u));  /* SEM_PAYLOAD_HI */
    REQUIRE_EQ(pb[6], 0x2001001Au);                  /* literal guard */
    REQUIRE_EQ(pb[7], 0u);                           /* hi word unused */
    REQUIRE_EQ(pb[8], EXPECT_INC_HDR(1, 0, 0x6Cu));  /* SEM_EXECUTE */
    REQUIRE_EQ(pb[8], 0x2001001Bu);                  /* literal guard */
    /* SEM_EXECUTE = OP_RELEASE(1) | PAYLOAD_32BIT(0) | RELEASE_WFI_EN(0) */
    REQUIRE_EQ(pb[9], 0x00000001u);
}

static void test_sema_release_pb_truncates_va_upper(void)
{
    printf("== test_sema_release_pb_truncates_va_upper ==\n");
    uint32_t pb[GA10B_SEMA_RELEASE_PB_DWORDS];

    /* VA with upper bits beyond the 8-bit field: 0x1234567890000000.
     * SEM_ADDR_HI must store only bits [39:32] = 0x78 (the byte just
     * above the low 32). */
    uint64_t sem_va = 0x1234567890000000ULL;
    ga10b_build_sema_release_pushbuffer(pb, sem_va, 0x11u);

    REQUIRE_EQ(pb[1], 0x90000000u);          /* VA[31:0] */
    REQUIRE_EQ(pb[3], 0x00000078u);          /* VA[39:32] only */
}

static void test_sema_release_pb_zero_payload(void)
{
    printf("== test_sema_release_pb_zero_payload ==\n");
    uint32_t pb[GA10B_SEMA_RELEASE_PB_DWORDS];
    memset(pb, 0xAB, sizeof(pb));

    /* Zero payload still produces valid pushbuffer; only the payload
     * data word and address words vary per call. */
    ga10b_build_sema_release_pushbuffer(pb, 0x2000000000ULL, 0u);
    REQUIRE_EQ(pb[0], EXPECT_INC_HDR(1, 0, 0x5Cu));  /* header unchanged */
    REQUIRE_EQ(pb[1], 0x00000000u);                  /* VA low 32 */
    REQUIRE_EQ(pb[3], 0x00000020u);                  /* VA[39:32] = 0x20 */
    REQUIRE_EQ(pb[5], 0u);
    REQUIRE_EQ(pb[9], 0x00000001u);                  /* SEM_EXECUTE same */
}

/* ======================================================================
 * Phase 7 COMPUTE_B SEMAPHORE_RELEASE pushbuffer builder
 *
 * Guards the parallel pushbuffer-builder that targets
 * AMPERE_COMPUTE_B's REPORT_SEMAPHORE_* methods at byte offsets
 * 0x158-0x168 (after SET_OBJECT 0xC7C0). Differs from the host
 * builder in:
 *   - Byte offsets (0x158-0x168 vs 0x5C-0x6C)
 *   - OPERATION encoding (RELEASE = 0 here vs 1 on host family)
 *   - STRUCTURE_SIZE field (required, not present on host family)
 *
 * Catches regressions of those three deltas independently via layout,
 * VA-truncation, and zero-payload checks — same scheme as the host
 * builder tests above.
 * ====================================================================== */

static void test_compute_sema_release_pb_layout(void)
{
    printf("== test_compute_sema_release_pb_layout ==\n");
    uint32_t pb[GA10B_COMPUTE_SEMA_RELEASE_PB_DWORDS];
    memset(pb, 0xAB, sizeof(pb));

    uint64_t sem_va  = 0x1ffc010000ULL;
    uint32_t payload = 0x0000CAFEu;

    uint32_t dwords = ga10b_build_compute_sema_release_pushbuffer(
        pb, sem_va, payload, /* flags */ 0u);
    REQUIRE_EQ(dwords, GA10B_COMPUTE_SEMA_RELEASE_PB_DWORDS);

    /* First pair: SET_OBJECT on subch 1 binding AMPERE_COMPUTE_B.
     * NVK pins compute classes to subch 1 in nv_push.h (graphics uses
     * subch 0); nvgpu's validate_class_veid_pbdma rejects the
     * (COMPUTE_B, subch 0, veid>=1) tuple — that was the #273 failure.
     * Literal-dword guards below duplicate the EXPECT_INC_HDR checks
     * so a co-regression of both macros is still caught. Method_id =
     * byte_off/4: 0x00→0x000, 0x158→0x056, 0x15C→0x057, 0x160→0x058,
     * 0x164→0x059, 0x168→0x05A. Subch 1 adds 0x2000 to each. */
    REQUIRE_EQ(pb[0], EXPECT_INC_HDR(1, 1, 0x00u));         /* SET_OBJECT */
    REQUIRE_EQ(pb[0], 0x20012000u);                         /* literal guard */
    REQUIRE_EQ(pb[1], GA10B_AMPERE_COMPUTE_B_CLASS_ID);     /* AMPERE_COMPUTE_B */

    /* Payload, then address, then execute — offsets from clc7c0.h.
     * All on subch 1 to match the SET_OBJECT above. */
    REQUIRE_EQ(pb[2],  EXPECT_INC_HDR(1, 1, 0x158u)); /* SET_REPORT_SEMAPHORE_PAYLOAD_LOWER */
    REQUIRE_EQ(pb[2],  0x20012056u);                  /* literal guard */
    REQUIRE_EQ(pb[3],  0x0000CAFEu);
    REQUIRE_EQ(pb[4],  EXPECT_INC_HDR(1, 1, 0x15Cu)); /* SET_REPORT_SEMAPHORE_PAYLOAD_UPPER */
    REQUIRE_EQ(pb[4],  0x20012057u);                  /* literal guard */
    REQUIRE_EQ(pb[5],  0u);                           /* 32-bit release */
    REQUIRE_EQ(pb[6],  EXPECT_INC_HDR(1, 1, 0x160u)); /* SET_REPORT_SEMAPHORE_ADDRESS_LOWER */
    REQUIRE_EQ(pb[6],  0x20012058u);                  /* literal guard */
    REQUIRE_EQ(pb[7],  0xFC010000u);                  /* VA[31:0] */
    REQUIRE_EQ(pb[8],  EXPECT_INC_HDR(1, 1, 0x164u)); /* SET_REPORT_SEMAPHORE_ADDRESS_UPPER */
    REQUIRE_EQ(pb[8],  0x20012059u);                  /* literal guard */
    REQUIRE_EQ(pb[9],  0x0000001Fu);                  /* VA[39:32] masked to 8 bits */
    REQUIRE_EQ(pb[10], EXPECT_INC_HDR(1, 1, 0x168u)); /* REPORT_SEMAPHORE_EXECUTE */
    REQUIRE_EQ(pb[10], 0x2001205Au);                  /* literal guard */
    /* OPERATION=RELEASE(0) | STRUCTURE_SIZE=ONE_WORD(1<<3). */
    REQUIRE_EQ(pb[11], 0x00000008u);
}

static void test_compute_sema_release_pb_truncates_va_upper(void)
{
    printf("== test_compute_sema_release_pb_truncates_va_upper ==\n");
    uint32_t pb[GA10B_COMPUTE_SEMA_RELEASE_PB_DWORDS];

    /* Same VA-upper-byte mask semantics as the host builder: only
     * VA[39:32] survive. Upper bits of the VA must be masked off by
     * the builder — else a 64-bit pointer with live upper bits would
     * get smuggled into the address register. */
    uint64_t sem_va = 0x1234567890000000ULL;
    ga10b_build_compute_sema_release_pushbuffer(pb, sem_va, 0x11u,
                                                /* flags */ 0u);

    REQUIRE_EQ(pb[7], 0x90000000u);   /* ADDRESS_LOWER = VA[31:0] */
    REQUIRE_EQ(pb[9], 0x00000078u);   /* ADDRESS_UPPER = VA[39:32] only */
}

static void test_compute_sema_release_pb_zero_payload(void)
{
    printf("== test_compute_sema_release_pb_zero_payload ==\n");
    uint32_t pb[GA10B_COMPUTE_SEMA_RELEASE_PB_DWORDS];
    memset(pb, 0xAB, sizeof(pb));

    ga10b_build_compute_sema_release_pushbuffer(pb, 0x2000000000ULL, 0u,
                                                /* flags */ 0u);
    REQUIRE_EQ(pb[0],  EXPECT_INC_HDR(1, 1, 0x00u));    /* SET_OBJECT (subch 1) unchanged */
    REQUIRE_EQ(pb[1],  GA10B_AMPERE_COMPUTE_B_CLASS_ID); /* class unchanged */
    REQUIRE_EQ(pb[3],  0u);                             /* zero payload */
    REQUIRE_EQ(pb[7],  0x00000000u);                    /* VA[31:0] */
    REQUIRE_EQ(pb[9],  0x00000020u);                    /* VA[39:32] = 0x20 */
    REQUIRE_EQ(pb[11], 0x00000008u);                    /* EXECUTE unchanged */
}

/* #838: FLUSH_DISABLE flag flips bit 5 of the EXECUTE word. The
 * pre-launch diagnostic sema in `ga10b_dispatch_v7_pipeline_inline`
 * sets this so the host engine fires the release as soon as it
 * processes the method (no GR-drain wait). All other PB bytes
 * (SET_OBJECT, payload writes, address writes, EXECUTE-header) stay
 * byte-identical to the default flags=0 encoding. */
static void test_compute_sema_release_pb_flush_disable_flag(void)
{
    printf("== test_compute_sema_release_pb_flush_disable_flag ==\n");
    uint32_t pb_default[GA10B_COMPUTE_SEMA_RELEASE_PB_DWORDS];
    uint32_t pb_flush[GA10B_COMPUTE_SEMA_RELEASE_PB_DWORDS];

    uint64_t sem_va  = 0x1ffc010000ULL;
    uint32_t payload = 0xCAFEBABEu;

    ga10b_build_compute_sema_release_pushbuffer(pb_default, sem_va, payload,
                                                /* flags */ 0u);
    ga10b_build_compute_sema_release_pushbuffer(pb_flush,   sem_va, payload,
                                                GA10B_SEMA_FLUSH_DISABLE);

    /* Every dword except pb[11] (EXECUTE bits) is identical. */
    for (int i = 0; i < 11; i++) {
        REQUIRE_EQ(pb_default[i], pb_flush[i]);
    }

    /* Default: OPERATION_RELEASE(0) | STRUCTURE_SIZE_ONE_WORD(1<<3)
     *        = 0x08. */
    REQUIRE_EQ(pb_default[11], 0x00000008u);
    /* FLUSH_DISABLE: above bits + bit 5 (0x20) = 0x28. */
    REQUIRE_EQ(pb_flush[11],   0x00000028u);
}

/* ======================================================================
 * ga10b_build_launch_kernel_pushbuffer (Phase 8 — compute kernel launch)
 *
 * Tests pin the 14-dword dispatch pushbuffer that SLM-OS emits after
 * inheriting a v3 channel handoff. The crucial Ampere-vs-Turing split
 * — SEND_SIGNALING_PCAS2_B at method 0x02C0 with PCAS_ACTION =
 * INVALIDATE_COPY_SCHEDULE (0xA), NOT the Turing-era
 * SEND_SIGNALING_PCAS_B at 0x02BC with {INVALIDATE, SCHEDULE} bits —
 * is pinned by a dedicated test because using the older method on
 * GA10B silently no-ops dispatch (PBDMA consumes the pushbuffer, no
 * dmesg error, kernel never runs). Worth protecting aggressively so
 * a well-meaning unification across arches can't regress it.
 *
 * The INVALIDATE_SHADER_CACHES at pb[10] is also load-bearing: Phase 6
 * hardware verification confirmed that without it, per-dispatch QMD
 * rotation alone leaves shader-side cache staleness across launches
 * on the same channel (intermittent off-by-one disappears only when a
 * `gpu debug on` printf provides incidental delay). The 0x1017
 * data field (INSTRUCTION+LOCKS+FLUSH_DATA+DATA+CONSTANT) is pinned.
 * ====================================================================== */

/* Test-side immediate-header encoder — mirrors the kernel's
 * ga10b_hdr_immd (SEC_OP = 4, 13-bit data at [28:16], subch at
 * [15:13], method_id = byte_off / 4 at [12:0]). Kept independent of
 * the kernel macro so a co-regression of both sides drifting
 * together still fails a literal-dword guard below. */
#define EXPECT_IMMD_HDR(subch, byte_off, data)                         \
    ((4u << 29) | ((uint32_t)(data) << 16) |                           \
     ((uint32_t)(subch) << 13) | (((uint32_t)(byte_off) >> 2) & 0x1FFFu))

/* ======================================================================
 * ga10b_build_compute_drain_sema_release_pushbuffer (#1145/#1338/#1292)
 *
 * The v7 dispatcher's completion signal. A bare REPORT_SEMAPHORE release
 * fired while GR was still busy (NV_PGRAPH_STATUS 0x01242001 at the match
 * on hardware), so an operator-library op could read its output buffer
 * before the kernel wrote it. The drain must come between SET_OBJECT and
 * the release: WAIT_FOR_IDLE first, then the shader data flush, then the
 * five release pairs unchanged.
 * ====================================================================== */

static void test_compute_drain_sema_release_pb_layout(void)
{
    printf("== test_compute_drain_sema_release_pb_layout ==\n");
    uint32_t pb[GA10B_COMPUTE_DRAIN_SEMA_RELEASE_PB_DWORDS + 1];
    memset(pb, 0xAB, sizeof(pb));

    uint64_t sem_va  = 0x1ffc010800ULL;
    uint32_t payload = 0xCAFEDEADu;
    uint32_t dwords = ga10b_build_compute_drain_sema_release_pushbuffer(
        pb, sem_va, payload);
    REQUIRE_EQ(dwords, GA10B_COMPUTE_DRAIN_SEMA_RELEASE_PB_DWORDS);
    REQUIRE_EQ(dwords, 14u);
    REQUIRE_EQ(pb[14], 0xABABABABu);                    /* no overrun */

    REQUIRE_EQ(pb[0], EXPECT_INC_HDR(1, 1, 0x00u));     /* SET_OBJECT */
    REQUIRE_EQ(pb[1], GA10B_AMPERE_COMPUTE_B_CLASS_ID);
    /* WAIT_FOR_IDLE (0x0110), immediate 0, subch 1. */
    REQUIRE_EQ(pb[2], EXPECT_IMMD_HDR(1, 0x0110u, 0));
    REQUIRE_EQ(pb[2], 0x80002044u);                     /* literal guard */
    /* INVALIDATE_SHADER_CACHES (0x021c) = DATA | FLUSH_DATA (0x14). */
    REQUIRE_EQ(GA10B_SHADER_CACHES_DATA_FLUSH, 0x0014u);
    REQUIRE_EQ(pb[3], EXPECT_IMMD_HDR(1, 0x021Cu, 0x0014u));
    REQUIRE_EQ(pb[3], 0x80142087u);                     /* literal guard */

    /* The release that follows is byte-identical to the undrained
     * builder's (flags 0: no FLUSH_DISABLE). */
    uint32_t plain[GA10B_COMPUTE_SEMA_RELEASE_PB_DWORDS];
    ga10b_build_compute_sema_release_pushbuffer(plain, sem_va, payload, 0u);
    for (uint32_t i = 2; i < GA10B_COMPUTE_SEMA_RELEASE_PB_DWORDS; i++) {
        REQUIRE_EQ(pb[i + 2], plain[i]);
    }
    REQUIRE_EQ(pb[5],  payload);
    REQUIRE_EQ(pb[9],  0xFC010800u);                    /* VA[31:0] */
    REQUIRE_EQ(pb[11], 0x0000001Fu);                    /* VA[39:32] */
    REQUIRE_EQ(pb[12], EXPECT_INC_HDR(1, 1, 0x168u));   /* EXECUTE last */
    REQUIRE_EQ(pb[13], 0x00000008u);                    /* RELEASE, ONE_WORD */
}

/* Order matters: the release must be the last method, after the wait. */
static void test_compute_drain_sema_release_pb_wait_before_execute(void)
{
    printf("== test_compute_drain_sema_release_pb_wait_before_execute ==\n");
    uint32_t pb[GA10B_COMPUTE_DRAIN_SEMA_RELEASE_PB_DWORDS];
    ga10b_build_compute_drain_sema_release_pushbuffer(pb, 0x2000000800ULL, 1u);
    int wfi = -1, flush = -1, exec = -1;
    for (int i = 0; i < (int)GA10B_COMPUTE_DRAIN_SEMA_RELEASE_PB_DWORDS; i++) {
        if (pb[i] == EXPECT_IMMD_HDR(1, 0x0110u, 0)) wfi = i;
        if (pb[i] == EXPECT_IMMD_HDR(1, 0x021Cu, 0x0014u)) flush = i;
        if (pb[i] == EXPECT_INC_HDR(1, 1, 0x168u)) exec = i;
    }
    REQUIRE(wfi >= 0 && flush >= 0 && exec >= 0);
    REQUIRE(wfi < flush);
    REQUIRE(flush < exec);
    REQUIRE_EQ(exec, (int)GA10B_COMPUTE_DRAIN_SEMA_RELEASE_PB_DWORDS - 2);
}


static void test_launch_kernel_pb_layout(void)
{
    printf("== test_launch_kernel_pb_layout ==\n");
    uint32_t pb[GA10B_LAUNCH_KERNEL_PB_DWORDS];
    memset(pb, 0xAB, sizeof(pb));

    /* 256 B-aligned QMD VA with non-zero upper bits so the shift tests
     * both halves. qmd_gva = 0x1ffc013000 → qmd_gva >> 8 = 0x1ffc0130. */
    uint64_t qmd_gva = 0x1ffc013000ULL;

    uint32_t dwords = ga10b_build_launch_kernel_pushbuffer(pb, qmd_gva);
    REQUIRE_EQ(dwords, GA10B_LAUNCH_KERNEL_PB_DWORDS);

    /* [0-1] SET_OBJECT binding AMPERE_COMPUTE_B on subch 1. Same shape
     * as the compute-sema builder above; literal-dword guard mirrors. */
    REQUIRE_EQ(pb[0], EXPECT_INC_HDR(1, 1, 0x00u));
    REQUIRE_EQ(pb[0], 0x20012000u);
    REQUIRE_EQ(pb[1], GA10B_AMPERE_COMPUTE_B_CLASS_ID);

    /* [2-4] SET_SHADER_SHARED_MEMORY_WINDOW_A (0x02A0) count=2.
     * Matches nvk_push_dispatch_state_init for cls_compute <
     * HOPPER_COMPUTE_A (window base = 0xfe000000 with upper = 0). */
    REQUIRE_EQ(pb[2], EXPECT_INC_HDR(2, 1, 0x02A0u));
    REQUIRE_EQ(pb[2], 0x200220A8u);
    REQUIRE_EQ(pb[3], 0u);                /* upper 17 bits */
    REQUIRE_EQ(pb[4], 0xFE000000u);       /* shared-mem window base */

    /* [5-7] SET_SHADER_LOCAL_MEMORY_WINDOW_A (0x07B0) count=2.
     * Window base = 0xff000000. */
    REQUIRE_EQ(pb[5], EXPECT_INC_HDR(2, 1, 0x07B0u));
    REQUIRE_EQ(pb[5], 0x200221ECu);
    REQUIRE_EQ(pb[6], 0u);
    REQUIRE_EQ(pb[7], 0xFF000000u);       /* local-mem window base */

    /* [8] INVALIDATE_SKED_CACHES (0x0298) immediate, data=0.
     * [9] INVALIDATE_TEXTURE_HEADER_CACHE_NO_WFI (0x0244) immediate,
     *     data=0 (= LINES_ALL). */
    REQUIRE_EQ(pb[8], EXPECT_IMMD_HDR(1, 0x0298u, 0));
    REQUIRE_EQ(pb[8], 0x800020A6u);
    REQUIRE_EQ(pb[9], EXPECT_IMMD_HDR(1, 0x0244u, 0));
    REQUIRE_EQ(pb[9], 0x80002091u);

    /* [10] INVALIDATE_SHADER_CACHES (0x021c) immediate, data=0x1017
     * (INSTRUCTION+LOCKS+FLUSH_DATA+DATA+CONSTANT all set). Required
     * for cross-launch coherency on the same channel — without this,
     * shader-side caches retain stale entries from the prior dispatch
     * even when the QMD rotates. See section docstring above. */
    REQUIRE_EQ(pb[10], EXPECT_IMMD_HDR(1, 0x021Cu, 0x1017u));
    REQUIRE_EQ(pb[10], 0x90172087u);      /* literal guard */

    /* [11-12] SEND_PCAS_A (0x02B4). Data = qmd_gva >> 8. */
    REQUIRE_EQ(pb[11], EXPECT_INC_HDR(1, 1, 0x02B4u));
    REQUIRE_EQ(pb[11], 0x200120ADu);
    REQUIRE_EQ(pb[12], (uint32_t)(qmd_gva >> 8));
    REQUIRE_EQ(pb[12], 0x1FFC0130u);      /* literal guard */

    /* [13] SEND_SIGNALING_PCAS2_B (0x02C0) immediate, action=0xA.
     * CRITICAL REGRESSION GUARD: this must be PCAS2_B at 0x02C0 with
     * action 0xA (INVALIDATE_COPY_SCHEDULE), NOT PCAS_B at 0x02BC.
     * See this test file's launch-kernel section doc for why. */
    REQUIRE_EQ(pb[13], EXPECT_IMMD_HDR(1, 0x02C0u, 0xA));
    REQUIRE_EQ(pb[13], 0x800A20B0u);
}

static void test_launch_kernel_pb_qmd_shift_lower(void)
{
    printf("== test_launch_kernel_pb_qmd_shift_lower ==\n");
    uint32_t pb[GA10B_LAUNCH_KERNEL_PB_DWORDS];

    /* A QMD VA that fits entirely in the low 32 bits (plus the 8-bit
     * shift). SEND_PCAS_A_QMD_ADDRESS_SHIFTED8 is a 32-bit field, so
     * VAs above (1ULL << 40) cannot be represented — the helper
     * doesn't try, it just stuffs the low 32 of (va >> 8). Test that
     * the 256-byte-aligned zero-upper case works. */
    uint64_t qmd_gva = 0x00000000FEDCBA00ULL;
    ga10b_build_launch_kernel_pushbuffer(pb, qmd_gva);

    REQUIRE_EQ(pb[12], 0x00FEDCBAu);
}

static void test_launch_kernel_pb_qmd_shift_upper(void)
{
    printf("== test_launch_kernel_pb_qmd_shift_upper ==\n");
    uint32_t pb[GA10B_LAUNCH_KERNEL_PB_DWORDS];

    /* QMD VA above 4 GB. SEND_PCAS_A_QMD_ADDRESS_SHIFTED8 is a
     * 32-bit field, so only (va >> 8) & 0xFFFFFFFF survives — upper
     * bits above (1ULL << 40) are silently dropped. Test the 40-bit
     * boundary: 0x0000123456789A00 >> 8 = 0x000000123456789A, which
     * truncates to 0x3456789A when cast to uint32. */
    uint64_t qmd_gva = 0x0000123456789A00ULL;
    ga10b_build_launch_kernel_pushbuffer(pb, qmd_gva);

    REQUIRE_EQ(pb[12], (uint32_t)((qmd_gva >> 8) & 0xFFFFFFFFu));
    REQUIRE_EQ(pb[12], 0x3456789Au);      /* literal guard */
}

static void test_launch_kernel_pb_qmd_shift_at_40bit_boundary(void)
{
    printf("== test_launch_kernel_pb_qmd_shift_at_40bit_boundary ==\n");
    uint32_t pb[GA10B_LAUNCH_KERNEL_PB_DWORDS];

    /* Exactly (1ULL << 40): the first VA whose shifted form doesn't
     * fit in the 32-bit PCAS_A_QMD_ADDRESS_SHIFTED8 field. The
     * highest VA that DOES fit is (1ULL << 40) - 1; after >> 8 that
     * becomes 0xFFFFFFFF (32 bits). (1ULL << 40) >> 8 = 0x100000000
     * overflows uint32 by exactly one bit — the cast to uint32
     * drops that bit and pb[12] reads as zero. Documents the
     * silent-overflow behavior so a future check added to reject
     * out-of-range QMDs has a pre-existing test to contradict. */
    uint64_t qmd_gva = 1ULL << 40;
    ga10b_build_launch_kernel_pushbuffer(pb, qmd_gva);

    REQUIRE_EQ(pb[12], 0u);
}

static void test_launch_kernel_pb_qmd_misalignment_truncates(void)
{
    printf("== test_launch_kernel_pb_qmd_misalignment_truncates ==\n");
    uint32_t pb[GA10B_LAUNCH_KERNEL_PB_DWORDS];

    /* SEND_PCAS_A_QMD_ADDRESS_SHIFTED8 encodes va/256, so the
     * low 8 bits of the QMD VA are lost silently — the builder
     * doesn't assert alignment. Document this by feeding a
     * misaligned VA and checking that only the top bits survive.
     * Real callers must 256 B-align their QMD (the helper's nvmap
     * allocator enforces this via 4 KB page alignment); this test
     * exists so a future alignment assertion (if added) has a
     * pre-existing reminder of the current contract. */
    uint64_t qmd_gva_aligned = 0x1ffc013000ULL;
    uint64_t qmd_gva_misaligned = qmd_gva_aligned | 0xABu;
    ga10b_build_launch_kernel_pushbuffer(pb, qmd_gva_misaligned);

    /* Low 8 bits dropped — result matches the aligned case. */
    REQUIRE_EQ(pb[12], (uint32_t)(qmd_gva_aligned >> 8));
    REQUIRE_EQ(pb[12], 0x1FFC0130u);      /* literal guard */
}

static void test_launch_kernel_pb_idempotent(void)
{
    printf("== test_launch_kernel_pb_idempotent ==\n");
    uint32_t pb1[GA10B_LAUNCH_KERNEL_PB_DWORDS];
    uint32_t pb2[GA10B_LAUNCH_KERNEL_PB_DWORDS];

    /* Same input produces same output. Guards against future
     * refactors that accidentally read stale state (globals, etc.). */
    ga10b_build_launch_kernel_pushbuffer(pb1, 0x1ffc013000ULL);
    memset(pb2, 0xCC, sizeof(pb2));
    ga10b_build_launch_kernel_pushbuffer(pb2, 0x1ffc013000ULL);
    REQUIRE_EQ(memcmp(pb1, pb2, sizeof(pb1)), 0);
}

static void test_launch_kernel_pb_uses_ampere_pcas2_b(void)
{
    printf("== test_launch_kernel_pb_uses_ampere_pcas2_b ==\n");
    uint32_t pb[GA10B_LAUNCH_KERNEL_PB_DWORDS];
    ga10b_build_launch_kernel_pushbuffer(pb, 0x100000000ULL);

    /* Ampere split guard. The dispatch-kick method MUST be
     * SEND_SIGNALING_PCAS2_B (method_id = 0x02C0 / 4 = 0xB0). If a
     * future refactor changes pb[13] to PCAS_B (0x02BC / 4 = 0xAF)
     * or swaps the action to the PCAS_B-style bitfield, GA10B
     * dispatch will silently no-op on hardware. This test shouts
     * about that at build time, not at hardware-debug time. */
    uint32_t pb13 = pb[13];
    uint32_t method_id = pb13 & 0x1FFFu;
    uint32_t sec_op    = (pb13 >> 29) & 0x7u;
    uint32_t data      = (pb13 >> 16) & 0x1FFFu;
    uint32_t subch     = (pb13 >> 13) & 0x7u;

    REQUIRE_EQ(sec_op, 4u);                    /* IMMD opcode */
    REQUIRE_EQ(subch, 1u);                     /* compute subch */
    REQUIRE_EQ(method_id, 0x02C0u / 4u);       /* PCAS2_B, not PCAS_B */
    REQUIRE_EQ(data, 0xAu);                    /* INVALIDATE_COPY_SCHEDULE */
}

/* ======================================================================
 * launch-kernel-with-semaphore pushbuffer layout (#372 + #390 fix)
 * ====================================================================== */

static void test_launch_kernel_with_sema_pb_size(void)
{
    printf("== test_launch_kernel_with_sema_pb_size ==\n");
    /* 14 dwords for the launch_kernel prefix + 10 dwords for the
     * REPORT_SEMAPHORE release tail (5 method headers, each followed
     * by their data dword). 24 total. */
    REQUIRE_EQ(GA10B_LAUNCH_KERNEL_SEMA_PB_DWORDS, 24u);
}

static void test_launch_kernel_with_sema_pb_layout(void)
{
    printf("== test_launch_kernel_with_sema_pb_layout ==\n");
    /* Verify the first 14 dwords are bit-identical to the plain
     * launch_kernel pushbuffer (same QMD), then the 10-dword sema
     * release tail follows. Pin layout so a future refactor of
     * either builder doesn't accidentally desync them. */
    uint32_t pb_plain[GA10B_LAUNCH_KERNEL_PB_DWORDS];
    uint32_t pb_sema[GA10B_LAUNCH_KERNEL_SEMA_PB_DWORDS];

    const uint64_t qmd_va = 0x1ffc02b000ULL;
    const uint64_t sem_va = 0x1ffc08b000ULL;
    const uint32_t payload = 0xCAFEDEADu;

    ga10b_build_launch_kernel_pushbuffer(pb_plain, qmd_va);
    ga10b_build_launch_kernel_with_sema_pushbuffer(
        pb_sema, qmd_va, sem_va, payload);

    /* Prefix matches plain dispatch. */
    REQUIRE_EQ(memcmp(pb_plain, pb_sema, sizeof(pb_plain)), 0);

    /* Tail layout: REPORT_SEMAPHORE_PAYLOAD_LOWER/UPPER,
     * REPORT_SEMAPHORE_ADDRESS_LOWER/UPPER, REPORT_SEMAPHORE_EXECUTE.
     * Method headers are NVC56F_METHOD_HEADER_INC(count=1, subch=1),
     * each followed by a single data dword.
     *
     * Method offsets (bytes, from clc7c0.h):
     *   PAYLOAD_LOWER  = 0x0158 → method_id 0x56
     *   PAYLOAD_UPPER  = 0x015C → method_id 0x57
     *   ADDRESS_LOWER  = 0x0160 → method_id 0x58
     *   ADDRESS_UPPER  = 0x0164 → method_id 0x59
     *   EXECUTE        = 0x0168 → method_id 0x5A
     */
    /* pb[14]: PAYLOAD_LOWER header, pb[15]: payload value */
    REQUIRE_EQ(pb_sema[14] & 0x1FFFu, 0x158u / 4u);  /* method_id */
    REQUIRE_EQ((pb_sema[14] >> 13) & 0x7u, 1u);      /* subch 1 */
    REQUIRE_EQ(pb_sema[15], payload);

    /* pb[16]: PAYLOAD_UPPER header, pb[17]: high payload (0 for 1-word) */
    REQUIRE_EQ(pb_sema[16] & 0x1FFFu, 0x15Cu / 4u);
    REQUIRE_EQ(pb_sema[17], 0u);

    /* pb[18]: ADDRESS_LOWER header, pb[19]: low 32 bits of sem_va */
    REQUIRE_EQ(pb_sema[18] & 0x1FFFu, 0x160u / 4u);
    REQUIRE_EQ(pb_sema[19], (uint32_t)(sem_va & 0xFFFFFFFFu));

    /* pb[20]: ADDRESS_UPPER header, pb[21]: high bits of sem_va */
    REQUIRE_EQ(pb_sema[20] & 0x1FFFu, 0x164u / 4u);
    REQUIRE_EQ(pb_sema[21], (uint32_t)((sem_va >> 32) & 0xFFu));

    /* pb[22]: EXECUTE header, pb[23]: OP=RELEASE | STRUCTURE=ONE_WORD.
     * The exact bits ensure the GPU waits for prior compute to drain,
     * flushes L2, then writes a 32-bit payload (no timestamp). */
    REQUIRE_EQ(pb_sema[22] & 0x1FFFu, 0x168u / 4u);
    /* OP_RELEASE=0 in [4:0]; STRUCTURE_SIZE_ONE_WORD=1 in bit 8 (per
     * clc7c0.h NVC7C0_REPORT_SEMAPHORE_EXECUTE_STRUCTURE_SIZE
     * field [4:3]; ONE_WORD = 1<<3 = 0x8). */
    uint32_t exec = pb_sema[23];
    REQUIRE_EQ(exec & 0x7u, 0u);                     /* OPERATION=RELEASE */
    REQUIRE_EQ((exec >> 3) & 0x3u, 1u);              /* SIZE=ONE_WORD */
}

static void test_launch_kernel_with_sema_pb_idempotent(void)
{
    printf("== test_launch_kernel_with_sema_pb_idempotent ==\n");
    uint32_t pb1[GA10B_LAUNCH_KERNEL_SEMA_PB_DWORDS];
    uint32_t pb2[GA10B_LAUNCH_KERNEL_SEMA_PB_DWORDS];
    memset(pb2, 0xCC, sizeof(pb2));

    ga10b_build_launch_kernel_with_sema_pushbuffer(
        pb1, 0x1ffc013000ULL, 0x1ffc08b000ULL, 0xDEADBEEFu);
    ga10b_build_launch_kernel_with_sema_pushbuffer(
        pb2, 0x1ffc013000ULL, 0x1ffc08b000ULL, 0xDEADBEEFu);
    REQUIRE_EQ(memcmp(pb1, pb2, sizeof(pb1)), 0);
}

static void test_launch_kernel_with_sema_pb_payload_passthrough(void)
{
    printf("== test_launch_kernel_with_sema_pb_payload_passthrough ==\n");
    /* Confirm the caller-supplied payload lands at pb[15] verbatim.
     * The kernel uses 0xCAFEDEAD as the per-op completion payload —
     * if a future refactor masked or transformed the payload, the
     * polling loop would never match. */
    uint32_t pb[GA10B_LAUNCH_KERNEL_SEMA_PB_DWORDS];
    ga10b_build_launch_kernel_with_sema_pushbuffer(
        pb, 0x1ffc013000ULL, 0x1ffc08b000ULL, 0xDEADBEEFu);
    REQUIRE_EQ(pb[15], 0xDEADBEEFu);

    ga10b_build_launch_kernel_with_sema_pushbuffer(
        pb, 0x1ffc013000ULL, 0x1ffc08b000ULL, 0xCAFEDEADu);
    REQUIRE_EQ(pb[15], 0xCAFEDEADu);

    ga10b_build_launch_kernel_with_sema_pushbuffer(
        pb, 0x1ffc013000ULL, 0x1ffc08b000ULL, 0u);
    REQUIRE_EQ(pb[15], 0u);
}

/* ======================================================================
 * Handoff v3 — channel + kernel-launch state
 * ====================================================================== */

static void test_handoff_v7_layout_size(void)
{
    printf("== test_handoff_v7_layout_size ==\n");
    /* Belt-and-suspenders runtime check. The header pins the size
     * with a _Static_assert but a fresh-eyes reader shouldn't have
     * to dig into compile-time errors to discover that v2 was 120,
     * v3 was 192, v4 was 200, v5 was 216, v6 was 232, v7 was 256,
     * v8 (W1 weights pool) was 280, v9 (weights extents) added 16 B
     * → 296, and v10 (per-channel GR ctx, #788 Mode C) added another
     * 16 B → 312. */
    REQUIRE_EQ(sizeof(struct ga10b_channel_handoff), 312u);
}

static void test_handoff_v7_pool_offsets(void)
{
    printf("== test_handoff_v7_pool_offsets ==\n");
    /* v7 appends qmd_pool_* descriptor after pipeline_kind (offset
     * 228, last u32 of v6). Pool descriptor is 24 bytes total. */
    REQUIRE_EQ(offsetof(struct ga10b_channel_handoff, qmd_pool_phys),
               232u);
    REQUIRE_EQ(offsetof(struct ga10b_channel_handoff, qmd_pool_gpu_va),
               240u);
    REQUIRE_EQ(offsetof(struct ga10b_channel_handoff, qmd_pool_size_bytes),
               248u);
    REQUIRE_EQ(offsetof(struct ga10b_channel_handoff, qmd_pool_n_slots),
               252u);
}

static void test_pipeline_op_v7_layout(void)
{
    printf("== test_pipeline_op_v7_layout ==\n");
    /* v7 per-op struct: leading 24 B identical to v6, then 56 B of
     * QMD construction inputs, then a 16 B v7.1 tail (shader_phys +
     * shader_size_bytes + pad) added so SLM-OS can reserve the
     * shader's pages without walking GMMU from inst_block_phys.
     * Total 96 B per op. Both Linux helper and SLM-OS depend on the
     * field offsets — silent reorder would make SLM-OS read e.g.
     * block_x where it expects grid_x. */
    REQUIRE_EQ(sizeof(struct ga10b_pipeline_op_v7), 96u);
    /* v6-compatible prefix */
    REQUIRE_EQ(offsetof(struct ga10b_pipeline_op_v7, qmd_gpu_va), 0u);
    REQUIRE_EQ(offsetof(struct ga10b_pipeline_op_v7, output_phys), 8u);
    REQUIRE_EQ(offsetof(struct ga10b_pipeline_op_v7, expected_payload), 16u);
    REQUIRE_EQ(offsetof(struct ga10b_pipeline_op_v7, flags), 20u);
    /* v7 additions */
    REQUIRE_EQ(offsetof(struct ga10b_pipeline_op_v7, shader_gpu_va), 24u);
    REQUIRE_EQ(offsetof(struct ga10b_pipeline_op_v7, cbuf_gpu_va), 32u);
    REQUIRE_EQ(offsetof(struct ga10b_pipeline_op_v7, register_count_v), 40u);
    REQUIRE_EQ(offsetof(struct ga10b_pipeline_op_v7, grid_x), 44u);
    REQUIRE_EQ(offsetof(struct ga10b_pipeline_op_v7, grid_y), 48u);
    REQUIRE_EQ(offsetof(struct ga10b_pipeline_op_v7, grid_z), 52u);
    REQUIRE_EQ(offsetof(struct ga10b_pipeline_op_v7, block_x), 56u);
    REQUIRE_EQ(offsetof(struct ga10b_pipeline_op_v7, block_y), 60u);
    REQUIRE_EQ(offsetof(struct ga10b_pipeline_op_v7, block_z), 64u);
    REQUIRE_EQ(offsetof(struct ga10b_pipeline_op_v7, smem_size_bytes), 68u);
    REQUIRE_EQ(offsetof(struct ga10b_pipeline_op_v7, slm_size_bytes), 72u);
    REQUIRE_EQ(offsetof(struct ga10b_pipeline_op_v7, barrier_count), 76u);
}

static void test_handoff_v6_input_buf_offsets(void)
{
    printf("== test_handoff_v6_input_buf_offsets ==\n");
    /* v6 extends v5 with input_buf_phys + input_buf_size at offsets
     * 216 / 224. SLM-OS's slm_gpu_set_mnist_input writes user-
     * supplied bytes to input_buf_phys with cache_clean. */
    REQUIRE_EQ(offsetof(struct ga10b_channel_handoff, input_buf_phys),
               216u);
    REQUIRE_EQ(offsetof(struct ga10b_channel_handoff, input_buf_size),
               224u);
}

/* ======================================================================
 * ga10b_bringup_set_input{,_fill} — exercises the runtime-input write
 * path against a synthetic g_handoff. The harness exposes g_handoff
 * non-static under SLM_HOST_HARNESS so the test can plumb a CPU-
 * addressable buffer in without simulating the full Phase-6 inherit.
 * ====================================================================== */

extern struct ga10b_channel_handoff g_handoff;

static void test_set_input_rejects_null_b(void)
{
    printf("== test_set_input_rejects_null_b ==\n");
    char src[16] = {0};
    REQUIRE_EQ(ga10b_bringup_set_input(NULL, src, sizeof(src)), -3);
    REQUIRE_EQ(ga10b_bringup_set_input_fill(NULL, 0u, 0u), -3);
}

static void test_set_input_rejects_null_bytes(void)
{
    printf("== test_set_input_rejects_null_bytes ==\n");
    struct ga10b_bringup b = (struct ga10b_bringup){0};
    /* set_input only — set_input_fill has no `bytes` arg. */
    REQUIRE_EQ(ga10b_bringup_set_input(&b, NULL, 16), -3);
}

static void test_set_input_rejects_no_handoff(void)
{
    printf("== test_set_input_rejects_no_handoff ==\n");
    /* Phys = 0 in the handoff means "no v6 handoff loaded" — should
     * return -1 regardless of what the caller passed. */
    g_handoff.input_buf_phys = 0u;
    g_handoff.input_buf_size = 0u;
    struct ga10b_bringup b = (struct ga10b_bringup){0};
    char src[16] = {0};
    REQUIRE_EQ(ga10b_bringup_set_input(&b, src, sizeof(src)), -1);
    REQUIRE_EQ(ga10b_bringup_set_input_fill(&b, 0x3F800000u, 4u), -1);
}

static void test_set_input_writes_bytes(void)
{
    printf("== test_set_input_writes_bytes ==\n");
    /* Plumb a stack buffer in as the "GPU input" — host harness uses
     * identity mapping (phys == VA) so this is sound. */
    uint8_t backing[64];
    memset(backing, 0xAB, sizeof(backing));
    g_handoff.input_buf_phys = (uint64_t)(uintptr_t)backing;
    g_handoff.input_buf_size = (uint32_t)sizeof(backing);

    struct ga10b_bringup b = (struct ga10b_bringup){0};
    static const uint8_t payload[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    int rc = ga10b_bringup_set_input(&b, payload, sizeof(payload));
    REQUIRE_EQ(rc, (int)sizeof(payload));
    for (size_t i = 0; i < sizeof(payload); i++) {
        REQUIRE_EQ(backing[i], payload[i]);
    }
    /* Tail beyond `cap` must be untouched. */
    for (size_t i = sizeof(payload); i < sizeof(backing); i++) {
        REQUIRE_EQ(backing[i], 0xAB);
    }

    g_handoff.input_buf_phys = 0u;
    g_handoff.input_buf_size = 0u;
}

static void test_set_input_rejects_oversize_cap(void)
{
    printf("== test_set_input_rejects_oversize_cap ==\n");
    uint8_t backing[16] = {0};
    g_handoff.input_buf_phys = (uint64_t)(uintptr_t)backing;
    g_handoff.input_buf_size = (uint32_t)sizeof(backing);

    struct ga10b_bringup b = (struct ga10b_bringup){0};
    uint8_t payload[32] = {0};
    /* cap > input_buf_size → -2 with no write. */
    REQUIRE_EQ(ga10b_bringup_set_input(&b, payload, sizeof(payload)), -2);
    for (size_t i = 0; i < sizeof(backing); i++) {
        REQUIRE_EQ(backing[i], 0u);
    }

    g_handoff.input_buf_phys = 0u;
    g_handoff.input_buf_size = 0u;
}

static void test_set_input_fill_writes_pattern(void)
{
    printf("== test_set_input_fill_writes_pattern ==\n");
    uint32_t backing[8];
    memset(backing, 0, sizeof(backing));
    g_handoff.input_buf_phys = (uint64_t)(uintptr_t)backing;
    g_handoff.input_buf_size = (uint32_t)sizeof(backing);

    struct ga10b_bringup b = (struct ga10b_bringup){0};
    /* Splat 4 copies of the +1.0f bit pattern. */
    int rc = ga10b_bringup_set_input_fill(&b, 0x3F800000u, 4u);
    REQUIRE_EQ(rc, 16);   /* 4 floats × 4 bytes */
    for (uint32_t i = 0; i < 4u; i++) {
        REQUIRE_EQ(backing[i], 0x3F800000u);
    }
    /* Tail beyond n_floats must be untouched. */
    for (uint32_t i = 4u; i < 8u; i++) {
        REQUIRE_EQ(backing[i], 0u);
    }

    g_handoff.input_buf_phys = 0u;
    g_handoff.input_buf_size = 0u;
}

static void test_set_input_fill_rejects_oversize(void)
{
    printf("== test_set_input_fill_rejects_oversize ==\n");
    uint32_t backing[4] = {0};
    g_handoff.input_buf_phys = (uint64_t)(uintptr_t)backing;
    g_handoff.input_buf_size = (uint32_t)sizeof(backing);

    struct ga10b_bringup b = (struct ga10b_bringup){0};
    /* 8 floats × 4 = 32 bytes > 16-byte buffer → -2 with no write. */
    REQUIRE_EQ(ga10b_bringup_set_input_fill(&b, 0xDEADBEEFu, 8u), -2);
    for (uint32_t i = 0; i < 4u; i++) {
        REQUIRE_EQ(backing[i], 0u);
    }
    /* Boundary case: exactly capacity is allowed. */
    int rc = ga10b_bringup_set_input_fill(&b, 0x12345678u, 4u);
    REQUIRE_EQ(rc, 16);
    for (uint32_t i = 0; i < 4u; i++) {
        REQUIRE_EQ(backing[i], 0x12345678u);
    }

    g_handoff.input_buf_phys = 0u;
    g_handoff.input_buf_size = 0u;
}

static void test_pipeline_op_layout(void)
{
    printf("== test_pipeline_op_layout ==\n");
    /* Per-op struct is wire-format shared between Linux helper and
     * SLM-OS — same byte layout must be visible from both sides. */
    REQUIRE_EQ(sizeof(struct ga10b_pipeline_op), 24u);
    REQUIRE_EQ(offsetof(struct ga10b_pipeline_op, qmd_gpu_va), 0u);
    REQUIRE_EQ(offsetof(struct ga10b_pipeline_op, output_phys), 8u);
    REQUIRE_EQ(offsetof(struct ga10b_pipeline_op, expected_payload), 16u);
    REQUIRE_EQ(offsetof(struct ga10b_pipeline_op, flags), 20u);
}

static void test_handoff_v5_pipeline_offsets(void)
{
    printf("== test_handoff_v5_pipeline_offsets ==\n");
    /* The v5 pipeline pointer + count must extend the v4 layout
     * without disturbing the existing fields. */
    REQUIRE_EQ(offsetof(struct ga10b_channel_handoff, pipeline_n_ops),
               200u);
    REQUIRE_EQ(offsetof(struct ga10b_channel_handoff, pipeline_ops_phys),
               208u);
}

static void test_handoff_v4_expected_payload_offset(void)
{
    printf("== test_handoff_v4_expected_payload_offset ==\n");
    /* Pinned by _Static_assert at compile time but worth surfacing
     * at runtime: the Linux helper and SLM-OS both byte-index into
     * the struct; a silent reorder that preserved sizeof would
     * cause SLM-OS to poll for the wrong value. */
    REQUIRE_EQ(offsetof(struct ga10b_channel_handoff,
                        expected_payload), 192u);
}

/* --- Payload-selection fallback (v3 → 0xCAFE, v4 → per-kernel) --- */

static void test_pick_launch_payload_v3_uses_fallback(void)
{
    printf("== test_pick_launch_payload_v3_uses_fallback ==\n");
    /* v3 handoffs (pre-matmul era) don't carry expected_payload.
     * The field is unused memory on the wire, so its value must
     * not leak into the poll target — the caller-supplied fallback
     * is the only correct answer. */
    struct ga10b_channel_handoff h;
    fill_valid_handoff(&h);
    h.version          = 3;
    h.expected_payload = 0x12345678u;  /* garbage — must be ignored */
    REQUIRE_EQ(ga10b_pick_launch_payload(&h, 0xCAFEu), 0xCAFEu);
}

static void test_pick_launch_payload_v4_zero_uses_fallback(void)
{
    printf("== test_pick_launch_payload_v4_zero_uses_fallback ==\n");
    /* v4 handoffs where the helper didn't populate expected_payload
     * (e.g. write_cafe routed through the new code path) must still
     * poll for the legacy 0xCAFE constant — otherwise the SLM-OS
     * nvgpu launch-kernel would time out waiting for zero. */
    struct ga10b_channel_handoff h;
    fill_valid_handoff(&h);
    h.version          = 4;
    h.expected_payload = 0u;
    REQUIRE_EQ(ga10b_pick_launch_payload(&h, 0xCAFEu), 0xCAFEu);
}

static void test_pick_launch_payload_v4_uses_field(void)
{
    printf("== test_pick_launch_payload_v4_uses_field ==\n");
    /* The main v4 use case: dot4 sets 300, matmul4x4 sets 30, etc.
     * Any non-zero value the helper wrote must flow through. */
    struct ga10b_channel_handoff h;
    fill_valid_handoff(&h);
    h.version          = 4;

    h.expected_payload = 300u;  /* dot4 */
    REQUIRE_EQ(ga10b_pick_launch_payload(&h, 0xCAFEu), 300u);

    h.expected_payload = 30u;   /* matmul4x4 Gram diagonal C[0][0] */
    REQUIRE_EQ(ga10b_pick_launch_payload(&h, 0xCAFEu), 30u);

    h.expected_payload = 0xDEADBEEFu;  /* arbitrary non-zero */
    REQUIRE_EQ(ga10b_pick_launch_payload(&h, 0xCAFEu), 0xDEADBEEFu);
}

static void test_pick_launch_payload_future_version_uses_field(void)
{
    printf("== test_pick_launch_payload_future_version_uses_field ==\n");
    /* A v5 handoff that preserves the v4 expected_payload field
     * (the normal forward-compatible extension pattern) should be
     * treated like v4: non-zero field takes precedence over the
     * fallback. The `version >= 4` predicate guarantees this. */
    struct ga10b_channel_handoff h;
    fill_valid_handoff(&h);
    h.version          = 5;
    h.expected_payload = 42u;
    REQUIRE_EQ(ga10b_pick_launch_payload(&h, 0xCAFEu), 42u);
}

static void test_handoff_validate_v3_accepted(void)
{
    printf("== test_handoff_validate_v3_accepted ==\n");
    struct ga10b_channel_handoff h;

    /* Both v2 and v3 are valid channel-inherit handoffs. Phase 8
     * (launch_kernel) gates on version at dispatch time. */
    fill_valid_handoff(&h);
    h.version = 2;
    REQUIRE_EQ(ga10b_validate_handoff(&h), 0);

    h.version = 3;
    /* Populate v3 extension fields — the validator doesn't inspect
     * them but a realistic v3 handoff has them filled. */
    h.shader_phys   = 0x1c0010000ULL;
    h.shader_gpu_va = 0x1ffc010000ULL;
    h.cbuf_phys     = 0x1c0011000ULL;
    h.cbuf_gpu_va   = 0x1ffc011000ULL;
    h.qmd_phys      = 0x1c0013000ULL;
    h.qmd_gpu_va    = 0x1ffc013000ULL;
    h.output_phys   = 0x1c0012000ULL;
    h.output_gpu_va = 0x1ffc012000ULL;
    h.shader_size   = 640u;
    h.cbuf_size     = 512u;
    REQUIRE_EQ(ga10b_validate_handoff(&h), 0);

    /* v3 with zeroed extension fields also passes validation —
     * Phase 8 will reject at dispatch time via its own zero-check. */
    h.shader_phys = 0;
    h.shader_gpu_va = 0;
    h.qmd_gpu_va = 0;
    h.output_phys = 0;
    REQUIRE_EQ(ga10b_validate_handoff(&h), 0);
}

static void test_handoff_validate_null_addresses(void)
{
    printf("== test_handoff_validate_null_addresses ==\n");
    struct ga10b_channel_handoff h;

    /* Each of the 4 physical addresses must be non-zero. */
    fill_valid_handoff(&h); h.userd_phys = 0;
    REQUIRE_EQ(ga10b_validate_handoff(&h), -1);

    fill_valid_handoff(&h); h.gpfifo_phys = 0;
    REQUIRE_EQ(ga10b_validate_handoff(&h), -1);

    fill_valid_handoff(&h); h.pushbuf_phys = 0;
    REQUIRE_EQ(ga10b_validate_handoff(&h), -1);

    fill_valid_handoff(&h); h.semaphore_phys = 0;
    REQUIRE_EQ(ga10b_validate_handoff(&h), -1);
}

static void test_handoff_validate_gpfifo_entries(void)
{
    printf("== test_handoff_validate_gpfifo_entries ==\n");
    struct ga10b_channel_handoff h;

    /* Zero entries rejected. */
    fill_valid_handoff(&h); h.gpfifo_entries = 0;
    REQUIRE_EQ(ga10b_validate_handoff(&h), -1);

    /* Non-power-of-2 rejected (3, 5, 6, 7, 1000). */
    fill_valid_handoff(&h); h.gpfifo_entries = 3;
    REQUIRE_EQ(ga10b_validate_handoff(&h), -1);
    h.gpfifo_entries = 5;
    REQUIRE_EQ(ga10b_validate_handoff(&h), -1);
    h.gpfifo_entries = 7;
    REQUIRE_EQ(ga10b_validate_handoff(&h), -1);
    h.gpfifo_entries = 1000;
    REQUIRE_EQ(ga10b_validate_handoff(&h), -1);

    /* Small powers of 2 accepted. */
    h.gpfifo_entries = 1;
    REQUIRE_EQ(ga10b_validate_handoff(&h), 0);
    h.gpfifo_entries = 2;
    REQUIRE_EQ(ga10b_validate_handoff(&h), 0);
    h.gpfifo_entries = 16;
    REQUIRE_EQ(ga10b_validate_handoff(&h), 0);
    h.gpfifo_entries = 2048;
    REQUIRE_EQ(ga10b_validate_handoff(&h), 0);
}

/* ga10b_next_gp_put pins the wraparound semantics that PBDMA expects.
 * The unmasked form (`cur + 1`, no `& mask`) regressed the GA10B
 * channel after the GPFIFO ring shrank from 1024 to 512 entries to fit
 * one contiguous IOVMM page (#601): once gp_put hit gpfifo_entries,
 * USERD reads disagreed with PBDMA's internal counter and `GP_GET
 * didn't advance` on every subsequent submit. Both kernel-side
 * (`ga10b_submit_and_poll` in ga10b_bringup.c) and helper-side
 * (`gpu_submit_and_poll` in scripts/gpu-launch-common.c) call this
 * inline now; the test exercises the function directly so a future
 * refactor that replaces the callers can't silently regress the wrap. */
static void test_next_gp_put_wraps_at_ring_boundary(void)
{
    printf("== test_next_gp_put_wraps_at_ring_boundary ==\n");

    /* 512-entry ring (the post-#601 value): index 511 → 0, not 512. */
    REQUIRE_EQ(ga10b_next_gp_put(0u,   512u), 1u);
    REQUIRE_EQ(ga10b_next_gp_put(1u,   512u), 2u);
    REQUIRE_EQ(ga10b_next_gp_put(510u, 512u), 511u);
    REQUIRE_EQ(ga10b_next_gp_put(511u, 512u), 0u);

    /* The original wedge: cur = entries - 1 must NOT yield entries. */
    REQUIRE(ga10b_next_gp_put(511u, 512u) != 512u);

    /* Other power-of-two rings round-trip cleanly across the boundary. */
    REQUIRE_EQ(ga10b_next_gp_put(1023u, 1024u), 0u);
    REQUIRE_EQ(ga10b_next_gp_put(1u,    2u),    0u);
    REQUIRE_EQ(ga10b_next_gp_put(0u,    2u),    1u);
    REQUIRE_EQ(ga10b_next_gp_put(15u,   16u),   0u);

    /* Even an out-of-range cur value gets re-masked into the ring,
     * so a stale read can't push gp_put past the boundary. */
    REQUIRE_EQ(ga10b_next_gp_put(512u,  512u),  1u);
    REQUIRE_EQ(ga10b_next_gp_put(1023u, 512u),  0u);

    /* Documented contract: caller MUST validate gpfifo_entries via
     * ga10b_validate_handoff (which rejects 0 / non-power-of-two)
     * before calling this. The helper is a one-line `(cur+1) & mask`
     * with no defensive check — the cases below pin the
     * garbage-in/garbage-out behaviour so a future "let's add a
     * check" refactor doesn't quietly start panicking. */
    /* gpfifo_entries == 0: mask underflows to 0xFFFFFFFF, masking is
     * a no-op, result is cur+1. */
    REQUIRE_EQ(ga10b_next_gp_put(0u,    0u),    1u);
    REQUIRE_EQ(ga10b_next_gp_put(42u,   0u),    43u);
    /* Non-power-of-two: mask is just (entries - 1), which still
     * masks but produces ring-incoherent indices — caller's bug. */
    REQUIRE_EQ(ga10b_next_gp_put(0u,    3u),    0u);   /* (0+1) & 0b10 = 0 */
    REQUIRE_EQ(ga10b_next_gp_put(2u,    3u),    2u);   /* (2+1) & 0b10 = 2 */
    REQUIRE_EQ(ga10b_next_gp_put(0u,    5u),    0u);   /* (0+1) & 0b100 = 0 */
}

/* ======================================================================
 * #1029: boot-time PMM reservation covers every pipeline kind
 * ====================================================================== */

/* Number of recorded reserves whose base equals `phys`. */
static unsigned reserves_at(uint64_t phys)
{
    unsigned n = 0;
    for (size_t i = 0; i < g_n_reserves; i++) {
        if (g_reserves[i].phys == phys) n++;
    }
    return n;
}

/* Plant a valid handoff of `kind` at page `page` whose channel buffers
 * and inst block sit at a kind-specific fake phys (never dereferenced
 * by the reserve path except the GR-ctx extents array). */
static void plant_reservable_handoff(uint32_t *buf, size_t page,
                                     uint32_t kind, uint64_t extents_phys,
                                     uint32_t n_extents)
{
    struct ga10b_channel_handoff h;
    fill_valid_handoff(&h);
    uint64_t base = 0x150000000ULL + (uint64_t)kind * 0x1000000ULL;
    h.version         = 6;
    h.pipeline_kind   = kind;
    h.userd_phys      = base + 0x0000;
    h.gpfifo_phys     = base + 0x1000;
    h.pushbuf_phys    = base + 0x10000;
    h.semaphore_phys  = base + 0x20000;
    h.inst_block_phys = base + 0x30000;
    h.gr_ctx_extents_phys = extents_phys;
    h.gr_ctx_n_extents    = n_extents;
    memcpy((char *)buf + page * 4096, &h, sizeof(h));
}

static void test_reserve_all_kinds_covers_eviction_and_sched(void)
{
    printf("== test_reserve_all_kinds_covers_eviction_and_sched ==\n");
    uint32_t *buf;
    struct ga10b_phys_extent *ext;
    if (posix_memalign((void **)&buf, 4096, 65536) != 0 ||
        posix_memalign((void **)&ext, 4096, 4096) != 0) {
        REQUIRE(0 && "posix_memalign");
        return;
    }
    memset(buf, 0, 65536);
    memset(ext, 0, 4096);
    /* The eviction producer publishes two GR-ctx extents. */
    ext[0].phys = 0x160400000ULL; ext[0].n_pages = 8;
    ext[1].phys = 0x160500000ULL; ext[1].n_pages = 1;
    uint64_t ext_phys = (uint64_t)(uintptr_t)ext;

    plant_reservable_handoff(buf, 1, GA10B_PIPELINE_KIND_MNIST, 0, 0);
    plant_reservable_handoff(buf, 4, GA10B_PIPELINE_KIND_SCHED_MLP, 0, 0);
    plant_reservable_handoff(buf, 8, GA10B_PIPELINE_KIND_EVICTION_QNET,
                             ext_phys, 2);

    uint64_t start = (uint64_t)(uintptr_t)buf;
    uint64_t mnist_inst = 0x150000000ULL + 0x30000;
    g_n_reserves = 0;
    uint32_t mask = ga10b_reserve_handoffs_in_range(start, start + 65536,
                                                    4096, mnist_inst);
    REQUIRE_EQ(mask, 0x7u);

    for (uint32_t kind = 0; kind < GA10B_PIPELINE_KIND_COUNT; kind++) {
        uint64_t base = 0x150000000ULL + (uint64_t)kind * 0x1000000ULL;
        REQUIRE_EQ(reserves_at(base + 0x0000), 1);   /* userd */
        REQUIRE_EQ(reserves_at(base + 0x1000), 1);   /* gpfifo */
        REQUIRE_EQ(reserves_at(base + 0x10000), 1);  /* pushbuf */
        REQUIRE_EQ(reserves_at(base + 0x20000), 1);  /* sem */
    }
    /* Each handoff page itself is pinned. */
    REQUIRE_EQ(reserves_at(start + 1 * 4096), 1);
    REQUIRE_EQ(reserves_at(start + 4 * 4096), 1);
    REQUIRE_EQ(reserves_at(start + 8 * 4096), 1);
    /* Non-resident channels get their own inst block reserved; the
     * resident one (already covered by the FECS_CURRENT_CTX pass) is
     * not reserved twice. */
    REQUIRE_EQ(reserves_at(mnist_inst), 0);
    REQUIRE_EQ(reserves_at(0x151000000ULL + 0x30000), 1);
    REQUIRE_EQ(reserves_at(0x152000000ULL + 0x30000), 1);
    /* The eviction handoff's GR-ctx extents and their array page. */
    REQUIRE_EQ(reserves_at(ext_phys), 1);
    REQUIRE_EQ(reserves_at(0x160400000ULL), 1);
    REQUIRE_EQ(reserves_at(0x160500000ULL), 1);
    free(ext);
    free(buf);
    /* Leave no boot-scan record behind for later tests (#1037). */
    ga10b_boot_handoff_reset_for_test();
}

static void test_reserve_all_kinds_eviction_only(void)
{
    printf("== test_reserve_all_kinds_eviction_only ==\n");
    uint32_t *buf;
    if (posix_memalign((void **)&buf, 4096, 65536) != 0) {
        REQUIRE(0 && "posix_memalign");
        return;
    }
    memset(buf, 0, 65536);
    /* `slmos-kexec --no-helper`: only the eviction producer staged.
     * Before #1029 nothing beyond the resident inst block was
     * reserved in this configuration. */
    plant_reservable_handoff(buf, 2, GA10B_PIPELINE_KIND_EVICTION_QNET,
                             0, 0);
    uint64_t start = (uint64_t)(uintptr_t)buf;
    uint64_t evict_inst = 0x152000000ULL + 0x30000;
    g_n_reserves = 0;
    uint32_t mask = ga10b_reserve_handoffs_in_range(start, start + 65536,
                                                    4096, evict_inst);
    REQUIRE_EQ(mask, 1u << GA10B_PIPELINE_KIND_EVICTION_QNET);
    REQUIRE_EQ(reserves_at(0x152000000ULL), 1);          /* userd */
    REQUIRE_EQ(reserves_at(0x152000000ULL + 0x10000), 1); /* pushbuf */
    REQUIRE_EQ(reserves_at(evict_inst), 0);  /* resident, not doubled */
    free(buf);
    /* Leave no boot-scan record behind for later tests (#1037). */
    ga10b_boot_handoff_reset_for_test();
}

/* The single-pass scan must pick, per kind, the same handoff the
 * bringup path's per-kind scanner inherits: the first one passing
 * validation. Plants a magic-only (invalid) page and two valid
 * eviction handoffs; only the first valid one may be reserved. */
static void test_reserve_all_kinds_picks_first_valid_per_kind(void)
{
    printf("== test_reserve_all_kinds_picks_first_valid_per_kind ==\n");
    uint32_t *buf;
    if (posix_memalign((void **)&buf, 4096, 65536) != 0) {
        REQUIRE(0 && "posix_memalign");
        return;
    }
    memset(buf, 0, 65536);
    buf[1 * 1024] = GA10B_CHANNEL_HANDOFF_MAGIC;  /* page 1: magic, invalid */
    plant_reservable_handoff(buf, 3, GA10B_PIPELINE_KIND_EVICTION_QNET, 0, 0);
    /* A second, later eviction handoff with different buffers. */
    struct ga10b_channel_handoff later;
    memcpy(&later, (char *)buf + 3 * 4096, sizeof(later));
    later.userd_phys = 0x170000000ULL;
    memcpy((char *)buf + 6 * 4096, &later, sizeof(later));

    uint64_t start = (uint64_t)(uintptr_t)buf;
    uint64_t end   = start + 65536;
    REQUIRE_EQ(ga10b_find_handoff_of_kind_in_range(start, end, 4096,
                                GA10B_PIPELINE_KIND_EVICTION_QNET),
               start + 3 * 4096);

    g_n_reserves = 0;
    uint32_t mask = ga10b_reserve_handoffs_in_range(start, end, 4096, 0);
    REQUIRE_EQ(mask, 1u << GA10B_PIPELINE_KIND_EVICTION_QNET);
    REQUIRE_EQ(reserves_at(start + 3 * 4096), 1);   /* first valid */
    REQUIRE_EQ(reserves_at(start + 6 * 4096), 0);   /* later duplicate */
    REQUIRE_EQ(reserves_at(start + 1 * 4096), 0);   /* invalid magic page */
    REQUIRE_EQ(reserves_at(0x152000000ULL), 1);     /* first's userd */
    REQUIRE_EQ(reserves_at(0x170000000ULL), 0);     /* later's userd */
    free(buf);
    /* Leave no boot-scan record behind for later tests (#1037). */
    ga10b_boot_handoff_reset_for_test();
}

/* With no resident channel captured (FECS_CURRENT_CTX skipped, e.g.
 * a --gpu-suspend kexec), every handoff's own inst block is reserved. */
static void test_reserve_all_kinds_no_resident_reserves_every_inst(void)
{
    printf("== test_reserve_all_kinds_no_resident_reserves_every_inst ==\n");
    uint32_t *buf;
    if (posix_memalign((void **)&buf, 4096, 65536) != 0) {
        REQUIRE(0 && "posix_memalign");
        return;
    }
    memset(buf, 0, 65536);
    plant_reservable_handoff(buf, 1, GA10B_PIPELINE_KIND_MNIST, 0, 0);
    plant_reservable_handoff(buf, 2, GA10B_PIPELINE_KIND_SCHED_MLP, 0, 0);
    plant_reservable_handoff(buf, 5, GA10B_PIPELINE_KIND_EVICTION_QNET, 0, 0);
    uint64_t start = (uint64_t)(uintptr_t)buf;
    g_n_reserves = 0;
    REQUIRE_EQ(ga10b_reserve_handoffs_in_range(start, start + 65536,
                                               4096, 0), 0x7u);
    for (uint32_t kind = 0; kind < GA10B_PIPELINE_KIND_COUNT; kind++) {
        uint64_t base = 0x150000000ULL + (uint64_t)kind * 0x1000000ULL;
        REQUIRE_EQ(reserves_at(base + 0x30000), 1);
    }
    free(buf);
    /* Leave no boot-scan record behind for later tests (#1037). */
    ga10b_boot_handoff_reset_for_test();
}

static void test_reserve_all_kinds_none_found(void)
{
    printf("== test_reserve_all_kinds_none_found ==\n");
    uint32_t *buf;
    if (posix_memalign((void **)&buf, 4096, 65536) != 0) {
        REQUIRE(0 && "posix_memalign");
        return;
    }
    memset(buf, 0, 65536);
    uint64_t start = (uint64_t)(uintptr_t)buf;
    g_n_reserves = 0;
    REQUIRE_EQ(ga10b_reserve_handoffs_in_range(start, start + 65536,
                                               4096, 0), 0);
    REQUIRE_EQ(g_n_reserves, 0);
    free(buf);
    /* Leave no boot-scan record behind for later tests (#1037). */
    ga10b_boot_handoff_reset_for_test();
}

/* #1037: channel bring-up uses the boot scan's per-kind record instead
 * of re-walking DRAM under the IRQs-masked dispatch lock, and falls
 * back to the scan when the record no longer validates. */
static void test_resolve_handoff_prefers_boot_record(void)
{
    printf("== test_resolve_handoff_prefers_boot_record ==\n");
    uint32_t *buf;
    if (posix_memalign((void **)&buf, 4096, 65536) != 0) {
        REQUIRE(0 && "posix_memalign");
        return;
    }
    memset(buf, 0, 65536);
    plant_reservable_handoff(buf, 1, GA10B_PIPELINE_KIND_MNIST, 0, 0);
    plant_reservable_handoff(buf, 4, GA10B_PIPELINE_KIND_SCHED_MLP, 0, 0);
    plant_reservable_handoff(buf, 8, GA10B_PIPELINE_KIND_EVICTION_QNET, 0, 0);
    plant_reservable_handoff(buf, 12, GA10B_PIPELINE_KIND_EVICTION_QNET, 0, 0);
    uint64_t start = (uint64_t)(uintptr_t)buf;
    uint64_t end = start + 65536;
    bool from_boot = true;

    /* No boot scan yet: the resolver walks the given range. */
    ga10b_boot_handoff_reset_for_test();
    REQUIRE(!ga10b_boot_handoff_scan_ran());
    REQUIRE_EQ(ga10b_resolve_handoff_of_kind(
                   GA10B_PIPELINE_KIND_EVICTION_QNET, start, end, 4096,
                   &from_boot),
               start + 8 * 4096);
    REQUIRE(!from_boot);

    g_n_reserves = 0;
    REQUIRE_EQ(ga10b_reserve_handoffs_in_range(start, end, 4096, 0), 0x7u);
    REQUIRE(ga10b_boot_handoff_scan_ran());

    /* Boot scan keeps the first handoff of each kind. */
    REQUIRE_EQ(ga10b_boot_handoff_phys(GA10B_PIPELINE_KIND_MNIST),
               start + 1 * 4096);
    REQUIRE_EQ(ga10b_boot_handoff_phys(GA10B_PIPELINE_KIND_EVICTION_QNET),
               start + 8 * 4096);
    REQUIRE_EQ(ga10b_boot_handoff_phys(GA10B_PIPELINE_KIND_COUNT), 0);

    /* Record answers with an empty range, i.e. no walk. */
    from_boot = false;
    REQUIRE_EQ(ga10b_resolve_handoff_of_kind(GA10B_PIPELINE_KIND_SCHED_MLP,
                                             0, 0, 4096, &from_boot),
               start + 4 * 4096);
    REQUIRE(from_boot);

    /* Record no longer valid (magic gone): reported missing, not
     * replaced by the later, unreserved one at page 12. */
    buf[8 * 1024] = 0;
    REQUIRE_EQ(ga10b_resolve_handoff_of_kind(
                   GA10B_PIPELINE_KIND_EVICTION_QNET, start, end, 4096,
                   &from_boot),
               0);
    REQUIRE(from_boot);

    /* Record re-tagged to another kind: not trusted either. */
    struct ga10b_channel_handoff *mn =
        (struct ga10b_channel_handoff *)((char *)buf + 1 * 4096);
    mn->pipeline_kind = GA10B_PIPELINE_KIND_SCHED_MLP;
    REQUIRE_EQ(ga10b_resolve_handoff_of_kind(GA10B_PIPELINE_KIND_MNIST,
                                             start, end, 4096, NULL), 0);

    /* A boot scan that found nothing is final too: no walk, even
     * though a handoff of that kind is now in range. */
    memset(buf, 0, 65536);
    REQUIRE_EQ(ga10b_reserve_handoffs_in_range(start, end, 4096, 0), 0);
    plant_reservable_handoff(buf, 2, GA10B_PIPELINE_KIND_SCHED_MLP, 0, 0);
    REQUIRE_EQ(ga10b_boot_handoff_phys(GA10B_PIPELINE_KIND_SCHED_MLP), 0);
    REQUIRE_EQ(ga10b_resolve_handoff_of_kind(GA10B_PIPELINE_KIND_SCHED_MLP,
                                             start, end, 4096, NULL), 0);
    ga10b_boot_handoff_reset_for_test();
    free(buf);
}

/* ======================================================================
 * #1029: whole-VM enumeration + channel-VM boot reserve
 * ====================================================================== */

/* Fake phys window the GMMU fixtures build page tables in. */
#define VM_FAKE_BASE  0x1a0000000ULL
#define VM_FAKE_PAGES 16u

static uint64_t *vm_fake_table(unsigned page)
{
    return (uint64_t *)(void *)(g_fake_phys_mem + (size_t)page * 4096u);
}

static uint64_t vm_fake_phys(unsigned page)
{
    return VM_FAKE_BASE + (uint64_t)page * 4096u;
}

/* Entry encoders — inverses of ga10b_gmmu_decode.h (aperture 6 =
 * sys_mem_ncoh, as nvgpu writes on Tegra). */
static uint64_t enc_pde(uint64_t phys)
{
    return (((phys >> 12) & 0xffffffULL) << 8) |
           (((phys >> 36) & 0xffffffULL) << 32) | (6ULL << 1);
}
static uint64_t enc_dual_big(uint64_t phys)
{
    return (((phys >> 8) & 0x0fffffffULL) << 4) |
           (((phys >> 36) & 0xffULL) << 32) | 6ULL;
}
static uint64_t enc_dual_small(uint64_t phys)
{
    return (((phys >> 12) & 0xffffffULL) << 8) | (6ULL << 1);
}
static uint64_t enc_pte(uint64_t phys)
{
    return (((phys >> 12) & 0xffffffULL) << 8) |
           (((phys >> 36) & 0xffffffULL) << 32) | (6ULL << 1) | 1ULL;
}

static void vm_fake_reset(void)
{
    if (g_fake_phys_mem == NULL) {
        g_fake_phys_mem = calloc(VM_FAKE_PAGES, 4096u);
    }
    memset(g_fake_phys_mem, 0, (size_t)VM_FAKE_PAGES * 4096u);
    g_fake_phys_base = VM_FAKE_BASE;
    g_fake_phys_size = (uint64_t)VM_FAKE_PAGES * 4096u;
}

/* Page layout: 0 = inst block, 1 = PDB/PDE3, 2 = PDE2, 3 = PDE1,
 * 4 = PDE0, 5 = big-page PTE table, 6 = small-page PTE table.
 *
 *   PDE3[0] → PDE2[0] → PDE1[1] (VA 512 MB) → PDE0[2] (+4 MB):
 *     big half   → big PT:   PTE[3] → 0x170000000, PTE[4] → 0x170010000
 *     small half → small PT: PTE[0] → 0x171000000, PTE[1] → 0x171001000,
 *                            PTE[7] → 0x172000000
 *
 * Returns the inst block's fake phys. */
#define VM_VA_BASE ((1ULL << GA10B_PDE1_VA_LO) + (2ULL << GA10B_PDE0_VA_LO))
static uint64_t vm_build_tree(void)
{
    vm_fake_reset();
    uint64_t pdb = vm_fake_phys(1);
    uint32_t lo = (uint32_t)(pdb & 0xfffff000u) | (3u << 1); /* sys_ncoh */
    uint32_t hi = (uint32_t)(pdb >> 32);
    memcpy(g_fake_phys_mem + INST_BLOCK_PDB_LO_BYTE_OFFSET, &lo, 4);
    memcpy(g_fake_phys_mem + INST_BLOCK_PDB_HI_BYTE_OFFSET, &hi, 4);

    vm_fake_table(1)[0] = enc_pde(vm_fake_phys(2));
    vm_fake_table(2)[0] = enc_pde(vm_fake_phys(3));
    vm_fake_table(3)[1] = enc_pde(vm_fake_phys(4));
    vm_fake_table(4)[2 * 2 + 0] = enc_dual_big(vm_fake_phys(5));
    vm_fake_table(4)[2 * 2 + 1] = enc_dual_small(vm_fake_phys(6));
    vm_fake_table(5)[3] = enc_pte(0x170000000ULL);
    vm_fake_table(5)[4] = enc_pte(0x170010000ULL);
    vm_fake_table(6)[0] = enc_pte(0x171000000ULL);
    vm_fake_table(6)[1] = enc_pte(0x171001000ULL);
    vm_fake_table(6)[7] = enc_pte(0x172000000ULL);
    return vm_fake_phys(0);
}

#define VM_MAX_VISITS 32
struct vm_visit_log {
    unsigned n;
    struct { int kind; uint64_t va, phys, bytes; } v[VM_MAX_VISITS];
};

static void vm_log_visit(void *ctx, enum ga10b_gmmu_page_kind kind,
                         uint64_t gpu_va, uint64_t phys, uint64_t bytes)
{
    struct vm_visit_log *log = ctx;
    if (log->n < VM_MAX_VISITS) {
        log->v[log->n].kind  = (int)kind;
        log->v[log->n].va    = gpu_va;
        log->v[log->n].phys  = phys;
        log->v[log->n].bytes = bytes;
    }
    log->n++;
}

static void test_gmmu_enum_visits_every_table_and_leaf(void)
{
    printf("== test_gmmu_enum_visits_every_table_and_leaf ==\n");
    uint64_t inst = vm_build_tree();
    struct vm_visit_log log = {0};
    int rc = ga10b_gmmu_enum_pages(inst, ga10b_test_phys_read64,
                                   vm_log_visit, &log);
    REQUIRE_EQ(rc, 11);       /* 6 tables + 5 leaves */
    REQUIRE_EQ(log.n, 11u);

    /* VA order: PDB, PDE2, PDE1, PDE0, big PT + its leaves, then the
     * small PT + its leaves. */
    const struct { int kind; uint64_t va, phys, bytes; } want[11] = {
        { GA10B_GMMU_PAGE_TABLE, 0, vm_fake_phys(1), 4u * 8u },
        { GA10B_GMMU_PAGE_TABLE, 0, vm_fake_phys(2), 512u * 8u },
        { GA10B_GMMU_PAGE_TABLE, 0, vm_fake_phys(3), 512u * 8u },
        { GA10B_GMMU_PAGE_TABLE, 0, vm_fake_phys(4), 256u * 16u },
        { GA10B_GMMU_PAGE_TABLE, 0, vm_fake_phys(5), 32u * 8u },
        { GA10B_GMMU_PAGE_LEAF, VM_VA_BASE + 3 * 0x10000ULL,
          0x170000000ULL, 0x10000 },
        { GA10B_GMMU_PAGE_LEAF, VM_VA_BASE + 4 * 0x10000ULL,
          0x170010000ULL, 0x10000 },
        { GA10B_GMMU_PAGE_TABLE, 0, vm_fake_phys(6), 512u * 8u },
        { GA10B_GMMU_PAGE_LEAF, VM_VA_BASE, 0x171000000ULL, 0x1000 },
        { GA10B_GMMU_PAGE_LEAF, VM_VA_BASE + 0x1000ULL,
          0x171001000ULL, 0x1000 },
        { GA10B_GMMU_PAGE_LEAF, VM_VA_BASE + 7 * 0x1000ULL,
          0x172000000ULL, 0x1000 },
    };
    for (unsigned i = 0; i < 11u; i++) {
        REQUIRE_EQ(log.v[i].kind, want[i].kind);
        REQUIRE_EQ(log.v[i].va, want[i].va);
        REQUIRE_EQ(log.v[i].phys, want[i].phys);
        REQUIRE_EQ(log.v[i].bytes, want[i].bytes);
    }
}

static void test_gmmu_enum_rejects_invalid_pdb(void)
{
    printf("== test_gmmu_enum_rejects_invalid_pdb ==\n");
    vm_fake_reset();  /* inst block all zero: PDB target 0 */
    struct vm_visit_log log = {0};
    REQUIRE_EQ(ga10b_gmmu_enum_pages(vm_fake_phys(0), ga10b_test_phys_read64,
                                     vm_log_visit, &log), -1);
    REQUIRE_EQ(log.n, 0u);
    REQUIRE_EQ(ga10b_gmmu_enum_pages(0, ga10b_test_phys_read64,
                                     vm_log_visit, &log), -1);
}

static void vm_count_visit(void *ctx, enum ga10b_gmmu_page_kind kind,
                           uint64_t gpu_va, uint64_t phys, uint64_t bytes)
{
    (void)kind; (void)gpu_va; (void)phys; (void)bytes;
    (*(unsigned *)ctx)++;
}

/* A corrupt tree whose PDE1 entries all point at one PDE0 table (and
 * its entries at one PT) would fan out to ~130k table visits; the
 * budget must cut it off. */
static void test_gmmu_enum_table_budget_stops_fanout(void)
{
    printf("== test_gmmu_enum_table_budget_stops_fanout ==\n");
    vm_build_tree();
    for (unsigned i = 0; i < 512u; i++) {
        vm_fake_table(3)[i] = enc_pde(vm_fake_phys(4));
    }
    for (unsigned i = 0; i < 256u; i++) {
        vm_fake_table(4)[2 * i + 1] = enc_dual_small(vm_fake_phys(6));
    }
    unsigned visits = 0;
    REQUIRE_EQ(ga10b_gmmu_enum_pages(vm_fake_phys(0), ga10b_test_phys_read64,
                                     vm_count_visit, &visits), -2);
    REQUIRE(visits > 0u);
}

/* Total reserved bytes covering [phys, phys + bytes). */
static int reserved_covers(uint64_t phys, uint64_t bytes)
{
    for (size_t i = 0; i < g_n_reserves; i++) {
        if (g_reserves[i].phys <= phys &&
            phys + bytes <= g_reserves[i].phys + g_reserves[i].size) {
            return 1;
        }
    }
    return 0;
}

/* Plant a v6 eviction handoff (9 ops, no shader fields) whose channel
 * VM is the fake tree, and check the boot reserve pins every table
 * page and every mapped page — the pages pmm_init's free-list links
 * clobbered on hardware. */
static void test_reserve_channel_vm_pins_tables_and_leaves(void)
{
    printf("== test_reserve_channel_vm_pins_tables_and_leaves ==\n");
    uint64_t inst = vm_build_tree();
    uint32_t *buf;
    if (posix_memalign((void **)&buf, 4096, 65536) != 0) {
        REQUIRE(0 && "posix_memalign");
        return;
    }
    memset(buf, 0, 65536);
    plant_reservable_handoff(buf, 1, GA10B_PIPELINE_KIND_EVICTION_QNET,
                             0, 0);
    /* Point the handoff at the fake VM and give it a v6 ops array in
     * page 3 of the scan buffer. */
    struct ga10b_channel_handoff *h =
        (struct ga10b_channel_handoff *)(void *)((char *)buf + 4096);
    h->inst_block_phys   = inst;
    h->pipeline_n_ops    = 9;
    h->pipeline_ops_phys = (uint64_t)(uintptr_t)buf + 3 * 4096;
    struct ga10b_pipeline_op *ops =
        (struct ga10b_pipeline_op *)(void *)((char *)buf + 3 * 4096);
    for (unsigned i = 0; i < 9u; i++) {
        ops[i].qmd_gpu_va  = 0x1ffc02d000ULL + i * 0x3000ULL;
        ops[i].output_phys = 0x13d6a9000ULL + i * 0x2000ULL;
    }

    uint64_t start = (uint64_t)(uintptr_t)buf;
    g_n_reserves = 0;
    g_gmmu_walk_calls = 0;
    REQUIRE_EQ(ga10b_reserve_handoffs_in_range(start, start + 65536,
                                               4096, inst),
               1u << GA10B_PIPELINE_KIND_EVICTION_QNET);

    /* v6 ops must not be read as v7 (no shader walks). */
    REQUIRE_EQ(g_gmmu_walk_calls, 0u);
    /* Every table page (PDB..small PT = fake pages 1..6). */
    for (unsigned pg = 1; pg <= 6u; pg++) {
        REQUIRE(reserved_covers(vm_fake_phys(pg), 4096));
    }
    /* Every mapped page. */
    REQUIRE(reserved_covers(0x170000000ULL, 0x10000));
    REQUIRE(reserved_covers(0x170010000ULL, 0x10000));
    REQUIRE(reserved_covers(0x171000000ULL, 0x2000));  /* coalesced */
    REQUIRE(reserved_covers(0x172000000ULL, 0x1000));
    /* Contiguous runs share one entry: tables 1..6 → 1 range, two big
     * pages → 1, two small pages → 1, lone small page → 1. */
    REQUIRE_EQ(reserves_at(vm_fake_phys(1)), 1);
    REQUIRE_EQ(reserves_at(0x170000000ULL), 1);
    REQUIRE_EQ(reserves_at(0x170010000ULL), 0);
    REQUIRE_EQ(reserves_at(0x171001000ULL), 0);
    free(buf);
    /* Leave no boot-scan record behind for later tests (#1037). */
    ga10b_boot_handoff_reset_for_test();
}

/* The resident inst block is usually the helper's own channel: its VM
 * must be enumerated once, not twice. */
static void test_reserve_channel_vm_dedups_resident(void)
{
    printf("== test_reserve_channel_vm_dedups_resident ==\n");
    uint64_t inst = vm_build_tree();
    uint32_t *buf;
    if (posix_memalign((void **)&buf, 4096, 65536) != 0) {
        REQUIRE(0 && "posix_memalign");
        return;
    }
    memset(buf, 0, 65536);
    plant_reservable_handoff(buf, 1, GA10B_PIPELINE_KIND_EVICTION_QNET,
                             0, 0);
    ((struct ga10b_channel_handoff *)(void *)((char *)buf + 4096))
        ->inst_block_phys = inst;
    uint64_t start = (uint64_t)(uintptr_t)buf;
    g_n_reserves = 0;
    ga10b_reserve_handoffs_in_range(start, start + 65536, 4096, inst);
    REQUIRE_EQ(reserves_at(vm_fake_phys(1)), 1);
    REQUIRE_EQ(reserves_at(0x172000000ULL), 1);
    free(buf);
    /* Leave no boot-scan record behind for later tests (#1037). */
    ga10b_boot_handoff_reset_for_test();
}

/* Index of the first recorded reserve based at `phys`, or -1. */
static long reserve_index(uint64_t phys)
{
    for (size_t i = 0; i < g_n_reserves; i++) {
        if (g_reserves[i].phys == phys) return (long)i;
    }
    return -1;
}

/* Channel-VM reserves can be large; they must come after every kind's
 * named buffers so a full PMM table never costs another handoff its
 * USERD / GPFIFO. MNIST (kind 0) owns the fake VM here; the sched
 * handoff's userd must still be reserved before the VM's tables. */
static void test_reserve_channel_vm_runs_after_named_buffers(void)
{
    printf("== test_reserve_channel_vm_runs_after_named_buffers ==\n");
    uint64_t inst = vm_build_tree();
    uint32_t *buf;
    if (posix_memalign((void **)&buf, 4096, 65536) != 0) {
        REQUIRE(0 && "posix_memalign");
        return;
    }
    memset(buf, 0, 65536);
    plant_reservable_handoff(buf, 1, GA10B_PIPELINE_KIND_MNIST, 0, 0);
    plant_reservable_handoff(buf, 4, GA10B_PIPELINE_KIND_SCHED_MLP, 0, 0);
    ((struct ga10b_channel_handoff *)(void *)((char *)buf + 4096))
        ->inst_block_phys = inst;
    uint64_t start = (uint64_t)(uintptr_t)buf;
    g_n_reserves = 0;
    ga10b_reserve_handoffs_in_range(start, start + 65536, 4096, 0);
    long sched_userd = reserve_index(0x151000000ULL);
    long vm_tables   = reserve_index(vm_fake_phys(1));
    REQUIRE(sched_userd >= 0);
    REQUIRE(vm_tables >= 0);
    REQUIRE(sched_userd < vm_tables);
    free(buf);
    /* Leave no boot-scan record behind for later tests (#1037). */
    ga10b_boot_handoff_reset_for_test();
}

/* ======================================================================
 * Test 9: handoff scanner (finds magic in a memory buffer)
 * ====================================================================== */

static void test_scanner_finds_magic_at_start(void)
{
    printf("== test_scanner_finds_magic_at_start ==\n");
    /* Host-side buffer, 64 KB, page-aligned. */
    uint32_t *buf;
    if (posix_memalign((void **)&buf, 4096, 65536) != 0) {
        REQUIRE(0 && "posix_memalign");
        return;
    }
    memset(buf, 0, 65536);
    buf[0] = GA10B_CHANNEL_HANDOFF_MAGIC;

    uint64_t start = (uint64_t)(uintptr_t)buf;
    uint64_t end   = start + 65536;
    uint64_t found = ga10b_find_handoff_in_range(start, end, 4096);
    REQUIRE_EQ(found, start);
    free(buf);
}

static void test_scanner_finds_magic_midrange(void)
{
    printf("== test_scanner_finds_magic_midrange ==\n");
    uint32_t *buf;
    if (posix_memalign((void **)&buf, 4096, 65536) != 0) {
        REQUIRE(0 && "posix_memalign");
        return;
    }
    memset(buf, 0, 65536);
    /* Place magic at page 8 (offset 32 KB). */
    buf[8 * 1024] = GA10B_CHANNEL_HANDOFF_MAGIC;

    uint64_t start = (uint64_t)(uintptr_t)buf;
    uint64_t expected = start + 8 * 4096;
    uint64_t found = ga10b_find_handoff_in_range(start, start + 65536, 4096);
    REQUIRE_EQ(found, expected);
    free(buf);
}

static void test_scanner_returns_zero_on_miss(void)
{
    printf("== test_scanner_returns_zero_on_miss ==\n");
    uint32_t *buf;
    if (posix_memalign((void **)&buf, 4096, 65536) != 0) {
        REQUIRE(0 && "posix_memalign");
        return;
    }
    memset(buf, 0, 65536);
    /* No magic anywhere — scan should return 0. */
    uint64_t start = (uint64_t)(uintptr_t)buf;
    uint64_t found = ga10b_find_handoff_in_range(start, start + 65536, 4096);
    REQUIRE_EQ(found, 0);
    free(buf);
}

static void test_scanner_skips_between_pages(void)
{
    printf("== test_scanner_skips_between_pages ==\n");
    uint32_t *buf;
    if (posix_memalign((void **)&buf, 4096, 65536) != 0) {
        REQUIRE(0 && "posix_memalign");
        return;
    }
    memset(buf, 0, 65536);
    /* Put magic at offset 4 (inside first page, not at the top). With
     * stride 4096 the scanner reads only page-top words, so it misses. */
    buf[1] = GA10B_CHANNEL_HANDOFF_MAGIC;

    uint64_t start = (uint64_t)(uintptr_t)buf;
    uint64_t found = ga10b_find_handoff_in_range(start, start + 65536, 4096);
    REQUIRE_EQ(found, 0);
    free(buf);
}

static void test_scanner_empty_range(void)
{
    printf("== test_scanner_empty_range ==\n");
    /* start == end → no iterations → returns 0. */
    uint64_t found = ga10b_find_handoff_in_range(0x1000, 0x1000, 4096);
    REQUIRE_EQ(found, 0);
}

/* ============================================================================
 * PR-3 of gpu-policy-models.md: kind-aware scanner tests
 *
 * `ga10b_find_handoff_of_kind_in_range` walks the same DRAM range as
 * the magic-only scanner but only returns matches whose pipeline_kind
 * field equals `wanted_kind`. Plant N handoffs of various kinds in a
 * single buffer and verify the kind discriminator selects correctly.
 * ============================================================================ */

/* Place a fully-valid handoff at `buf + page * 4096`, tagged with
 * the given pipeline_kind. Caller pre-zeroed the buffer and supplied
 * its CPU-physical-mapped base; this just installs the bytes. */
static void plant_handoff(uint32_t *buf, size_t page, uint32_t kind)
{
    struct ga10b_channel_handoff h;
    fill_valid_handoff(&h);
    h.version = 6;
    h.pipeline_kind = kind;
    memcpy((char *)buf + page * 4096, &h, sizeof(h));
}

static void test_scanner_kind_finds_first_matching(void)
{
    printf("== test_scanner_kind_finds_first_matching ==\n");
    uint32_t *buf;
    if (posix_memalign((void **)&buf, 4096, 65536) != 0) {
        REQUIRE(0 && "posix_memalign");
        return;
    }
    memset(buf, 0, 65536);
    /* Plant MNIST at page 1, SCHED_MLP at page 4, EVICTION at page 8. */
    plant_handoff(buf, 1, GA10B_PIPELINE_KIND_MNIST);
    plant_handoff(buf, 4, GA10B_PIPELINE_KIND_SCHED_MLP);
    plant_handoff(buf, 8, GA10B_PIPELINE_KIND_EVICTION_QNET);

    uint64_t start = (uint64_t)(uintptr_t)buf;
    uint64_t end   = start + 65536;

    /* Each kind should resolve to its planted address. */
    REQUIRE_EQ(ga10b_find_handoff_of_kind_in_range(start, end, 4096,
                                GA10B_PIPELINE_KIND_MNIST),
               start + 1 * 4096);
    REQUIRE_EQ(ga10b_find_handoff_of_kind_in_range(start, end, 4096,
                                GA10B_PIPELINE_KIND_SCHED_MLP),
               start + 4 * 4096);
    REQUIRE_EQ(ga10b_find_handoff_of_kind_in_range(start, end, 4096,
                                GA10B_PIPELINE_KIND_EVICTION_QNET),
               start + 8 * 4096);
    free(buf);
}

static void test_scanner_kind_returns_zero_when_kind_absent(void)
{
    printf("== test_scanner_kind_returns_zero_when_kind_absent ==\n");
    uint32_t *buf;
    if (posix_memalign((void **)&buf, 4096, 65536) != 0) {
        REQUIRE(0 && "posix_memalign");
        return;
    }
    memset(buf, 0, 65536);
    /* Only an MNIST handoff is in DRAM. Asking for SCHED_MLP must
     * return 0 — pins the discriminator skipping past wrong-kind
     * matches without falling back to the first magic match. */
    plant_handoff(buf, 1, GA10B_PIPELINE_KIND_MNIST);

    uint64_t start = (uint64_t)(uintptr_t)buf;
    uint64_t end   = start + 65536;

    REQUIRE_EQ(ga10b_find_handoff_of_kind_in_range(start, end, 4096,
                                GA10B_PIPELINE_KIND_SCHED_MLP),
               0);
    REQUIRE_EQ(ga10b_find_handoff_of_kind_in_range(start, end, 4096,
                                GA10B_PIPELINE_KIND_EVICTION_QNET),
               0);
    /* But MNIST is still findable. */
    REQUIRE_EQ(ga10b_find_handoff_of_kind_in_range(start, end, 4096,
                                GA10B_PIPELINE_KIND_MNIST),
               start + 1 * 4096);
    free(buf);
}

static void test_scanner_kind_skips_invalid_handoff(void)
{
    printf("== test_scanner_kind_skips_invalid_handoff ==\n");
    uint32_t *buf;
    if (posix_memalign((void **)&buf, 4096, 65536) != 0) {
        REQUIRE(0 && "posix_memalign");
        return;
    }
    memset(buf, 0, 65536);

    /* Page 1 has the magic but is otherwise zero (validation fails:
     * userd/gpfifo/pushbuf/semaphore all 0). The scanner must skip
     * it and find the real handoff at page 4. */
    buf[1024] = GA10B_CHANNEL_HANDOFF_MAGIC;  /* page 1 word 0 */
    plant_handoff(buf, 4, GA10B_PIPELINE_KIND_SCHED_MLP);

    uint64_t start = (uint64_t)(uintptr_t)buf;
    uint64_t end   = start + 65536;

    REQUIRE_EQ(ga10b_find_handoff_of_kind_in_range(start, end, 4096,
                                GA10B_PIPELINE_KIND_SCHED_MLP),
               start + 4 * 4096);
    free(buf);
}

static void test_scanner_kind_legacy_zero_is_mnist(void)
{
    printf("== test_scanner_kind_legacy_zero_is_mnist ==\n");
    uint32_t *buf;
    if (posix_memalign((void **)&buf, 4096, 65536) != 0) {
        REQUIRE(0 && "posix_memalign");
        return;
    }
    memset(buf, 0, 65536);

    /* Plant a handoff with pipeline_kind explicitly zero — equivalent
     * to a v6 producer that didn't set the field. The scanner should
     * still find it under wanted_kind = MNIST = 0. Pins the back-
     * compat invariant called out in the field's doc-comment. */
    struct ga10b_channel_handoff h;
    fill_valid_handoff(&h);
    h.version = 6;
    h.pipeline_kind = 0;  /* legacy / un-set */
    memcpy((char *)buf + 1 * 4096, &h, sizeof(h));

    uint64_t start = (uint64_t)(uintptr_t)buf;
    uint64_t end   = start + 65536;

    REQUIRE_EQ(ga10b_find_handoff_of_kind_in_range(start, end, 4096,
                                GA10B_PIPELINE_KIND_MNIST),
               start + 1 * 4096);
    REQUIRE_EQ(ga10b_find_handoff_of_kind_in_range(start, end, 4096,
                                GA10B_PIPELINE_KIND_SCHED_MLP),
               0);
    free(buf);
}

/* ======================================================================
 * Pipeline poll-match predicate (ga10b_channel_handoff.h
 * `ga10b_poll_match`). Used by both the kernel-side
 * ga10b_submit_and_poll and the Linux launcher's gpu_submit_and_poll.
 * Pin the two-mode contract so a future refactor doesn't silently
 * collapse "any non-zero" to "exact match against 0", which would
 * make an immediate (pre-cleared) buffer report success.
 * ====================================================================== */

static void test_poll_match_exact(void)
{
    printf("== test_poll_match_exact ==\n");
    /* Exact-match path used by v3/v4 single-shot dispatches and any
     * v5 op that pins a bit pattern. */
    REQUIRE(ga10b_poll_match(0xCAFEu, 0xCAFEu));
    REQUIRE(!ga10b_poll_match(0xCAFEu, 0xCAFFu));
    REQUIRE(!ga10b_poll_match(0u, 0xCAFEu));
    REQUIRE(ga10b_poll_match(0x41F00000u, 0x41F00000u));  /* 30.0f */
    REQUIRE(ga10b_poll_match(0xC003B6C9u, 0xC003B6C9u));  /* MNIST logits[0] */
}

static void test_poll_match_any_nonzero(void)
{
    printf("== test_poll_match_any_nonzero ==\n");
    /* expected_payload == 0 means "any non-zero". Used by v5 ops
     * whose output bit pattern isn't predictable (FFMA-vs-numpy
     * ULP drift in MNIST conv outputs). */
    REQUIRE(ga10b_poll_match(0xCAFEu, 0u));
    REQUIRE(ga10b_poll_match(0x00000001u, 0u));
    REQUIRE(ga10b_poll_match(0xFFFFFFFFu, 0u));

    /* Critical foot-gun guard: if the buffer is freshly cleared to
     * 0, "any non-zero" must NOT match — otherwise the launcher
     * would report success before the GPU actually wrote. */
    REQUIRE(!ga10b_poll_match(0u, 0u));
}

/* ======================================================================
 * Pipeline op array per-element validator
 * (ga10b_channel_handoff.h `ga10b_pipeline_op_is_valid`). The kernel
 * runner consults this before dispatching each op so a malformed
 * handoff fails fast instead of submitting a QMD address of 0
 * (which the GPU treats as a no-op with no error reported).
 * ====================================================================== */

static void test_pipeline_op_validator_accepts_well_formed(void)
{
    printf("== test_pipeline_op_validator_accepts_well_formed ==\n");
    struct ga10b_pipeline_op op = {
        .qmd_gpu_va       = 0x1ffc012000ULL,
        .output_phys      = 0x180000000ULL,
        .expected_payload = 0xCAFEu,
        .flags            = 0u,
    };
    REQUIRE(ga10b_pipeline_op_is_valid(&op));

    /* expected_payload == 0 (any-nonzero mode) is fine. */
    op.expected_payload = 0u;
    REQUIRE(ga10b_pipeline_op_is_valid(&op));
}

static void test_pipeline_op_validator_rejects_zero_qmd(void)
{
    printf("== test_pipeline_op_validator_rejects_zero_qmd ==\n");
    struct ga10b_pipeline_op op = {
        .qmd_gpu_va       = 0u,
        .output_phys      = 0x180000000ULL,
        .expected_payload = 0xCAFEu,
        .flags            = 0u,
    };
    REQUIRE(!ga10b_pipeline_op_is_valid(&op));
}

static void test_pipeline_op_validator_rejects_zero_output(void)
{
    printf("== test_pipeline_op_validator_rejects_zero_output ==\n");
    struct ga10b_pipeline_op op = {
        .qmd_gpu_va       = 0x1ffc012000ULL,
        .output_phys      = 0u,
        .expected_payload = 0xCAFEu,
        .flags            = 0u,
    };
    REQUIRE(!ga10b_pipeline_op_is_valid(&op));
}

static void test_pipeline_op_validator_rejects_null(void)
{
    printf("== test_pipeline_op_validator_rejects_null ==\n");
    REQUIRE(!ga10b_pipeline_op_is_valid(NULL));
}

/* The pipeline-runner caps `pipeline_n_ops` at GA10B_PIPELINE_MAX_OPS
 * to prevent a malformed handoff (n_ops = 0xFFFFFFFF) from looping
 * past the 4 KB ops array into adjacent memory. The cap matches the
 * launcher's allocation budget — one 4 KB page of pipeline_op
 * structs (170 of them at 24 bytes each). */
static void test_pipeline_max_ops_constant(void)
{
    printf("== test_pipeline_max_ops_constant ==\n");
    /* The constant must match the launcher's per-page capacity. */
    REQUIRE_EQ((unsigned)GA10B_PIPELINE_MAX_OPS, 170u);
    REQUIRE_EQ(GA10B_PIPELINE_MAX_OPS * sizeof(struct ga10b_pipeline_op),
               4080u);  /* < 4096, so a 4 KB page holds all ops */
    /* MNIST currently uses 8 ops — comfortably under the cap. If
     * GA10B_PIPELINE_MAX_OPS is ever lowered, the MNIST launcher
     * stops working without surfacing a clear build error; tests
     * fail loudly instead. */
    REQUIRE(GA10B_PIPELINE_MAX_OPS >= 8u);

    /* v7 cap: 4096 / 96 = 42 ops. Smaller than v6 (which has a
     * smaller per-op struct), and lower than the v7-original 51 since
     * the v7.1 shader_phys/size tail grew per-op from 80 to 96 B.
     * Still comfortably above MNIST's 8 ops. */
    REQUIRE_EQ((unsigned)GA10B_PIPELINE_V7_MAX_OPS, 42u);
    REQUIRE(GA10B_PIPELINE_V7_MAX_OPS * sizeof(struct ga10b_pipeline_op_v7)
            <= 4096u);
    REQUIRE(GA10B_PIPELINE_V7_MAX_OPS >= 8u);
}

/* ======================================================================
 * gpu_qmd_set_bits — pure-logic bit-range setter for QMDV03_00
 * (scripts/gpu-qmd-bits.h). Exercised here because the production
 * call-site (scripts/gpu-launch-common.c) only runs on Jetson and
 * has no host-side smoke coverage; bit-twiddling regressions would
 * otherwise only surface on hardware.
 * ====================================================================== */

static void test_qmd_set_bits_single_bit(void)
{
    printf("== test_qmd_set_bits_single_bit ==\n");
    uint32_t qmd[64] = {0};
    /* hi == lo: the simplest case, single-bit field. */
    gpu_qmd_set_bits(qmd, 5, 5, 1);
    REQUIRE_EQ(qmd[0], 1u << 5);

    /* Setting the same bit to 0 clears it without disturbing
     * neighbors. */
    qmd[0] = 0xFFFFFFFFu;
    gpu_qmd_set_bits(qmd, 5, 5, 0);
    REQUIRE_EQ(qmd[0], 0xFFFFFFFFu & ~(1u << 5));
}

static void test_qmd_set_bits_within_one_word(void)
{
    printf("== test_qmd_set_bits_within_one_word ==\n");
    uint32_t qmd[64] = {0};
    /* 8-bit field at bits [15:8], value 0xAB. */
    gpu_qmd_set_bits(qmd, 15, 8, 0xAB);
    REQUIRE_EQ(qmd[0], 0xABu << 8);

    /* Writing into a non-zero word: must mask out only the field's
     * bits and OR in the new value. */
    qmd[0] = 0x12345678u;
    gpu_qmd_set_bits(qmd, 15, 8, 0xAB);
    REQUIRE_EQ(qmd[0], (0x12345678u & ~(0xFFu << 8)) | (0xABu << 8));
}

static void test_qmd_set_bits_full_32_bit_word(void)
{
    printf("== test_qmd_set_bits_full_32_bit_word ==\n");
    uint32_t qmd[64] = {0};
    /* 32-bit field aligned to a word boundary. lo % 32 == 0,
     * mask = 0xFFFFFFFF, no bit-shift quirks. */
    gpu_qmd_set_bits(qmd, 31, 0, 0xDEADBEEFu);
    REQUIRE_EQ(qmd[0], 0xDEADBEEFu);

    /* Same field on a non-zero word should fully overwrite — the
     * 32-bit mask covers the whole word. */
    qmd[1] = 0xCAFEBABEu;
    gpu_qmd_set_bits(qmd, 63, 32, 0x11223344u);
    REQUIRE_EQ(qmd[1], 0x11223344u);
}

static void test_qmd_set_bits_spans_two_words(void)
{
    printf("== test_qmd_set_bits_spans_two_words ==\n");
    uint32_t qmd[64] = {0};
    /* 8-bit field at bits [35:28] — straddles the word_lo/word_hi
     * boundary at bit 32. Low 4 bits go to qmd[0][31:28]; high 4
     * bits go to qmd[1][3:0]. Pick a value where every nibble is
     * distinct so any bit-mismatch shows up. */
    gpu_qmd_set_bits(qmd, 35, 28, 0xC9);  /* 0b1100_1001 */
    REQUIRE_EQ(qmd[0], 0x9u << 28);
    REQUIRE_EQ(qmd[1], 0xCu);

    /* Same span over a non-zero qmd: must preserve bits outside
     * [35:28] in both qmd[0] and qmd[1]. */
    memset(qmd, 0, sizeof(qmd));
    qmd[0] = 0x0FFFFFFFu;  /* bits [27:0] set */
    qmd[1] = 0xFFFFFFF0u;  /* bits [31:4] set */
    gpu_qmd_set_bits(qmd, 35, 28, 0x55);  /* 0b0101_0101 */
    REQUIRE_EQ(qmd[0], 0x0FFFFFFFu | (0x5u << 28));
    REQUIRE_EQ(qmd[1], 0xFFFFFFF0u | 0x5u);
}

static void test_qmd_set_bits_truncates_excess_value(void)
{
    printf("== test_qmd_set_bits_truncates_excess_value ==\n");
    uint32_t qmd[64] = {0};
    /* 4-bit field at bits [3:0]; passing 0xFFu must truncate to
     * 0xF — high bits silently dropped. */
    gpu_qmd_set_bits(qmd, 3, 0, 0xFFu);
    REQUIRE_EQ(qmd[0], 0xFu);

    /* 16-bit field with a 17-bit-wide value — top bit must be
     * dropped, not bleed into adjacent bits. */
    memset(qmd, 0, sizeof(qmd));
    gpu_qmd_set_bits(qmd, 23, 8, 0x1FFFFu);
    REQUIRE_EQ(qmd[0], 0xFFFFu << 8);
}

static void test_qmd_set_bits_preserves_neighbors(void)
{
    printf("== test_qmd_set_bits_preserves_neighbors ==\n");
    uint32_t qmd[64];
    memset(qmd, 0xAB, sizeof(qmd));
    /* Pick a real Ampere field: QMD_PROGRAM_ADDRESS_LOWER spans
     * bits [1567:1536] (32 bits, word-aligned at qmd[48]). Writing
     * into it must touch nothing else. */
    uint32_t neighbor_lo = qmd[47];
    uint32_t neighbor_hi = qmd[49];
    gpu_qmd_set_bits(qmd, 1567, 1536, 0x1ffc010000ULL & 0xFFFFFFFFu);
    REQUIRE_EQ(qmd[47], neighbor_lo);
    REQUIRE_EQ(qmd[49], neighbor_hi);
    REQUIRE_EQ(qmd[48], (uint32_t)(0x1ffc010000ULL & 0xFFFFFFFFu));

    /* And a real two-word-spanning field: cbuf addr-lo BASE is at
     * bit 1024 (qmd[32]) and runs 32 bits. Word-aligned, so
     * single-word path — but useful sanity that we hit the right
     * word index from a high bit number. */
    memset(qmd, 0xAB, sizeof(qmd));
    uint32_t pre = qmd[33];
    gpu_qmd_set_bits(qmd, 1055, 1024, 0xDEADBEEFu);
    REQUIRE_EQ(qmd[32], 0xDEADBEEFu);
    REQUIRE_EQ(qmd[33], pre);
}

/* ======================================================================
 * ga10b_qmd_pool_prepare — pure-logic helper for the v7 dispatch path.
 *
 * Tests cover: slot rotation, wrap-around, the GPU VA returned matches
 * pool_gpu_va + slot_index * 256, the slot's CPU bytes match what
 * ga10b_qmd_populate would write directly, and defensive null/zero
 * input handling.
 * ====================================================================== */

/* Synthesize a representative v7 op for tests. Values are arbitrary
 * but distinct so we can tell op A's QMD bytes from op B's. */
static struct ga10b_pipeline_op_v7
make_test_op_v7(uint64_t shader, uint64_t cbuf, uint32_t regs,
                uint32_t gx, uint32_t gy, uint32_t gz)
{
    struct ga10b_pipeline_op_v7 op;
    memset(&op, 0, sizeof(op));
    op.qmd_gpu_va       = 0x10000000ULL;  /* non-zero — validator pass */
    op.output_phys      = 0x20000000ULL;  /* non-zero — validator pass */
    op.expected_payload = 0xCAFEDEADu;
    op.flags            = 0;
    op.shader_gpu_va    = shader;
    op.cbuf_gpu_va      = cbuf;
    op.register_count_v = regs;
    op.grid_x = gx; op.grid_y = gy; op.grid_z = gz;
    op.block_x = 32u; op.block_y = 1u; op.block_z = 1u;
    op.smem_size_bytes = 0;
    op.slm_size_bytes  = 0;
    op.barrier_count   = 0;
    return op;
}

static void test_qmd_pool_prepare_advances_slot(void)
{
    printf("== test_qmd_pool_prepare_advances_slot ==\n");
    uint8_t pool[8 * GA10B_QMD_SIZE_BYTES] = {0};
    uint32_t slot = 0;
    struct ga10b_pipeline_op_v7 op = make_test_op_v7(
        0x12340000ULL, 0x56780000ULL, 64u, 1u, 1u, 1u);

    struct ga10b_qmd_pool_slot r0 = ga10b_qmd_pool_prepare(
        pool, 0xAA000000ULL, 8u, &slot, &op);
    REQUIRE_EQ(r0.index, 0u);
    REQUIRE_EQ(r0.gpu_va, 0xAA000000ULL);
    REQUIRE(r0.cpu_va == pool);
    REQUIRE_EQ(slot, 1u);

    struct ga10b_qmd_pool_slot r1 = ga10b_qmd_pool_prepare(
        pool, 0xAA000000ULL, 8u, &slot, &op);
    REQUIRE_EQ(r1.index, 1u);
    REQUIRE_EQ(r1.gpu_va, 0xAA000000ULL + GA10B_QMD_SIZE_BYTES);
    REQUIRE(r1.cpu_va == pool + GA10B_QMD_SIZE_BYTES);
    REQUIRE_EQ(slot, 2u);
}

static void test_qmd_pool_prepare_wraps_at_n_slots(void)
{
    printf("== test_qmd_pool_prepare_wraps_at_n_slots ==\n");
    uint8_t pool[3 * GA10B_QMD_SIZE_BYTES] = {0};
    uint32_t slot = 0;
    struct ga10b_pipeline_op_v7 op = make_test_op_v7(
        0x12340000ULL, 0x56780000ULL, 64u, 1u, 1u, 1u);

    /* 3 slots; on the 4th call we wrap back to slot 0. */
    for (uint32_t i = 0; i < 7; i++) {
        struct ga10b_qmd_pool_slot r = ga10b_qmd_pool_prepare(
            pool, 0xBB000000ULL, 3u, &slot, &op);
        REQUIRE_EQ(r.index, i % 3u);
    }
    REQUIRE_EQ(slot, 7u % 3u);
}

static void test_qmd_pool_prepare_starts_from_inout_value(void)
{
    printf("== test_qmd_pool_prepare_starts_from_inout_value ==\n");
    /* Caller may resume with a non-zero counter (e.g. across
     * launches). The helper must respect the in-value, not reset it. */
    uint8_t pool[4 * GA10B_QMD_SIZE_BYTES] = {0};
    uint32_t slot = 5;  /* > pool_n_slots — should modulo to 1 */
    struct ga10b_pipeline_op_v7 op = make_test_op_v7(
        0x12340000ULL, 0x56780000ULL, 64u, 1u, 1u, 1u);

    struct ga10b_qmd_pool_slot r = ga10b_qmd_pool_prepare(
        pool, 0xCC000000ULL, 4u, &slot, &op);
    REQUIRE_EQ(r.index, 1u);
    REQUIRE_EQ(r.gpu_va, 0xCC000000ULL + GA10B_QMD_SIZE_BYTES);
    REQUIRE_EQ(slot, 2u);
}

static void test_qmd_pool_prepare_writes_match_direct_populate(void)
{
    printf("== test_qmd_pool_prepare_writes_match_direct_populate ==\n");
    /* The slot's bytes must equal what ga10b_qmd_populate would
     * produce from the same op-params. This is the byte-compare gate
     * that Phase 4 uses against helper-baked QMDs on hardware. */
    uint8_t pool[4 * GA10B_QMD_SIZE_BYTES] = {0};
    uint32_t slot = 0;

    struct ga10b_pipeline_op_v7 op = make_test_op_v7(
        0x123400000000ULL,    /* shader_gpu_va, both halves nonzero */
        0x5678BEEF0000ULL,    /* cbuf_gpu_va, both halves nonzero */
        96u, 16u, 8u, 4u);
    op.block_x = 32; op.block_y = 4; op.block_z = 1;

    /* Drive the pool-prepare path. */
    struct ga10b_qmd_pool_slot r = ga10b_qmd_pool_prepare(
        pool, 0x11000000ULL, 4u, &slot, &op);
    REQUIRE_EQ(r.index, 0u);

    /* Independently encode the same QMD via the lower-level encoder. */
    uint32_t expected[GA10B_QMD_DWORDS];
    ga10b_qmd_populate(expected,
                       op.shader_gpu_va, op.cbuf_gpu_va,
                       op.register_count_v,
                       op.grid_x, op.grid_y, op.grid_z,
                       op.block_x, op.block_y, op.block_z);

    /* Slot bytes match the direct encoder output to the byte. */
    REQUIRE_EQ(memcmp(r.cpu_va, expected, GA10B_QMD_SIZE_BYTES), 0);
}

static void test_qmd_pool_prepare_applies_hmma_overrides(void)
{
    printf("== test_qmd_pool_prepare_applies_hmma_overrides ==\n");
    /* HMMA / WMMA shaders need non-default SHARED_MEMORY_SIZE +
     * BARRIER_COUNT. The v7 pool encoder must honor the op's
     * smem_size_bytes / barrier_count fields; without these
     * overrides, helper-staged HMMA dispatches stall the next op
     * (observed empirically — gpu-kernel-mnist.c §"BARRIER_COUNT=3
     * matches what the SM expects"). SIMT ops set these fields to
     * 0 and the encoder defaults stand. */
    uint8_t pool[4 * GA10B_QMD_SIZE_BYTES] = {0};
    uint32_t slot = 0;

    struct ga10b_pipeline_op_v7 op = make_test_op_v7(
        0x10000000ULL, 0x20000000ULL, 64u, 1u, 1u, 1u);
    op.smem_size_bytes = 2048u;
    op.slm_size_bytes  = 0u;       /* SIMT-default */
    op.barrier_count   = 3u;

    struct ga10b_qmd_pool_slot r = ga10b_qmd_pool_prepare(
        pool, 0xEE000000ULL, 4u, &slot, &op);
    REQUIRE_EQ(r.index, 0u);

    /* Read back the QMD fields. The 32-bit-word layout uses
     * `ga10b_qmd_get_bits` parity reads — but we don't have a public
     * getter, so reconstruct by encoding a reference QMD with the
     * same effective parameters and comparing byte-by-byte. */
    uint32_t expected[GA10B_QMD_DWORDS];
    ga10b_qmd_populate(expected,
                       op.shader_gpu_va, op.cbuf_gpu_va,
                       op.register_count_v,
                       op.grid_x, op.grid_y, op.grid_z,
                       op.block_x, op.block_y, op.block_z);
    /* Apply the same overrides the pool path would, so we can
     * byte-compare the result. */
    ga10b_qmd_set_bits(expected, GA10B_QMD_SHARED_MEMORY_SIZE_HI,
                       GA10B_QMD_SHARED_MEMORY_SIZE_LO, 2048u);
    ga10b_qmd_set_bits(expected, GA10B_QMD_BARRIER_COUNT_HI,
                       GA10B_QMD_BARRIER_COUNT_LO, 3u);
    REQUIRE_EQ(memcmp(r.cpu_va, expected, GA10B_QMD_SIZE_BYTES), 0);

    /* Sanity: a SIMT-default op (smem=slm=barrier=0) must NOT have
     * the HMMA bits set in its QMD — that would corrupt SIMT
     * dispatch by the same path. */
    uint8_t pool2[GA10B_QMD_SIZE_BYTES] = {0};
    uint32_t slot2 = 0;
    struct ga10b_pipeline_op_v7 simt_op = make_test_op_v7(
        0x10000000ULL, 0x20000000ULL, 64u, 1u, 1u, 1u);
    /* simt_op already has smem/slm/barrier zeroed by make_test_op_v7. */
    struct ga10b_qmd_pool_slot rs = ga10b_qmd_pool_prepare(
        pool2, 0u, 1u, &slot2, &simt_op);
    REQUIRE_EQ(rs.index, 0u);
    uint32_t simt_expected[GA10B_QMD_DWORDS];
    ga10b_qmd_populate(simt_expected,
                       simt_op.shader_gpu_va, simt_op.cbuf_gpu_va,
                       simt_op.register_count_v,
                       simt_op.grid_x, simt_op.grid_y, simt_op.grid_z,
                       simt_op.block_x, simt_op.block_y, simt_op.block_z);
    REQUIRE_EQ(memcmp(rs.cpu_va, simt_expected, GA10B_QMD_SIZE_BYTES), 0);
}

static void test_qmd_pool_prepare_distinct_ops_produce_distinct_qmds(void)
{
    printf("== test_qmd_pool_prepare_distinct_ops_produce_distinct_qmds ==\n");
    /* Two ops with different shader/cbuf/register/dim params must
     * produce different QMD bytes. Catches a regression where the
     * helper accidentally pinned a parameter. */
    uint8_t pool[4 * GA10B_QMD_SIZE_BYTES] = {0};
    uint32_t slot = 0;

    struct ga10b_pipeline_op_v7 op_a = make_test_op_v7(
        0x10000000ULL, 0x20000000ULL, 64u, 1u, 1u, 1u);
    struct ga10b_pipeline_op_v7 op_b = make_test_op_v7(
        0x30000000ULL, 0x40000000ULL, 96u, 8u, 4u, 2u);

    struct ga10b_qmd_pool_slot ra = ga10b_qmd_pool_prepare(
        pool, 0u, 4u, &slot, &op_a);
    struct ga10b_qmd_pool_slot rb = ga10b_qmd_pool_prepare(
        pool, 0u, 4u, &slot, &op_b);

    REQUIRE(memcmp(ra.cpu_va, rb.cpu_va, GA10B_QMD_SIZE_BYTES) != 0);
}

static void test_qmd_pool_prepare_rejects_invalid_inputs(void)
{
    printf("== test_qmd_pool_prepare_rejects_invalid_inputs ==\n");
    uint8_t pool[GA10B_QMD_SIZE_BYTES] = {0};
    uint32_t slot = 0;
    struct ga10b_pipeline_op_v7 op = make_test_op_v7(
        0x10000000ULL, 0x20000000ULL, 64u, 1u, 1u, 1u);

    /* pool_n_slots == 0: must return zero-initialised result. */
    struct ga10b_qmd_pool_slot r = ga10b_qmd_pool_prepare(
        pool, 0xDD000000ULL, 0u, &slot, &op);
    REQUIRE_EQ(r.gpu_va, 0u);
    REQUIRE(r.cpu_va == NULL);
    REQUIRE_EQ(slot, 0u);  /* counter unchanged on reject */

    /* NULL pool_va. */
    r = ga10b_qmd_pool_prepare(NULL, 0xDD000000ULL, 4u, &slot, &op);
    REQUIRE_EQ(r.gpu_va, 0u);

    /* NULL slot_inout. */
    r = ga10b_qmd_pool_prepare(pool, 0xDD000000ULL, 4u, NULL, &op);
    REQUIRE_EQ(r.gpu_va, 0u);

    /* NULL op. */
    r = ga10b_qmd_pool_prepare(pool, 0xDD000000ULL, 4u, &slot, NULL);
    REQUIRE_EQ(r.gpu_va, 0u);
}

/* ======================================================================
 * v7 dispatch validators — `ga10b_handoff_is_v7` +
 * `ga10b_v7_validate_handoff`. These pure-logic helpers gate the
 * v7 branch in `ga10b_bringup_launch_kernel`. Tests here exercise
 * the early-return paths that the dispatch loop relies on; without
 * them the four bounds-check error paths are unreachable from any
 * test.
 * ====================================================================== */

static struct ga10b_channel_handoff
make_well_formed_v7_handoff(void)
{
    /* Numerically-plausible (but synthetic) handoff that passes all
     * v7 checks. Used as the reference baseline; per-test mutations
     * break specific fields. */
    struct ga10b_channel_handoff h;
    memset(&h, 0, sizeof(h));
    h.magic              = GA10B_CHANNEL_HANDOFF_MAGIC;
    h.version            = 7u;
    h.pipeline_n_ops     = 8u;
    h.pipeline_ops_phys  = 0xDEAD0000ULL;
    h.qmd_pool_phys      = 0xCAFE0000ULL;
    h.qmd_pool_gpu_va    = 0x4000ULL;
    h.qmd_pool_n_slots   = 16u;
    h.qmd_pool_size_bytes = 16u * 256u;
    return h;
}

static void test_handoff_is_v7_accepts_well_formed(void)
{
    printf("== test_handoff_is_v7_accepts_well_formed ==\n");
    struct ga10b_channel_handoff h = make_well_formed_v7_handoff();
    REQUIRE(ga10b_handoff_is_v7(&h));
}

static void test_handoff_is_v7_rejects_pre_v7_version(void)
{
    printf("== test_handoff_is_v7_rejects_pre_v7_version ==\n");
    struct ga10b_channel_handoff h = make_well_formed_v7_handoff();
    h.version = 6u;
    REQUIRE(!ga10b_handoff_is_v7(&h));
    h.version = 5u;
    REQUIRE(!ga10b_handoff_is_v7(&h));
    h.version = 0u;
    REQUIRE(!ga10b_handoff_is_v7(&h));
}

static void test_handoff_is_v7_rejects_zero_pool_fields(void)
{
    printf("== test_handoff_is_v7_rejects_zero_pool_fields ==\n");
    /* Defensive belt-and-braces: a partial v7 producer that
     * advances `version` without populating the pool should still
     * fall through to v6, not take the v7 path with NULL pool. */
    struct ga10b_channel_handoff h = make_well_formed_v7_handoff();
    h.qmd_pool_n_slots = 0u;
    REQUIRE(!ga10b_handoff_is_v7(&h));

    h = make_well_formed_v7_handoff();
    h.qmd_pool_phys = 0u;
    REQUIRE(!ga10b_handoff_is_v7(&h));

    h = make_well_formed_v7_handoff();
    h.pipeline_n_ops = 0u;
    REQUIRE(!ga10b_handoff_is_v7(&h));
}

static void test_handoff_is_v7_rejects_null(void)
{
    printf("== test_handoff_is_v7_rejects_null ==\n");
    REQUIRE(!ga10b_handoff_is_v7(NULL));
}

static void test_v7_validate_accepts_well_formed(void)
{
    printf("== test_v7_validate_accepts_well_formed ==\n");
    struct ga10b_channel_handoff h = make_well_formed_v7_handoff();
    REQUIRE_EQ((int)ga10b_v7_validate_handoff(&h), GA10B_V7_OK);
}

static void test_v7_validate_rejects_zero_ops_phys(void)
{
    printf("== test_v7_validate_rejects_zero_ops_phys ==\n");
    /* (1) of the reviewer's 5 cases: pipeline_ops_phys = 0 returns
     * a phase-8 error from the dispatch path. */
    struct ga10b_channel_handoff h = make_well_formed_v7_handoff();
    h.pipeline_ops_phys = 0u;
    REQUIRE_EQ((int)ga10b_v7_validate_handoff(&h),
               GA10B_V7_ERR_OPS_PHYS_ZERO);
}

static void test_v7_validate_rejects_n_ops_exceeds_cap(void)
{
    printf("== test_v7_validate_rejects_n_ops_exceeds_cap ==\n");
    /* (2) of the reviewer's 5 cases: pipeline_n_ops > V7_MAX. */
    struct ga10b_channel_handoff h = make_well_formed_v7_handoff();
    h.pipeline_n_ops = GA10B_PIPELINE_V7_MAX_OPS + 1u;
    REQUIRE_EQ((int)ga10b_v7_validate_handoff(&h),
               GA10B_V7_ERR_OPS_EXCEED_CAP);

    /* The cap value itself is allowed; the check is `>`, not `>=`. */
    h = make_well_formed_v7_handoff();
    h.pipeline_n_ops = GA10B_PIPELINE_V7_MAX_OPS;
    REQUIRE_EQ((int)ga10b_v7_validate_handoff(&h), GA10B_V7_OK);
}

static void test_v7_validate_rejects_pool_size_mismatch(void)
{
    printf("== test_v7_validate_rejects_pool_size_mismatch ==\n");
    /* (3) of the reviewer's 5 cases: a producer that claims more
     * slots than the pool can hold (e.g. wrong size_bytes /
     * n_slots arithmetic). Walk both sides of the boundary. */
    struct ga10b_channel_handoff h = make_well_formed_v7_handoff();
    h.qmd_pool_n_slots    = 16u;
    h.qmd_pool_size_bytes = 16u * 256u - 1u;
    REQUIRE_EQ((int)ga10b_v7_validate_handoff(&h),
               GA10B_V7_ERR_POOL_SIZE_INSUFFICIENT);

    /* Exact match passes. */
    h = make_well_formed_v7_handoff();
    h.qmd_pool_n_slots    = 16u;
    h.qmd_pool_size_bytes = 16u * 256u;
    REQUIRE_EQ((int)ga10b_v7_validate_handoff(&h), GA10B_V7_OK);

    /* Generous over-allocation is fine — we only check the lower
     * bound. */
    h = make_well_formed_v7_handoff();
    h.qmd_pool_n_slots    = 16u;
    h.qmd_pool_size_bytes = 16u * 256u + 4096u;
    REQUIRE_EQ((int)ga10b_v7_validate_handoff(&h), GA10B_V7_OK);
}

static void test_v7_validate_first_failure_wins(void)
{
    printf("== test_v7_validate_first_failure_wins ==\n");
    /* When multiple checks fail, the validator returns the first-
     * tripped reason. Pinning the order makes the dispatch-site
     * uart_printf branch deterministic. NULL is checked first
     * (defense-in-depth), then field-level errors in declaration
     * order: ops_phys → exceed_cap → pool_size. */

    /* Field-level ordering: ops_phys wins over the later checks. */
    struct ga10b_channel_handoff h = make_well_formed_v7_handoff();
    h.pipeline_ops_phys   = 0u;
    h.pipeline_n_ops      = GA10B_PIPELINE_V7_MAX_OPS + 1u;
    h.qmd_pool_size_bytes = 0u;
    REQUIRE_EQ((int)ga10b_v7_validate_handoff(&h),
               GA10B_V7_ERR_OPS_PHYS_ZERO);

    /* NULL beats every field-level error. The standalone
     * `test_v7_validate_rejects_null_handoff` covers NULL on its
     * own; this assertion pins NULL's *precedence* over any field-
     * level malformation, since the validator can't reach the
     * field-level checks at all if `h == NULL`. */
    REQUIRE_EQ((int)ga10b_v7_validate_handoff(NULL),
               GA10B_V7_ERR_NULL_HANDOFF);
}

static void test_v7_validate_rejects_null_handoff(void)
{
    printf("== test_v7_validate_rejects_null_handoff ==\n");
    /* Self-enforcing contract: even if a future caller skips
     * `ga10b_handoff_is_v7` (which null-checks) and calls
     * `ga10b_v7_validate_handoff` directly, NULL must surface
     * cleanly rather than NULL-deref. */
    REQUIRE_EQ((int)ga10b_v7_validate_handoff(NULL),
               GA10B_V7_ERR_NULL_HANDOFF);
}

/* ======================================================================
 * `gpu qmd-selftest` reference-blob auto-pinning regression check.
 *
 * The shell verb at kernel/src/shell_sys.c:cmd_gpu compares a
 * runtime-encoded QMD against `ga10b_qmd_selftest_expected` from
 * kernel/include/ga10b_qmd_selftest_reference.h. If a future change
 * to `ga10b_qmd_populate` defaults forgets to regenerate the
 * reference blob via scripts/tools/qmd-selftest-gen.c, the on-
 * device verb starts failing. The test below catches it earlier:
 * encode with the same fixed inputs the shared header pins, then
 * byte-compare against the same blob. Build fails before deploy.
 * ====================================================================== */

static void test_qmd_selftest_reference_matches_encoder(void)
{
    printf("== test_qmd_selftest_reference_matches_encoder ==\n");
    uint32_t actual[GA10B_QMD_DWORDS];
    ga10b_qmd_populate(actual,
                       GA10B_QMD_SELFTEST_SHADER_GPU_VA,
                       GA10B_QMD_SELFTEST_CBUF_GPU_VA,
                       GA10B_QMD_SELFTEST_REGISTER_COUNT,
                       GA10B_QMD_SELFTEST_GRID_X,
                       GA10B_QMD_SELFTEST_GRID_Y,
                       GA10B_QMD_SELFTEST_GRID_Z,
                       GA10B_QMD_SELFTEST_BLOCK_X,
                       GA10B_QMD_SELFTEST_BLOCK_Y,
                       GA10B_QMD_SELFTEST_BLOCK_Z);
    REQUIRE_EQ(memcmp(actual, ga10b_qmd_selftest_expected,
                      GA10B_QMD_SIZE_BYTES), 0);
}

/* Pin CWD_MEMBAR_TYPE = L1_SYSMEMBAR (#596). The reference-blob
 * test catches the change indirectly via the dword-11 byte
 * difference, but a focused field-pin guards the intent: if a
 * future maintainer regenerates the reference for an unrelated
 * change AND simultaneously drops the CWD membar (e.g. via a
 * "minimize QMD overhead" cleanup), the blob test passes but iter 1
 * silently regresses to ~83% wrong-argmax. CWD_MEMBAR_TYPE lives
 * at QMD bits 368-369 = dword 11, bit-offset 16, 2 bits wide. */
static void test_qmd_populate_sets_cwd_sysmembar(void)
{
    printf("== test_qmd_populate_sets_cwd_sysmembar ==\n");
    uint32_t qmd[GA10B_QMD_DWORDS];
    ga10b_qmd_populate(qmd,
                       GA10B_QMD_SELFTEST_SHADER_GPU_VA,
                       GA10B_QMD_SELFTEST_CBUF_GPU_VA,
                       GA10B_QMD_SELFTEST_REGISTER_COUNT,
                       GA10B_QMD_SELFTEST_GRID_X,
                       GA10B_QMD_SELFTEST_GRID_Y,
                       GA10B_QMD_SELFTEST_GRID_Z,
                       GA10B_QMD_SELFTEST_BLOCK_X,
                       GA10B_QMD_SELFTEST_BLOCK_Y,
                       GA10B_QMD_SELFTEST_BLOCK_Z);
    uint32_t cwd_membar_field = (qmd[11] >> 16) & 0x3u;
    REQUIRE_EQ(cwd_membar_field,
               GA10B_QMD_CWD_MEMBAR_TYPE_L1_SYSMEMBAR);
}

static void test_qmd_populate_is_deterministic(void)
{
    printf("== test_qmd_populate_is_deterministic ==\n");
    /* Same inputs twice, two distinct buffers — bytes must match
     * exactly. Catches any non-determinism that would silently
     * break the byte-compare gate (uninitialised memory leaking
     * into the result, etc.). */
    uint32_t a[GA10B_QMD_DWORDS], b[GA10B_QMD_DWORDS];
    ga10b_qmd_populate(a,
                       GA10B_QMD_SELFTEST_SHADER_GPU_VA,
                       GA10B_QMD_SELFTEST_CBUF_GPU_VA,
                       GA10B_QMD_SELFTEST_REGISTER_COUNT,
                       GA10B_QMD_SELFTEST_GRID_X,
                       GA10B_QMD_SELFTEST_GRID_Y,
                       GA10B_QMD_SELFTEST_GRID_Z,
                       GA10B_QMD_SELFTEST_BLOCK_X,
                       GA10B_QMD_SELFTEST_BLOCK_Y,
                       GA10B_QMD_SELFTEST_BLOCK_Z);
    ga10b_qmd_populate(b,
                       GA10B_QMD_SELFTEST_SHADER_GPU_VA,
                       GA10B_QMD_SELFTEST_CBUF_GPU_VA,
                       GA10B_QMD_SELFTEST_REGISTER_COUNT,
                       GA10B_QMD_SELFTEST_GRID_X,
                       GA10B_QMD_SELFTEST_GRID_Y,
                       GA10B_QMD_SELFTEST_GRID_Z,
                       GA10B_QMD_SELFTEST_BLOCK_X,
                       GA10B_QMD_SELFTEST_BLOCK_Y,
                       GA10B_QMD_SELFTEST_BLOCK_Z);
    REQUIRE_EQ(memcmp(a, b, GA10B_QMD_SIZE_BYTES), 0);
}

/* ======================================================================
 * Defensive: `hi < lo` early-return in ga10b_qmd_set_bits.
 * Catches a future macro typo that would otherwise underflow nbits
 * and write to far-past-end words via the two-word path.
 * ====================================================================== */

static void test_qmd_set_bits_rejects_inverted_range(void)
{
    printf("== test_qmd_set_bits_rejects_inverted_range ==\n");
    uint32_t qmd[GA10B_QMD_DWORDS] = {0};
    /* `hi < lo` should leave the buffer untouched and not corrupt
     * memory beyond it (the canary words past index 63). */
    uint32_t canary[8] = {
        0xCAFEBABEu, 0xDEADBEEFu, 0xFEEDFACEu, 0x1234ABCDu,
        0xABCD1234u, 0xFACEFEEDu, 0xBEEFDEADu, 0xBABECAFEu,
    };
    uint32_t canary_pre[8];
    memcpy(canary_pre, canary, sizeof(canary));

    ga10b_qmd_set_bits(qmd, /*hi=*/3, /*lo=*/5, 0xFFu);

    /* QMD untouched. */
    for (size_t i = 0; i < GA10B_QMD_DWORDS; i++) {
        REQUIRE_EQ(qmd[i], 0u);
    }
    /* Canary untouched (would catch the two-word-path overflow
     * that the early-return guards against). */
    REQUIRE_EQ(memcmp(canary, canary_pre, sizeof(canary)), 0);
}

/* ======================================================================
 * #1207: GPU L2 write-back and invalidate before pmm_init
 * ====================================================================== */

/* Mock BAR0 for ga10b_kexec_l2_flush_early_with: FECS_CURRENT_CTX reads
 * g_l2m_fecs; after the k-th UFLUSH write the written register reads busy
 * (PENDING|OUTSTANDING) for g_l2m_busy[k] reads, then 0. */
#define L2M_NEVER 0xFFFFFFFFu
static uint32_t g_l2m_fecs;
static uint32_t g_l2m_busy[8];
static uint32_t g_l2m_w_off[8], g_l2m_w_val[8];
static unsigned g_l2m_nw, g_l2m_delays, g_l2m_left, g_l2m_cur_off;

static uint32_t l2m_r32(uint32_t off)
{
    if (off == 0x00409b00u) {
        return g_l2m_fecs;
    }
    if (g_l2m_nw > 0 && off == g_l2m_cur_off && g_l2m_left > 0) {
        if (g_l2m_left != L2M_NEVER) {
            g_l2m_left--;
        }
        return 0x3u;
    }
    return 0u;
}

static void l2m_w32(uint32_t off, uint32_t val)
{
    if (g_l2m_nw < 8) {
        g_l2m_w_off[g_l2m_nw] = off;
        g_l2m_w_val[g_l2m_nw] = val;
        g_l2m_left = g_l2m_busy[g_l2m_nw];
    }
    g_l2m_cur_off = off;
    g_l2m_nw++;
}

static void l2m_delay(void)
{
    g_l2m_delays++;
}

static const struct ga10b_early_mmio g_l2m_io = { l2m_r32, l2m_w32, l2m_delay };

static void l2m_reset(uint32_t fecs, uint32_t b0, uint32_t b1, uint32_t b2,
                      uint32_t b3)
{
    g_l2m_fecs = fecs;
    g_l2m_busy[0] = b0;
    g_l2m_busy[1] = b1;
    g_l2m_busy[2] = b2;
    g_l2m_busy[3] = b3;
    g_l2m_nw = g_l2m_delays = g_l2m_left = g_l2m_cur_off = 0;
    memset(g_l2m_w_off, 0, sizeof(g_l2m_w_off));
    memset(g_l2m_w_val, 0, sizeof(g_l2m_w_val));
}

/* An inherited context: FB_FLUSH, L2_FLUSH_DIRTY, L2_SYSMEM_INVALIDATE,
 * FB_FLUSH, each written 1, each polled until busy clears, 5 us apart. */
static void test_l2_flush_early_issues_ops_in_order_and_polls(void)
{
    l2m_reset(0x2013b6a7u, 0, 3, 1, 0);
    int rc = ga10b_kexec_l2_flush_early_with(&g_l2m_io);
    const struct ga10b_l2_flush_early_status *st = ga10b_kexec_l2_flush_early_status();
    REQUIRE_EQ(rc, GA10B_L2_FLUSH_EARLY_DONE);
    REQUIRE_EQ(g_l2m_nw, 4);
    REQUIRE_EQ(g_l2m_w_off[0], 0x00070000u);
    REQUIRE_EQ(g_l2m_w_off[1], 0x00070010u);
    REQUIRE_EQ(g_l2m_w_off[2], 0x00070004u);
    REQUIRE_EQ(g_l2m_w_off[3], 0x00070000u);
    for (int i = 0; i < 4; i++) {
        REQUIRE_EQ(g_l2m_w_val[i], 1u);
    }
    REQUIRE_EQ(st->polls[0], 1);
    REQUIRE_EQ(st->polls[1], 4);
    REQUIRE_EQ(st->polls[2], 2);
    REQUIRE_EQ(st->polls[3], 1);
    REQUIRE_EQ(g_l2m_delays, 4);
    REQUIRE_EQ(st->timed_out_mask, 0);
    REQUIRE(st->ran);
    REQUIRE_EQ(st->fecs_current_ctx, 0x2013b6a7u);
}

/* L2_FLUSH_DIRTY never completes: nvgpu's 2000-poll budget, reported as
 * a timeout, and the remaining two ops still issued. */
static void test_l2_flush_early_reports_timeout_and_continues(void)
{
    l2m_reset(0x2013b6a7u, 0, L2M_NEVER, 0, 0);
    int rc = ga10b_kexec_l2_flush_early_with(&g_l2m_io);
    const struct ga10b_l2_flush_early_status *st = ga10b_kexec_l2_flush_early_status();
    REQUIRE_EQ(rc, GA10B_L2_FLUSH_EARLY_TIMEOUT);
    REQUIRE_EQ(st->polls[1], 2000);
    REQUIRE_EQ(st->timed_out_mask, 0x2u);
    REQUIRE_EQ(g_l2m_nw, 4);
    REQUIRE_EQ(g_l2m_w_off[2], 0x00070004u);

    /* FB_FLUSH's budget is 100, L2_SYSMEM_INVALIDATE's 200. */
    l2m_reset(0x2013b6a7u, L2M_NEVER, 0, 0, 0);
    (void)ga10b_kexec_l2_flush_early_with(&g_l2m_io);
    REQUIRE_EQ(st->polls[0], 100);
    l2m_reset(0x2013b6a7u, 0, 0, L2M_NEVER, 0);
    (void)ga10b_kexec_l2_flush_early_with(&g_l2m_io);
    REQUIRE_EQ(st->polls[2], 200);
    REQUIRE_EQ(st->timed_out_mask, 0x4u);
}

/* No inherited context: a PRI error (cold / power-gated GPU) or zero
 * skips without writing any UFLUSH register. */
static void test_l2_flush_early_skips_on_poison_and_zero(void)
{
    l2m_reset(0xbadf1100u, 0, 0, 0, 0);
    REQUIRE_EQ(ga10b_kexec_l2_flush_early_with(&g_l2m_io),
               GA10B_L2_FLUSH_EARLY_SKIP_POISON);
    REQUIRE_EQ(g_l2m_nw, 0);
    l2m_reset(0x00000000u, 0, 0, 0, 0);
    REQUIRE_EQ(ga10b_kexec_l2_flush_early_with(&g_l2m_io),
               GA10B_L2_FLUSH_EARLY_SKIP_NO_CTX);
    REQUIRE_EQ(g_l2m_nw, 0);
}

/* The verdict the Jetson test kernel applies: a skip passes only on a boot
 * without an inherited GPU; a kexec boot with one needs DONE. */
static void test_l2_flush_early_verdict_requires_done_with_inherited_gpu(void)
{
    struct ga10b_l2_flush_early_status st = {0};
    st.ran = true;
    st.before_pmm_init = true;

    st.rc = GA10B_L2_FLUSH_EARLY_DONE;
    REQUIRE_EQ(ga10b_l2_flush_early_verdict(&st, false, true), 0);
    st.rc = GA10B_L2_FLUSH_EARLY_SKIP_NO_CTX;
    REQUIRE_EQ(ga10b_l2_flush_early_verdict(&st, false, true), -1);
    st.rc = GA10B_L2_FLUSH_EARLY_SKIP_POISON;
    REQUIRE_EQ(ga10b_l2_flush_early_verdict(&st, false, true), -1);
    REQUIRE_EQ(ga10b_l2_flush_early_verdict(&st, false, false), 0);
    st.rc = GA10B_L2_FLUSH_EARLY_SKIP_UEFI;
    REQUIRE_EQ(ga10b_l2_flush_early_verdict(&st, true, false), 0);
    st.rc = GA10B_L2_FLUSH_EARLY_TIMEOUT;
    REQUIRE_EQ(ga10b_l2_flush_early_verdict(&st, false, false), -1);
    st.rc = GA10B_L2_FLUSH_EARLY_DONE;
    st.before_pmm_init = false;
    REQUIRE_EQ(ga10b_l2_flush_early_verdict(&st, false, true), -1);
    st.before_pmm_init = true;
    st.ran = false;
    REQUIRE_EQ(ga10b_l2_flush_early_verdict(&st, false, false), -1);
}

/* The inherit-time WARN: when the boot-time flush skipped (FECS 0 or
 * 0xbadf then) or never ran, and the inherit finds a live context. */
static void test_l2_flush_early_warns_when_inherit_finds_late_context(void)
{
    struct ga10b_l2_flush_early_status st = {0};
    st.ran = true;
    st.before_pmm_init = true;
    st.rc = GA10B_L2_FLUSH_EARLY_SKIP_NO_CTX;
    REQUIRE(ga10b_l2_flush_early_warn_late(&st, 0x2013b6a7u));
    st.rc = GA10B_L2_FLUSH_EARLY_SKIP_POISON;
    st.fecs_current_ctx = 0xbadf1100u;
    REQUIRE(ga10b_l2_flush_early_warn_late(&st, 0x2013b6a7u));
    st.rc = GA10B_L2_FLUSH_EARLY_DONE;
    REQUIRE(!ga10b_l2_flush_early_warn_late(&st, 0x2013b6a7u));
    st.rc = GA10B_L2_FLUSH_EARLY_TIMEOUT;
    REQUIRE(!ga10b_l2_flush_early_warn_late(&st, 0x2013b6a7u));
    st.ran = false;
    REQUIRE(ga10b_l2_flush_early_warn_late(&st, 0x2013b6a7u));
}

/* ga10b_bringup_inherit calls the late-context check before its evict. */
static void test_inherit_calls_l2_flush_early_warn_late(void)
{
    FILE *f = fopen("kernel/gpu/nvidia/ga10b_bringup.c", "r");
    REQUIRE(f != NULL);
    if (!f) return;
    char line[512];
    int in_inherit = 0, warn = 0, evict = 0, n = 0;
    while (fgets(line, sizeof(line), f)) {
        n++;
        if (strncmp(line, "int ga10b_bringup_inherit(", 26) == 0) in_inherit = 1;
        else if (in_inherit && line[0] == '}') break;
        if (!in_inherit) continue;
        if (!warn && strstr(line, "ga10b_l2_flush_early_warn_late(")) warn = n;
        if (!evict && strstr(line, "ga10b_l2_evict_sysmem() < 0")) evict = n;
    }
    fclose(f);
    REQUIRE(warn > 0);
    REQUIRE(evict > 0);
    REQUIRE(warn < evict);
}

/* main.c (ARM64 path: x86-64 has its own vmm_init/pmm_init pair earlier
 * in the file) runs the flush after vmm_init and before both the hand-off
 * reserves and pmm_init: no pmm_init() between the vmm_init() before the
 * flush and the flush, and both the reserves call and a pmm_init() after
 * it. Statement lines only (comments skipped). */
static int code_line_starts(const char *line, const char *needle)
{
    const char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    if (p[0] == '*' || (p[0] == '/' && (p[1] == '*' || p[1] == '/'))) return 0;
    return strncmp(p, needle, strlen(needle)) == 0;
}

static void test_l2_flush_early_called_before_pmm_init(void)
{
    FILE *f = fopen("kernel/src/main.c", "r");
    REQUIRE(f != NULL);
    if (!f) return;
    char line[512];
    int n = 0, vmm = -1, pmm_since_vmm = 0, flush = -1, rsv_after = -1, pmm_after = -1;
    while (fgets(line, sizeof(line), f)) {
        n++;
        if (flush < 0) {
            if (code_line_starts(line, "vmm_init();")) { vmm = n; pmm_since_vmm = 0; }
            if (code_line_starts(line, "pmm_init();")) pmm_since_vmm = 1;
            if (code_line_starts(line, "(void)ga10b_kexec_l2_flush_early();")) flush = n;
        } else {
            if (rsv_after < 0 && code_line_starts(line, "ga10b_kexec_handoff_register_reserves();")) rsv_after = n;
            if (pmm_after < 0 && code_line_starts(line, "pmm_init();")) pmm_after = n;
        }
    }
    fclose(f);
    REQUIRE(flush > 0);
    REQUIRE(vmm > 0 && vmm < flush);
    REQUIRE(pmm_since_vmm == 0);
    REQUIRE(rsv_after > flush);
    REQUIRE(pmm_after > flush);
}

/* ======================================================================
 * Cross-dispatch L2 evict — call-site count pin (#723 / PR #727)
 * ====================================================================== */

/* PR #722 added `ga10b_l2_evict_sysmem()` calls at three sites for
 * cross-dispatch coherency on GA10B's chip-wide L2. The narrowing
 * experiment in #723 (runtime mask gate over all 8 subsets, ABBA +
 * AAAA on jetson-nano-2) showed the post-launch site is necessary
 * AND sufficient — every passing subset includes it; pre-launch
 * without set_input actually wedged the channel. PR #727 dropped
 * the redundant set_input + pre-launch evicts; only the inherit
 * call (`ga10b_bringup_inherit`, #596 race) and the per-dispatch
 * post-launch call (`ga10b_bringup_read_pipeline_output`) remain.
 *
 * This test scans the source text and pins the call-site count at
 * exactly two. A future PR that re-adds an evict at set_input or
 * pre-launch (or anywhere else) will fail at build-time, not at
 * hardware-debug-time — same spirit as
 * `test_launch_kernel_pb_uses_ampere_pcas2_b`.
 *
 * The test runs from the project root via `make test-ga10b-bringup`
 * (Makefile:775), so the source path is relative to cwd. */
/* Call sites of ga10b_l2_evict_sysmem( in `path`, or -1 if the file
 * can't be opened. The cheap heuristic: ignore lines whose first
 * non-whitespace is `*` (block-comment body) or `//` (line comment),
 * and ignore the line that starts the function definition
 * (`int ga10b_l2_evict_sysmem(void)`). */
static int count_l2_evict_call_sites(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "  could not open %s (cwd must be project root)\n",
                path);
        return -1;
    }
    char line[512];
    int call_sites = 0;
    while (fgets(line, sizeof(line), f)) {
        const char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (p[0] == '*') continue;
        if (p[0] == '/' && p[1] == '/') continue;
        if (strstr(line, "ga10b_l2_evict_sysmem(void)")) continue;
        const char *q = line;
        while ((q = strstr(q, "ga10b_l2_evict_sysmem(")) != NULL) {
            call_sites++;
            q += strlen("ga10b_l2_evict_sysmem(");
        }
    }
    fclose(f);
    return call_sites;
}

static void test_l2_evict_call_sites_pinned_to_minimal(void)
{
    printf("== test_l2_evict_call_sites_pinned_to_minimal ==\n");

    /* Expected sites in ga10b_bringup.c:
     *   1. `ga10b_bringup_inherit` — post-kexec L2 evict (#596 race)
     *   2. `ga10b_bringup_read_pipeline_output` — per-dispatch
     *      post-launch coherency (#715 / #722, narrowed by #723) */
    REQUIRE_EQ(count_l2_evict_call_sites("kernel/gpu/nvidia/ga10b_bringup.c"), 2);

    /* And one in slm_oplib_dispatch: the operator library reads its
     * output from the scratch slots without going through
     * read_pipeline_output, so it needs its own post-launch evict.
     * Without it every `nvgpu oplib smoke` on the SLM-OS-built
     * channel read back its sentinel (#1092). */
    REQUIRE_EQ(count_l2_evict_call_sites("kernel/gpu/oplib_dispatch.c"), 1);
}

/* #1092: the v7 dispatch path runs with IRQs masked under the dispatch
 * lock, and every v7 dispatch (MNIST, and every kind on the cold
 * channel) goes through the #844 FECS recovery and the op dump. Their
 * unconditional UART lines cost ~146 ms per dispatch at 115200 baud
 * (MNIST went 146 ms -> 0.41 ms once gated). Pin each line to the
 * `gpu debug on` switch: in ga10b_bringup.c it must be a GA10B_DBG,
 * in ga10b_gmmu.c the uart_printf must sit inside an
 * `if (ga10b_dispatch_verbose_get())` opened on the line before. */
static int file_line_matches(const char *path, const char *needle,
                             const char *prev_needle)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "  could not open %s (cwd must be project root)\n", path);
        return -1;
    }
    char line[512], prev[512] = "";
    int hits = 0, gated = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, needle)) {
            hits++;
            if (prev_needle == NULL || strstr(prev, prev_needle)) gated++;
        }
        if (strspn(line, " \t\r\n") != strlen(line)) {
            memcpy(prev, line, sizeof(prev));
        }
    }
    fclose(f);
    return hits == 1 && gated == 1 ? 1 : 0;
}

static void test_v7_dispatch_trace_lines_are_gated(void)
{
    printf("== test_v7_dispatch_trace_lines_are_gated ==\n");
    const char *br = "kernel/gpu/nvidia/ga10b_bringup.c";
    const char *mm = "kernel/gpu/nvidia/ga10b_gmmu.c";
    REQUIRE_EQ(file_line_matches(br, "GA10B_DBG(\"[GA10B-P8-v7] FECS current_ctx invalidated", NULL), 1);
    REQUIRE_EQ(file_line_matches(br, "GA10B_DBG(\"[GA10B-P8-v7-DBG] ops_v7 array", NULL), 1);
    REQUIRE_EQ(file_line_matches(br, "uart_printf(\"[GA10B-P8-v7] FECS current_ctx", NULL), 0);
    REQUIRE_EQ(file_line_matches(br, "uart_printf(\"[GA10B-P8-v7-DBG] ops_v7 array", NULL), 0);
    REQUIRE_EQ(file_line_matches(mm, "uart_printf(\"[rebuild-gmmu] topology",
                                 "if (ga10b_dispatch_verbose_get())"), 1);
    REQUIRE_EQ(file_line_matches(mm, "uart_printf(\"[fecs-reload] CHRAM",
                                 "if (ga10b_dispatch_verbose_get())"), 1);
}

/* #1145/#1338/#1292: the trailing semaphore of the v7 dispatcher (every
 * operator-library op, and the MNIST/sched/eviction pipelines) must be
 * the drained release. A bare release fired with GR still busy and the
 * CPU read outputs the kernel had not written. Scans the body of
 * ga10b_dispatch_v7_pipeline_inline (from its definition to the next
 * line that is a lone `}`): the release with GA10B_SEMA_RELEASE_PAYLOAD
 * must come from the drain builder, and the pushbuffer budget must
 * count its 14 dwords. Returns -1 if the file or function is missing. */
static int v7_inline_body_count(const char *path, const char *needle)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "  could not open %s (cwd must be project root)\n", path);
        return -1;
    }
    char line[512];
    int in_body = 0, found = 0, hits = 0;
    while (fgets(line, sizeof(line), f)) {
        if (!in_body) {
            if (strncmp(line, "int ga10b_dispatch_v7_pipeline_inline(", 38) == 0) {
                in_body = 1;
                found = 1;
            }
            continue;
        }
        if (strcmp(line, "}\n") == 0) break;
        const char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (p[0] == '*' || (p[0] == '/' && (p[1] == '*' || p[1] == '/'))) continue;
        if (strstr(line, needle)) hits++;
    }
    fclose(f);
    return found ? hits : -1;
}

static void test_v7_trailing_semaphore_is_drained(void)
{
    printf("== test_v7_trailing_semaphore_is_drained ==\n");
    const char *br = "kernel/gpu/nvidia/ga10b_bringup.c";
    /* One drained release (the trailing one) ... */
    REQUIRE_EQ(v7_inline_body_count(br, "ga10b_build_compute_drain_sema_release_pushbuffer("), 1);
    /* ... one plain release (the FLUSH_DISABLE pre-launch marker) ... */
    REQUIRE_EQ(v7_inline_body_count(br, "ga10b_build_compute_sema_release_pushbuffer("), 1);
    REQUIRE_EQ(v7_inline_body_count(br, "GA10B_SEMA_FLUSH_DISABLE"), 1);
    /* ... and the budget sized for the drained one. */
    REQUIRE_EQ(v7_inline_body_count(br, "GA10B_COMPUTE_DRAIN_SEMA_RELEASE_PB_DWORDS"), 1);
    REQUIRE_EQ(v7_inline_body_count(br, "2u * (uint64_t)pb_sema_bytes"), 0);
}

/* ======================================================================
 * Entry
 * ====================================================================== */

int main(void)
{
    printf("[test_ga10b_bringup] starting\n");

    test_firmware_accessor_sizes();
    test_firmware_accessor_rejects_out_of_range();
    test_firmware_accessor_null_out();

    test_prepare_rejects_null_platform();
    test_prepare_rejects_null_bringup();
    test_prepare_populates_state();

    test_phases_reject_wrong_state();
    test_phases_reject_null_bringup();

    test_acr_sequence_happy_path();
    test_acr_returns_error_on_brom_fail();

    test_fecs_happy_path();
    test_fecs_fails_on_fail_sentinel();
    test_fecs_fails_on_checksum_sentinel();
    test_gpccs_happy_path();
    test_gpccs_rejects_wrong_state();
    test_gpccs_fails_on_fail_sentinel();
    test_pmu_is_noop();
    test_phases_1_through_4_chain();

    test_inherit_happy_path();
    test_inherit_rejects_priv_lockdown();
    test_inherit_rejects_fecs_not_ready();
    test_inherit_rejects_gpccs_not_ready();

    test_fecs_method_gateway_happy_path();
    test_fecs_method_gateway_timeout();
    test_fecs_method_gateway_rejects_null_sentinel();
    test_phase5_rejects_wrong_state();

    test_handoff_validate_happy_path();
    test_handoff_validate_null_rejected();
    test_handoff_validate_bad_magic();
    test_handoff_validate_bad_version();
    test_handoff_validate_null_addresses();
    test_handoff_validate_gpfifo_entries();
    test_handoff_validate_missing_doorbell_token();
    test_handoff_validate_stale_zero_inst_block_rejected();

    test_next_gp_put_wraps_at_ring_boundary();

    test_method_header_encoding();

    test_sema_release_pb_layout();
    test_sema_release_pb_truncates_va_upper();
    test_sema_release_pb_zero_payload();

    test_compute_sema_release_pb_layout();
    test_compute_sema_release_pb_truncates_va_upper();
    test_compute_sema_release_pb_zero_payload();
    test_compute_sema_release_pb_flush_disable_flag();
    test_compute_drain_sema_release_pb_layout();
    test_compute_drain_sema_release_pb_wait_before_execute();

    test_launch_kernel_pb_layout();
    test_launch_kernel_pb_qmd_shift_lower();
    test_launch_kernel_pb_qmd_shift_upper();
    test_launch_kernel_pb_qmd_shift_at_40bit_boundary();
    test_launch_kernel_pb_qmd_misalignment_truncates();
    test_launch_kernel_pb_idempotent();
    test_launch_kernel_pb_uses_ampere_pcas2_b();
    test_launch_kernel_with_sema_pb_size();
    test_launch_kernel_with_sema_pb_layout();
    test_launch_kernel_with_sema_pb_idempotent();
    test_launch_kernel_with_sema_pb_payload_passthrough();

    test_handoff_v7_layout_size();
    test_handoff_v4_expected_payload_offset();
    test_handoff_v5_pipeline_offsets();
    test_handoff_v6_input_buf_offsets();
    test_handoff_v7_pool_offsets();
    test_pipeline_op_v7_layout();
    test_set_input_rejects_null_b();
    test_set_input_rejects_null_bytes();
    test_set_input_rejects_no_handoff();
    test_set_input_writes_bytes();
    test_set_input_rejects_oversize_cap();
    test_set_input_fill_writes_pattern();
    test_set_input_fill_rejects_oversize();
    test_pipeline_op_layout();
    test_pick_launch_payload_v3_uses_fallback();
    test_pick_launch_payload_v4_zero_uses_fallback();
    test_pick_launch_payload_v4_uses_field();
    test_pick_launch_payload_future_version_uses_field();
    test_handoff_validate_v3_accepted();

    test_scanner_finds_magic_at_start();
    test_scanner_finds_magic_midrange();
    test_scanner_returns_zero_on_miss();
    test_scanner_skips_between_pages();
    test_scanner_empty_range();
    test_scanner_kind_finds_first_matching();
    test_scanner_kind_returns_zero_when_kind_absent();
    test_scanner_kind_skips_invalid_handoff();
    test_scanner_kind_legacy_zero_is_mnist();
    test_reserve_all_kinds_covers_eviction_and_sched();
    test_reserve_all_kinds_eviction_only();
    test_reserve_all_kinds_picks_first_valid_per_kind();
    test_reserve_all_kinds_no_resident_reserves_every_inst();
    test_reserve_all_kinds_none_found();
    test_resolve_handoff_prefers_boot_record();
    test_gmmu_enum_visits_every_table_and_leaf();
    test_gmmu_enum_rejects_invalid_pdb();
    test_gmmu_enum_table_budget_stops_fanout();
    test_reserve_channel_vm_pins_tables_and_leaves();
    test_reserve_channel_vm_dedups_resident();
    test_reserve_channel_vm_runs_after_named_buffers();

    test_poll_match_exact();
    test_poll_match_any_nonzero();
    test_pipeline_op_validator_accepts_well_formed();
    test_pipeline_op_validator_rejects_zero_qmd();
    test_pipeline_op_validator_rejects_zero_output();
    test_pipeline_op_validator_rejects_null();
    test_pipeline_max_ops_constant();

    test_qmd_set_bits_single_bit();
    test_qmd_set_bits_within_one_word();
    test_qmd_set_bits_full_32_bit_word();
    test_qmd_set_bits_spans_two_words();
    test_qmd_set_bits_truncates_excess_value();
    test_qmd_set_bits_preserves_neighbors();

    test_qmd_pool_prepare_advances_slot();
    test_qmd_pool_prepare_wraps_at_n_slots();
    test_qmd_pool_prepare_starts_from_inout_value();
    test_qmd_pool_prepare_writes_match_direct_populate();
    test_qmd_pool_prepare_distinct_ops_produce_distinct_qmds();
    test_qmd_pool_prepare_applies_hmma_overrides();
    test_qmd_pool_prepare_rejects_invalid_inputs();

    test_handoff_is_v7_accepts_well_formed();
    test_handoff_is_v7_rejects_pre_v7_version();
    test_handoff_is_v7_rejects_zero_pool_fields();
    test_handoff_is_v7_rejects_null();
    test_v7_validate_accepts_well_formed();
    test_v7_validate_rejects_zero_ops_phys();
    test_v7_validate_rejects_n_ops_exceeds_cap();
    test_v7_validate_rejects_pool_size_mismatch();
    test_v7_validate_first_failure_wins();
    test_v7_validate_rejects_null_handoff();

    test_qmd_selftest_reference_matches_encoder();
    test_qmd_populate_sets_cwd_sysmembar();
    test_qmd_populate_is_deterministic();
    test_qmd_set_bits_rejects_inverted_range();

    test_l2_evict_call_sites_pinned_to_minimal();
    test_l2_flush_early_issues_ops_in_order_and_polls();
    test_l2_flush_early_reports_timeout_and_continues();
    test_l2_flush_early_skips_on_poison_and_zero();
    test_l2_flush_early_called_before_pmm_init();
    test_l2_flush_early_verdict_requires_done_with_inherited_gpu();
    test_l2_flush_early_warns_when_inherit_finds_late_context();
    test_inherit_calls_l2_flush_early_warn_late();
    test_v7_dispatch_trace_lines_are_gated();
    test_v7_trailing_semaphore_is_drained();

    if (failures) {
        fprintf(stderr, "[test_ga10b_bringup] %d FAILURES\n", failures);
        return 1;
    }
    printf("[test_ga10b_bringup] all OK\n");
    return 0;
}
